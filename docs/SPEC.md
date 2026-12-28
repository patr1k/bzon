# BZON Format Specification

**Status:** Stable, format version `0x01`. Any later change that would make a version `0x01` file read differently will use a new version number. Version `0x00` was used by drafts: those files are not readable as version `0x01`, and decoders reject them.

The key words **MUST**, **MUST NOT**, **SHOULD** and **MAY** are used as in RFC 2119.

---

## 1. Goals

BZON (**Binary + Zip Object Notation**) stores JSON-like structured data in a compact binary container. Text and binary blobs can sit side by side in the same structure.

Design goals, in priority order:

1. **Fast reading of large files.** A reader can reach any object key or array element by skipping over sibling data. It never has to decode the contents of what it skips. Array indexing is O(1).
2. **Binary data next to text.** Blobs are a first-class type. They are stored raw (no base64), can be compressed one at a time (§6.3), and are skipped as cheaply as any other value.
3. **Compactness.** Key names, type tags and enum strings never appear in the data. They live in the *almanac* (the schema), which both sides already have.
4. **Simplicity.** A complete decoder is small and depends on nothing beyond zlib, which is optional.

Non-goals:

- **Validation.** The almanac describes data so it can be encoded. It is not a validation language. (Encoders still reject data that *cannot* be encoded, for example a value that doesn't fit its declared type.)
- **Self-description.** A BZON file cannot be decoded without its almanac.
- **Schema evolution.** See [§9](#9-compatibility).

---

## 2. Conventions

- All multi-byte integers are **little-endian**.
- Signed integers are two's complement.
- Floating-point values are IEEE 754 binary16 (`f16`), binary32 (`f32`) or binary64 (`f64`), little-endian.
- Values are **unaligned**. Readers must load multi-byte values with `memcpy` or byte-wise reads.
- **`W`** is the *offset width*: the number of bytes used for every length, count and offset field in a container. It is one of 2, 3, 4 or 5 (§5.2).
- **`I`** is the *identifier width*: the number of bytes used for every key identifier. It is 1 or 2 (§5.2).
- `uW` means an unsigned little-endian integer `W` bytes wide.

---

## 3. Data model

| Type     | Description                               | Encoded size (non-nullable)      |
|----------|-------------------------------------------|----------------------------------|
| `bool`   | `0x00` = false, `0x01` = true             | 1                                |
| `u8` / `s8`   | (un)signed 8-bit integer             | 1                                |
| `u16` / `s16` | (un)signed 16-bit integer            | 2                                |
| `u32` / `s32` | (un)signed 32-bit integer            | 4                                |
| `u64` / `s64` | (un)signed 64-bit integer            | 8                                |
| `f16`    | IEEE 754 half precision                   | 2                                |
| `f32`    | IEEE 754 single precision                 | 4                                |
| `f64`    | IEEE 754 double precision                 | 8                                |
| `enum`   | One of a fixed list of strings, stored as its index | 1 if ≤ 256 values, else 2 |
| `string` | UTF-8 text, no terminator, no BOM         | `length` if fixed, else variable |
| `blob`   | Arbitrary bytes                           | `length` if fixed, else variable |
| `array`  | Ordered list of values                    | see §6.5                         |
| `object` | Fixed set of named properties (keys)      | variable                         |
| `map`    | Keys chosen by the data (strings, integers or enum values), each with a value of one schema | variable |

Any schema node can be marked `nullable`, which adds `null` as a legal value (§6.2).

Lengths of `string` and `blob` are always measured in **bytes**, never in characters. A `string` or `blob` marked `compress` is always variable-size (§6.3).

---

## 4. The almanac

An almanac defines the schema of a data set. Encoders and decoders work from a *compiled* almanac (see [API.md](API.md)), which can be built from C structs or from the JSON form described here. The JSON form is the canonical, portable one. The reference library can also cache a compiled almanac as a binary `.bzal` file, but that is an implementation feature, not part of this specification.

### 4.1 Top-level fields

The top level of an almanac document is a schema node (§4.2) plus these fields:

| Field         | Required | Meaning |
|---------------|----------|---------|
| `$schema`     | no       | `"https://patr1k.github.io/bzon/almanac/v0/schema.json"`. Informational only. |
| `$id`         | **yes**  | Almanac ID. Either an integer 0–65535 or a string (§4.6). |
| `$defs`       | no       | Object mapping names to schema nodes, for reuse and recursion (§4.4). |
| `description` | no       | Free text. Allowed on any node and ignored by the codec. At the top level it describes both the almanac and its root schema. |

### 4.2 Schema node keywords

| Keyword       | Applies to                  | Meaning |
|---------------|-----------------------------|---------|
| `type`        | all                         | One of the type names in §3. Omitted when `$ref` is present. With `enum` it may be omitted or be `"enum"`. |
| `enum`        | enum                        | Array of 1–65536 **unique strings**. Its presence makes the node an enum. |
| `nullable`    | all                         | `true` permits `null`. Default `false`. |
| `required`    | object properties           | `true` means the property MUST be present. Default `false`. Ignored elsewhere. |
| `length`      | string, blob, array         | Exact length: bytes for string/blob, element count for array. Makes the size fixed. |
| `max_length`  | string, blob, array, map    | Expected upper bound (for a map, on its number of entries). **A hint only** (§5.2). Never enforced by the decoder. |
| `compress`    | string, blob                | `true` lets the encoder zlib-compress each value of this field on its own (§6.3). Default `false`. `length` and `max_length` then refer to the uncompressed size. |
| `properties`  | object                      | **Object** mapping property names to schema nodes. Order is significant (§4.5). |
| `items`       | array                       | Schema for elements, or `false` for no elements beyond `prefixItems`. |
| `prefixItems` | array                       | Array of schemas for leading positional elements (a tuple). |
| `values`      | map                         | Schema of every value in the map (§6.6). |
| `keys`        | map                         | Schema of the keys: `string`, an integer type or an enum (§6.6). Strings if omitted. |
| `$ref`        | all                         | `"#/$defs/<name>"`. The node takes on the referenced schema. It may also carry `required`, `nullable` and `description`, which apply at the point of use. |

Rules:

- Unknown keywords are **ignored**, so almanacs may carry JSON Schema validation keywords such as `minimum` or `pattern`. Unknown `type` values are an error.
- An `array` node MUST have `items`, `prefixItems`, or both. If `prefixItems` is given and `items` is omitted, `items` defaults to `false`.
- When `items` is `false`, the array has **exactly** `len(prefixItems)` elements.
- A `map` node MUST have `values`, and MUST NOT have `length`. On nodes of other types, `values` and `keys` are unknown keywords.
- The `keys` schema of a map MUST be `string`, one of the eight integer types, or an enum, written directly or as a `$ref` that resolves to one. It MUST NOT be nullable, on the node itself or anywhere along its `$ref` chain, and MUST NOT have `length`, `max_length` or `compress`. `"keys": { "type": "string" }` means the same as leaving `keys` out.
- When `length` is given on an array with `prefixItems`, `length` MUST be ≥ `len(prefixItems)`. If `items` is `false`, `length` MUST equal `len(prefixItems)`.
- Property names are UTF-8 strings and MUST be unique within an object. Enum values and `$defs` names MUST be unique too.
- Every keyword may appear at most once in a node. `$id` and `$defs` are allowed only at the top level.
- Strings in an almanac (names, enum values, descriptions, `$id`) MUST NOT contain U+0000.
- `max_length`, if given, MUST be ≥ `length`.

### 4.3 Fixed-size schemas

A schema is **fixed-size** if its encoded size `S` can be derived from the almanac alone. Fixed-size values carry no length prefix.

| Schema | Fixed-size when | `S` |
|---|---|---|
| bool, integers, floats | always | per §3 |
| enum | always | 1 or 2 |
| string, blob | `length` given and `compress` not set | `length` |
| array | element count is fixed (`length` given, or `items: false`) **and** every element schema is fixed-size | sum of element sizes |
| object | never | — |
| map | never | — |
| `$ref` | the target is fixed-size | target's `S` |
| *any* with `nullable: true` | never | — |

The compiler MUST reject an almanac that contains a type of infinite size: a `$ref` cycle in which every step is fixed-size.

### 4.4 `$defs` and `$ref`

- `$defs` is allowed only at the top level.
- A `$ref` value MUST have the form `#/$defs/<name>`, and `<name>` MUST exist.
- References may be recursive. A recursive structure must pass through something that can end it, such as an optional property, a nullable value, a variable-length array or a map (which may be empty). Otherwise its size is infinite and §4.3 rejects it.
- The root node may itself be a `$ref`.

### 4.5 Key identifiers

Every object property in the almanac gets a numeric **key identifier**. The root value is identifier `0`. All other identifiers are assigned by this traversal:

```
next_id = 1

visit(node):
    if node is a $ref:            return            # do not follow references
    if node is an object:
        for (name, prop) in node.properties, in document order:
            prop.id = next_id; next_id += 1
            visit(prop)
    if node is an array:
        for p in node.prefixItems: visit(p)
        if node.items is a schema:  visit(node.items)
    if node is a map:               visit(node.values)

visit(root)
for (name, def) in $defs, in document order: visit(def)
```

Notes:

- Array elements, `prefixItems` entries, map `values` and `$defs` entries do **not** get identifiers of their own. Only named properties do. The keys of a map are data, not properties, whatever their type: they have no identifiers, however many there are.
- A definition used through `$ref` in several places shares one set of identifiers. That works because decoders always interpret an identifier relative to the object schema that contains it.
- The highest identifier MUST be ≤ 65535.
- **Property order in the JSON almanac matters.** JSON parsers and tools that reorder object keys will change the identifiers. The reference implementation preserves document order.

### 4.6 Almanac ID

The 16-bit almanac ID is written into every container so that a decoder can detect a mismatched almanac.

- **Integer `$id`:** used directly. It MUST be in 0–65535.
- **String `$id`:** hashed with 32-bit **FNV-1a** over its UTF-8 bytes, then folded to 16 bits:

```c
uint32_t h = 2166136261u;                       /* FNV offset basis */
for (size_t i = 0; i < len; i++) { h ^= s[i]; h *= 16777619u; }  /* FNV prime */
uint16_t id = (uint16_t)((h >> 16) ^ (h & 0xFFFF));
```

Test vectors:

| `$id` string          | FNV-1a 32     | Almanac ID |
|-----------------------|---------------|------------|
| `""`                  | `0x811c9dc5`  | `0x1cd9`   |
| `"Address"`           | `0x700560f3`  | `0x10f6`   |
| `"game/scene-v1"`     | `0x06d56b46`  | `0x6d93`   |

The application is responsible for avoiding collisions among the almanacs it uses. The ID tells an application *which* almanac a file needs. The fingerprint (§4.8) tells it whether its copy of that almanac is the one the file was written with.

### 4.7 Examples

#### Example 1: Address

```json
{
  "$schema": "https://patr1k.github.io/bzon/almanac/v0/schema.json",
  "$id": 1,
  "description": "Address",
  "type": "object",
  "properties": {
    "streetAddress": { "type": "string", "max_length": 100, "required": true },
    "city":          { "type": "string", "max_length": 100, "required": true },
    "state":         { "enum": ["CO", "WY", "UT", "NM", "TX"], "required": true },
    "zip":           { "type": "string", "length": 5, "required": true },
    "zip_ext":       { "type": "string", "length": 4 }
  }
}
```

Key identifiers: `streetAddress`=1, `city`=2, `state`=3, `zip`=4, `zip_ext`=5.

#### Example 2: Student roster

```json
{
  "$schema": "https://patr1k.github.io/bzon/almanac/v0/schema.json",
  "$id": 2,
  "description": "Student roster",
  "type": "array",
  "max_length": 60,
  "items": {
    "type": "object",
    "properties": {
      "firstName": { "type": "string", "max_length": 30, "required": true },
      "lastName":  { "type": "string", "max_length": 30, "required": true },
      "dob": {
        "description": "[year, month, day]",
        "type": "array",
        "prefixItems": [ { "type": "u16" }, { "type": "u8" }, { "type": "u8" } ],
        "items": false,
        "required": true
      },
      "gender": { "enum": ["M", "F", "U"], "required": true },
      "gpa": {
        "type": "object",
        "properties": {
          "weighted":   { "type": "f32" },
          "unweighted": { "type": "f32" }
        }
      },
      "photo": {
        "description": "JPEG bytes, up to 1 MB",
        "type": "blob",
        "max_length": 1000000,
        "nullable": true
      }
    }
  }
}
```

Key identifiers: `firstName`=1, `lastName`=2, `dob`=3, `gender`=4, `gpa`=5, `weighted`=6, `unweighted`=7, `photo`=8.

`dob` is fixed-size (2+1+1 = 4 bytes), so it is stored as 4 raw bytes with no length or count.

#### Example 3: Recursive scene graph (`$defs`, `$ref`, `nullable`)

```json
{
  "$schema": "https://patr1k.github.io/bzon/almanac/v0/schema.json",
  "$id": "game/scene-v1",
  "description": "Scene graph",
  "$defs": {
    "vec3": { "type": "array", "items": { "type": "f32" }, "length": 3 },
    "node": {
      "type": "object",
      "properties": {
        "name":     { "type": "string", "max_length": 64, "required": true },
        "position": { "$ref": "#/$defs/vec3", "required": true },
        "mesh":     { "type": "string", "nullable": true },
        "children": { "type": "array", "items": { "$ref": "#/$defs/node" } }
      }
    }
  },
  "$ref": "#/$defs/node"
}
```

The root is a `$ref`, so the root contributes no identifiers. `vec3` has no properties. Within `node`: `name`=1, `position`=2, `mesh`=3, `children`=4. `vec3` is fixed-size (12 bytes). The recursion ends because `children` is optional and variable-length.

#### Example 4: Asset pack (`map`)

```json
{
  "$schema": "https://patr1k.github.io/bzon/almanac/v0/schema.json",
  "$id": "game/pack-v1",
  "description": "Asset pack",
  "type": "object",
  "properties": {
    "name":     { "type": "string", "required": true },
    "stats":    { "type": "map", "values": { "type": "u16" } },
    "textures": { "type": "map", "max_length": 4096, "values": { "type": "blob", "compress": true } }
  }
}
```

Key identifiers: `name`=1, `stats`=2, `textures`=3. The names of the stats and of the textures are chosen by each file, not by the almanac. `stats` has fixed-size values, so it is a packed map (§6.6). `textures` is not: each texture is found, and inflated, on its own.

#### Example 5: World state (`map` with integer and enum keys)

```json
{
  "$schema": "https://patr1k.github.io/bzon/almanac/v0/schema.json",
  "$id": "game/world-v1",
  "description": "World state",
  "$defs": {
    "element": { "enum": ["fire", "ice", "poison"] }
  },
  "type": "object",
  "properties": {
    "entities": {
      "type": "map",
      "keys": { "type": "u32" },
      "values": {
        "type": "object",
        "properties": {
          "name": { "type": "string", "required": true },
          "weak": { "$ref": "#/$defs/element" }
        }
      }
    },
    "resist": { "type": "map", "keys": { "$ref": "#/$defs/element" }, "values": { "type": "f32" } }
  }
}
```

Key identifiers: `entities`=1, `name`=2, `weak`=3, `resist`=4. `entities` is found by entity id: each key is 4 bytes, and a lookup is a binary search over a column of `u32`. `resist` has at most three entries, one per element, each a 1-byte key and a 4-byte value.

More almanacs, for the files in `samples/`, are in `samples/*.almanac.json`.

### 4.8 Schema fingerprint

The fingerprint is a 32-bit hash of everything in an almanac that decides how a container's bytes are interpreted. It is written into every container (§5.1), so a decoder detects an almanac that was edited without a new `$id`, and two almanacs whose IDs collide.

It is the **CRC-32** of §5.4 over the byte string `node(root) | u32 D | node(def_0) | … | node(def_{D-1})`, where `D` is the number of `$defs` entries, in document order. All integers are little-endian. `str(s)` is the UTF-8 length of `s` as a u32, then its bytes. `node(n)` is:

1. **Type code**, u8:

   | Code | Type | Code | Type | Code | Type |
   |---|---|---|---|---|---|
   | 0 | `bool` | 6 | `s32` | 12 | `enum` |
   | 1 | `u8` | 7 | `u64` | 13 | `string` |
   | 2 | `s8` | 8 | `s64` | 14 | `blob` |
   | 3 | `u16` | 9 | `f16` | 15 | `array` |
   | 4 | `s16` | 10 | `f32` | 16 | `object` |
   | 5 | `u32` | 11 | `f64` | 17 | `$ref` |
   | 18 | `map` | | | | |

2. **Flags**, u8: `1` if the node itself says `nullable: true`, plus `2` if it has `length`, plus `4` if it has `compress: true`. For a `$ref`, the target's flags are not merged in.
3. If it has `length`: the length, u64.
4. Depending on the type:
   - `object`: the number of properties, u32; then for each property, in document order, `str(name)` and `node(property)`.
   - `array`: the number of `prefixItems`, u32, and the `node` of each; then a u8 that is `1` if `items` is a schema, followed by `node(items)`, and `0` otherwise.
   - `enum`: the number of values, u32; then `str(value)` for each, in order.
   - `$ref`: the zero-based position of the definition in `$defs`, u32. References are not followed.
   - `map`: the type code of its keys, u8: `13` for strings, an integer type's code, or `12` for an enum. For an enum the number of values (u32) and `str(value)` for each follow, as in an enum node. Then `node(values)`. A `keys` schema written as a `$ref` is followed here: the map hashes as if the key type were written in place, since the data depends on nothing else.

`$id`, `description`, `max_length`, `required` and the *names* of definitions are left out. None of them changes the meaning of a byte, so editing them keeps existing files readable. (If a property becomes `required`, files that lack it are still rejected, by the check in §10.)

Test vectors, for the almanacs in §4.7:

| Almanac | Fingerprint |
|---|---|
| Example 1 (Address) | `0xadbf41fc` |
| Example 2 (Student roster) | `0xbb4362de` |
| Example 3 (Scene) | `0x9feb1d32` |
| Example 4 (Asset pack) | `0xd296e116` |
| Example 5 (World state) | `0xacbe0332` |
| `{ "$id": 4, "type": "map", "values": { "type": "u16" } }` (§8) | `0x837c6d37` |
| `{ "$id": 7, "type": "map", "keys": { "type": "u32" }, "values": { "type": "u16" } }` (§8) | `0xb0932350` |

Example 1's byte string starts `10 00 05 00 00 00 | 0D 00 00 00 "streetAddress" 0D 00 | 04 00 00 00 "city" 0D 00 | …` and ends with `D`, `00 00 00 00`. The whole byte strings of the last two almanacs are `12 00 0D | 03 00 | 00 00 00 00` and `12 00 05 | 03 00 | 00 00 00 00`: a map, the type code of its keys, its `u16` values, and `D`.

The fingerprint guards against mistakes. It is not a security mechanism: different almanacs with the same fingerprint can be constructed.

---

## 5. Container

### 5.1 Layout

```
+--------+---------+-------------+-------+-------------+------------------------------+-----------+
| magic  | version | almanac ID  | flags | fingerprint | data section                 | CRC-32    |
| 2 B    | 1 B     | 2 B (u16)   | 1 B   | 4 B (u32)   | (possibly compressed, §5.3)  | 4 B, §5.4 |
+--------+---------+-------------+-------+-------------+------------------------------+-----------+
```

The header is **10 bytes**:

| Offset | Size | Field       | Value |
|--------|------|-------------|-------|
| 0      | 2    | Magic       | `0x2C 0xB0` |
| 2      | 1    | Version     | `0x01` |
| 3      | 2    | Almanac ID  | u16, §4.6 |
| 5      | 1    | Flags       | below |
| 6      | 4    | Fingerprint | u32, §4.8 |

Decoders MUST reject a container whose almanac ID or fingerprint differs from the almanac's.

Flags byte, most significant bit first: `000C IWWZ`

| Bits | Name | Meaning |
|------|------|---------|
| 0    | `Z`  | `1` = data section is zlib-compressed (§5.3). `0` = stored. |
| 1–2  | `WW` | Offset width: `00` → W=2, `01` → W=3, `10` → W=4, `11` → W=5. |
| 3    | `I`  | Identifier width: `0` → I=1, `1` → I=2. |
| 4    | `C`  | `1` = a CRC-32 trailer follows the data section (§5.4). MUST be `0` when `Z=1`. |
| 5–7  | —    | Reserved. MUST be `0`. Decoders MUST reject nonzero values. |

### 5.2 Choosing `W` and `I`

**`I`** is fixed by the almanac: I=1 if the highest key identifier is ≤ 255, otherwise I=2. Decoders MUST reject a container whose `I` doesn't match the almanac.

**`W`** is chosen by the encoder per container. Every length, count and offset field in the container, and the uncompressed-size field when `Z=1`, MUST fit in `W` bytes.

- Encoders SHOULD pick the smallest such `W`. The reference encoder builds the whole tree in memory, so it knows every size before writing and always picks the minimum.
- A streaming encoder that writes length fields before it knows them (and patches them afterwards) can choose `W` up front from the almanac's `max_length` hints. This is the purpose of `max_length`.
- Decoders MUST accept every `W` from 2 to 5, whether or not it is minimal.

### 5.3 Compression

If `Z=1`, the header is followed by:

```
| uncompressed size of data section (uW) | zlib stream (RFC 1950) |
```

- The stream is standard zlib-wrapped DEFLATE (RFC 1950/1951), including the Adler-32 checksum. It is **not** a `.zip` archive.
- The decoder inflates the whole data section into one buffer of the declared size. It MUST reject the container if the inflated size differs from the declared size, or if the zlib checksum fails.
- Decoders SHOULD enforce a configurable maximum uncompressed size to guard against decompression bombs. Encoders SHOULD apply the same limit, so that they don't write files that a decoder with default settings refuses. The reference implementation's default is 1 GiB (2^30 bytes) for both.

Random access (§7) works on the inflated buffer. Compression costs one up-front inflate pass but doesn't change any other part of the format.

Whole-container compression suits files made mostly of text and numbers. For large files that are mostly blobs, use per-value compression (§6.3) and leave `Z=0`. Then opening the file stays O(1), and a blob is inflated only when it is read.

### 5.4 Checksum

Compressed containers are already protected by zlib's Adler-32. Uncompressed containers can carry their own checksum:

- If `C=1`, the data section is followed by a 4-byte **CRC-32** (little-endian) computed over the data-section bytes. Header bytes are not included.
- The CRC-32 variant is the one used by zlib, PNG and gzip: polynomial `0x04C11DB7` (reflected `0xEDB88320`), initial value `0xFFFFFFFF`, final XOR `0xFFFFFFFF`. The check value of the ASCII string `123456789` is `0xCBF43926`.
- `C=1` together with `Z=1` is an error.
- Encoders SHOULD set `C=1` for uncompressed containers. The reference encoder does so unless told not to.
- When `C=1`, the data section ends 4 bytes before the end of the file, and the trailing-bytes rule (§6.1) applies to that shortened region.
- Checking the CRC means reading the whole file, which works against lazy access. So decoders check it when asked to (for example as part of full validation, §10), not on every open.

---

## 6. Data section encoding

### 6.1 Overview

The data section holds exactly one **root block**:

```
| identifier 0 (uI) | value encoding of root, using the root schema |
```

The data section MUST end exactly where the root value ends. Trailing bytes are an error.

Everything else nests inside the root value. There are three kinds of "block" in the data section:

- **Key block**: an object property (§6.4).
- **Element**: an array element (§6.5).
- **Entry**: a key of a map and its value (§6.6).

### 6.2 Value encoding

The **value encoding** `E(v, s)` of value `v` under schema `s` is:

1. If `s` is nullable: a one-byte **presence tag**. `0x00` means null, and nothing follows. `0x01` means a value follows.
2. Then, unless the value was null:
   - if `s` is fixed-size (§4.3): the **payload**, exactly `S(s)` bytes;
   - otherwise: `len (uW)`, the byte length of the payload, followed by the **payload**.

This gives the invariant the whole format rests on:

> **Every value can be skipped by reading at most its presence tag and its length field. Skipping never requires parsing a payload.**

### 6.3 Payloads of scalar types

| Type | Payload |
|---|---|
| `bool` | 1 byte, `0x00` or `0x01`. Other values are an error. |
| integers | `n`-byte little-endian (two's complement if signed). |
| floats | IEEE 754, little-endian. `f16` encoders round to nearest, ties to even. |
| `enum` | Zero-based index into the `enum` list. u8 if the list has ≤ 256 entries, otherwise u16. Indices outside the list are an error. |
| `string` | The UTF-8 bytes. With `length`, there must be exactly that many bytes: encoders MUST NOT pad or truncate. |
| `blob` | The raw bytes. Same `length` rule as `string`. |

**Compressed strings and blobs.** If the schema has `compress: true`, the payload starts with a one-byte **codec tag**:

| Tag | Payload after the tag |
|---|---|
| `0x00` | stored: the raw bytes, as above |
| `0x01` | zlib: `uncompressed size (uW)` · zlib stream (RFC 1950) of the raw bytes |
| other | reserved, error |

- The encoder chooses per value. It SHOULD store a value raw (`0x00`) when compression doesn't make it smaller, as with JPEG, PNG or already-compressed audio.
- The value is variable-size (§4.3), so it has the usual `len` prefix, or offset-table bounds inside an unpacked array. Skipping it never inflates anything.
- `length`, if given, applies to the uncompressed bytes.
- Per-value compression may be combined with `Z=1`, but it rarely helps. Encoders SHOULD NOT compress values individually inside a compressed container.

Example field: `"heightmap": { "type": "blob", "compress": true, "max_length": 4194304 }`.

### 6.4 Objects

An object's payload is a sequence of **key blocks**, one per present property:

```
key block = | identifier (uI) | E(value, property schema) |
```

- Key blocks MUST appear in **strictly ascending identifier order**, which is almanac order. Each property appears at most once.
- An absent optional property is simply omitted. "Absent" is distinct from "present and null".
- Every `required` property MUST be present. Encoders MUST fail if one is missing, and decoders MUST report a malformed container.
- An identifier that does not belong to the object's schema is an error.

Objects are never fixed-size, so an object value is always `len` + key blocks.

### 6.5 Arrays

Let **N** be the element count. The count is **fixed** if the schema has `length`, or has `items: false` (then N = `len(prefixItems)`). Element `i` uses schema `prefixItems[i]` if `i < len(prefixItems)`, otherwise `items`. The array is **packed** if every schema in `prefixItems`, and `items` when it is not `false`, is fixed-size. This is decided from the almanac alone, never from the data.

There are four layouts:

| Count fixed? | Packed? | Layout |
|---|---|---|
| yes | yes | `elements…` (the array is itself fixed-size: no `len`, §4.3) |
| no  | yes | `len (uW)` · `N (uW)` · `elements…` |
| yes | no  | `len (uW)` · `end[0..N-1] (uW each)` · `elements…` |
| no  | no  | `len (uW)` · `N (uW)` · `end[0..N-1] (uW each)` · `elements…` |

**Packed elements** are stored back to back with no framing. Element `i` starts at the sum of the sizes of elements `0..i-1`. With a homogeneous `items` schema of size `S`, element `i` sits at `P + (i − p)·S`, where `p = len(prefixItems)` and `P` is the total size of the prefix elements.

**Unpacked elements** are found through an **offset table**. `end[i]` is the offset just past the end of element `i`, measured from the start of the element region (the first byte after the table). Element `i` occupies `[end[i−1], end[i])`, with `end[−1] = 0`. The table is non-decreasing and `end[N−1]` equals the size of the element region.

Inside an unpacked array, each element is stored as its value encoding **minus the `len` field**, because the offset table already bounds it. So an element is just `[presence tag if nullable] payload`.

> The offset table costs the same `W` bytes per element as a per-element length prefix would. It turns element lookup from an O(N) walk into an O(1) jump.

When `N` is not fixed, `len` equals the size of everything after the `len` field: the count, the table if any, and the elements.

### 6.6 Maps

A map holds **N** entries. Each entry is a **key** and a value of the map's `values` schema. No two entries of a map have the same key. The keys of a map all have one type, given by its `keys` schema (§4.2): UTF-8 strings of zero or more bytes, integers of one type, or values of one enum. The map is **packed** if `values` is fixed-size (§4.3). As for arrays, all of this is decided from the almanac alone.

A map is never fixed-size, so its value encoding is always `len` + payload (§6.2). The payload keeps the keys apart from the values:

| Keys | Packed? | Payload |
|---|---|---|
| strings | yes | `N (uW)` · `kend[0..N-1] (uW each)` · `keys…` · `values…` |
| strings | no  | `N (uW)` · `kend[0..N-1] (uW each)` · `vend[0..N-1] (uW each)` · `keys…` · `values…` |
| integers, enum | yes | `N (uW)` · `keys (N·K)` · `values…` |
| integers, enum | no  | `N (uW)` · `vend[0..N-1] (uW each)` · `keys (N·K)` · `values…` |

**String keys** are stored back to back in the key region, with no terminator and no length of their own. `kend[i]` is the offset just past the end of key `i`, measured from the start of the key region (the first byte after the tables). Key `i` occupies `[kend[i−1], kend[i])`, with `kend[−1] = 0`, so its length is the difference of two table entries. The table is non-decreasing, and `kend[N−1]` is the size of the key region, which is also where the value region starts.

**Integer and enum keys** have a fixed size `K`: that of the integer type, or of the enum's index (§6.3). They need no table. Key `i` is the `K` bytes at `i·K` of the key region, encoded as a scalar of its type (little-endian; two's complement for signed types; the index for an enum). The key region is exactly `N·K` bytes.

**Entries are sorted by key**, strictly ascending:

- String keys are compared as strings of unsigned bytes, and a key sorts before every longer key that it is a prefix of. (For UTF-8 this is also code point order.) No normalisation is applied: two keys are the same key only if their bytes are equal.
- Integer keys are compared by value, so negative keys come first. This is not the order of their stored bytes.
- Enum keys are compared by index: the order of the values in the almanac.

The order makes duplicates detectable, gives every map exactly one encoding, and lets a reader find a key by binary search (§7).

**Values** fill the rest of the payload, in the same order as their keys:

- In a packed map, value `i` is the `S` bytes at `i·S` of the value region, where `S` is the fixed size of `values`. The region is exactly `N·S` bytes.
- Otherwise `vend` is an offset table for the value region, exactly like an array's (§6.5): value `i` occupies `[vend[i−1], vend[i])`, with `vend[−1] = 0`, and `vend[N−1]` equals the size of the region. Each value is stored as its value encoding **minus the `len` field**, as in an unpacked array: `[presence tag if nullable] payload`.

An empty map is `N = 0` and nothing else.

> String keys cost the same `W` bytes each as a length prefix would. Keeping keys together, apart from the values, means that a lookup reads only the key table and key bytes, or the packed column of integer keys. It never touches a value, however large the values are.

Rules:

- Encoders MUST write the entries in key order. A map cannot hold the same key twice, so an encoder's input must not either. (Text formats can repeat a key. The reference library's JSON front end keeps the last value, as it does for object properties.)
- Encoders MUST reject a string key that is not valid UTF-8. Decoders check string keys when they check strings (§10).
- An enum key MUST be an index of its enum. Every value of an integer type is a valid key.
- A map stores no other order. If the order of entries matters, use an array.

**Keys as text.** Formats whose object keys are strings, JSON among them, and JSON pointers into the data, write an integer or enum key as text:

- an integer key is its value in decimal, in exactly one form: the digits without leading zeros, with `-` in front if it is negative. `0` is `0`. So `300` and `-5` are keys, and `0300`, `+5`, `-0`, `3e2` and `5.0` are not;
- an enum key is the value's string.

An encoder that takes such text MUST reject text that is not in this form, a number that its key type cannot hold, and a string that its enum does not list. It MUST NOT read `007` as `7`: two different texts would then name one key, and one entry would silently replace the other. A decoder writes keys in the same form, and entries in their stored order, so a map with integer keys comes out in numeric order (`"2"` before `"10"`).

For example, `{"hp": 100, "mp": 30}` as a map of `u16`, with W=2:

```
0E 00              len 14
02 00              N = 2
02 00 04 00        kend: "hp" ends at 2, "mp" at 4
68 70 6D 70        keys: "hp" "mp"
64 00 1E 00        values: 100, 30 (packed, so no vend)
```

And `{7: 100, 300: 30}` with `u32` keys, which is the same size although its keys are 4 bytes each:

```
0E 00                      len 14
02 00                      N = 2
07 00 00 00 2C 01 00 00    keys: 7, 300 (no kend)
64 00 1E 00                values: 100, 30
```

### 6.7 Root

The root value is encoded with `E(root, root schema)`, exactly as a property value would be. A fixed-size root has no `len`. A nullable root has a presence tag.

---

## 7. Reading without parsing

To **skip** a value whose schema `s` is known:

1. If `s` is nullable, read the tag. If it is `0x00`, the value is 1 byte. Stop.
2. If `s` is fixed-size, skip `S(s)` bytes.
3. Otherwise read `len (uW)` and skip `len` bytes.

To **look up key `k`** in an object: map `k` to its identifier with the almanac, then walk the key blocks. For each block, read its identifier. On a match, stop. If the identifier is greater than the target, the key is absent (ids are ascending). Otherwise skip the value and continue.

To **index element `i`** in an array: read `N` (or take it from the almanac), then either compute the packed position or read `end[i−1]` and `end[i]` from the table.

To **look up key `k`** in a map: read `N`, then binary-search the entries. With string keys, each step reads `kend[i−1]` and `kend[i]` and compares the key bytes between them with `k`. With integer or enum keys, each step reads the `K` bytes at `i·K` and compares numbers. Once entry `i` is found, its value is at `i·S` of the value region (packed), or between `vend[i−1]` and `vend[i]`. To visit every entry in key order, read entries `0` to `N−1` the same way.

Cost guarantees:

| Operation | Cost |
|---|---|
| Open a stored container | O(1) (header check) |
| Open a compressed container | one inflate of the data section |
| Object key lookup | O(number of key blocks before the target) |
| Array element lookup | O(1) |
| Map key lookup | O(log N) key comparisons; no value is read |
| Map entry by position | O(1) |
| Read scalar | O(1) |
| Read string/blob | O(1), zero-copy pointer into the buffer |
| Read compressed string/blob (§6.3) | one inflate of that value only |

---

## 8. Worked example

Example 1's almanac, encoding:

```json
{ "streetAddress": "1 Main St", "city": "Denver", "state": "CO", "zip": "80202" }
```

```
2C B0                    magic
01                       version 1
01 00                    almanac ID 1
10                       flags: C=1 (CRC trailer), I=1, W=2, not compressed
FC 41 BF AD              schema fingerprint 0xADBF41FC (§4.8)

00                       root identifier 0
1D 00                    root object payload length = 29

01                       key 1 streetAddress
09 00                      len 9
31 20 4D 61 69 6E 20 53 74 "1 Main St"
02                       key 2 city
06 00                      len 6
44 65 6E 76 65 72          "Denver"
03                       key 3 state (enum, fixed-size 1)
00                         index 0 → "CO"
04                       key 4 zip (string, length 5, fixed-size)
38 30 32 30 32             "80202"
                         key 5 zip_ext absent → omitted

B4 FE 59 E7              CRC-32 of the 32 data-section bytes = 0xE759FEB4
```

Total: 46 bytes (42 without the optional checksum), compared with 72 bytes of minified JSON.

A map, with the almanac `{ "$id": 4, "type": "map", "values": { "type": "u16" } }`, encoding `{ "mp": 30, "hp": 100 }`:

```
2C B0                    magic
01                       version 1
04 00                    almanac ID 4
10                       flags: C=1 (CRC trailer), I=1, W=2, not compressed
37 6D 7C 83              schema fingerprint 0x837C6D37 (§4.8)

00                       root identifier 0
0E 00                    root map payload length = 14
02 00                      N = 2 entries
02 00 04 00                kend: key 0 ends at 2, key 1 at 4
68 70 6D 70                keys "hp" "mp", sorted
64 00 1E 00                values 100, 30 (u16, packed: no vend table)

BB 35 08 2F              CRC-32 of the 17 data-section bytes = 0x2F0835BB
```

The same values under integer keys, with the almanac `{ "$id": 7, "type": "map", "keys": { "type": "u32" }, "values": { "type": "u16" } }`, encoding `{ "300": 30, "7": 100 }`:

```
2C B0                    magic
01                       version 1
07 00                    almanac ID 7
10                       flags: C=1 (CRC trailer), I=1, W=2, not compressed
50 23 93 B0              schema fingerprint 0xB0932350 (§4.8)

00                       root identifier 0
0E 00                    root map payload length = 14
02 00                      N = 2 entries
07 00 00 00                key 7
2C 01 00 00                key 300: in numeric order, with no key table
64 00 1E 00                values 100, 30

12 09 30 14              CRC-32 of the 17 data-section bytes = 0x14300912
```

A Student roster (Example 2) root is a variable-count array of objects. It uses the "count not fixed, not packed" layout: `00 | len | N | end[0..N-1] | obj0 obj1 …`. Each `objᵢ` is a bare sequence of key blocks with no `len` of its own. Finding `firstName` of student 41 takes two table reads plus one key-block check.

---

## 9. Compatibility

- Key identifiers come from almanac structure, so **any change to an almanac** (adding, removing or reordering properties, changing types) **can make existing files unreadable**. The fingerprint (§4.8) makes decoders reject such files cleanly instead of misreading them.
- When an almanac changes, give it a new `$id` as well. An application can then tell old files from new ones by the header, and pick the right almanac for each.
- Treat an almanac as immutable once files exist that use it. Keep old almanacs if old files must remain readable.
- Decoders MUST reject unknown `version` values and nonzero reserved flag bits.
- **New almanac types do not need a new format version.** A file can only be read with its almanac, and an almanac that uses a type its compiler does not know is rejected (§4.2: unknown `type` values are an error). So an older decoder refuses such a file before reading a byte of it, and files whose almanacs do not use the new type are byte for byte what they were.

---

## 10. Decoder requirements

Input must be treated as untrusted. A conforming decoder MUST:

- reject a container whose almanac ID, fingerprint or identifier width doesn't match the almanac (§5.1, §5.2);
- bounds-check every length, count, offset and table entry against its enclosing region;
- reject offset tables that are not non-decreasing or whose last entry differs from the element region size;
- reject out-of-range enum indices, invalid `bool` bytes, invalid presence tags and reserved codec tags;
- when it inflates a compressed value (§6.3), reject it if the inflated size differs from the declared size, and count that size against the maximum uncompressed size;
- reject key blocks that are out of order, duplicated, unknown, or that leave a `required` key missing;
- reject a map whose key table is not non-decreasing or whose last entry runs past the map, whose key column (integer and enum keys) runs past the map, whose value region does not match its entry count (packed) or its value table, whose keys are not strictly ascending in the order of their type, or which has an enum key outside its enum (§6.6);
- enforce a nesting-depth limit (needed for recursive almanacs) and a maximum uncompressed size.

UTF-8 validity of strings, and of map keys, is **not** checked by default, for speed. Implementations SHOULD offer it as an option.

A lazy reader (cursor) checks only the bytes it touches. In particular, a map lookup does not check that the keys it skips are in order: in a map with misordered keys it can miss a key that is there, but it never reads out of bounds. A full-validation pass, which the reference library offers, checks the whole container up front. That includes the CRC-32 (§5.4) and inflating every compressed value.

---

## 11. Open questions (not in version `0x01`)

1. **Schema evolution.** Explicit, stable key ids (e.g. `"$key": 12` on a property) would let almanacs grow without breaking old files.
2. **Omitting ids for required properties.** Required properties could be stored in order without identifiers, saving `I` bytes each, at the cost of a second key-block form.
3. **Other map key types.** Keys are strings, integers or enum values (§6.6). Composite keys (a pair of ids, say) and fixed-length blob keys (hashes, UUIDs) would fit the packed key column.
4. **Non-string enum values.**
5. **Other per-value codecs** (e.g. zstd or LZ4 for faster blob inflation) could use the reserved codec tags (§6.3).
