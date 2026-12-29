# BZON

BZON (**Binary + Zip Object Notation**) is a binary format, and a C library (`libbzon`), for structured data. It is built for games and research tools around two goals:

1. **Fast reading of large files.** You can read any single key or array element without parsing the rest of the file. Every variable-size value is prefixed with its length, so a reader skips straight past anything it doesn't need, and arrays carry an offset table, so element *n* is one lookup away. Strings and blobs are returned as pointers into the file buffer, with no copying.
2. **Binary data mixed with text.** BLOBs are a first-class type. Textures, meshes, audio, sensor captures and other binary data sit in the same structure as names, numbers and metadata. They are stored raw (no base64), skipped as cheaply as any other value, and can be zlib-compressed one at a time, so reading one blob never means inflating the others.

Files are also smaller than JSON, and whole-file zlib compression is optional. Uncompressed files can carry a CRC-32 checksum.

Encoding and decoding require an **almanac**: a JSON-Schema-like description of the data. Key names, types and enum strings live in the almanac rather than in every file, which is where much of the size reduction comes from.

> **Status:** 1.0.0. The format is stable at version `0x01`, and the C API is stable within 1.x: see [Versions and compatibility](docs/API.md#versions-and-compatibility).

## Example

Almanac:

```json
{
  "$id": 1,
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

The data `{"streetAddress":"1 Main St","city":"Denver","state":"CO","zip":"80202"}` takes 72 bytes as minified JSON and **46 bytes** as BZON, including a 10-byte header and a 4-byte checksum. SPEC §8 walks through every byte.

Reading one field with the C API:

```c
bzon_almanac *alm;  bzon_reader *r;  bzon_cursor c;
const char *s;  size_t n;

bzon_almanac_from_json(almanac_json, almanac_len, NULL, &alm, NULL);
bzon_reader_open(alm, file_bytes, file_len, NULL, NULL, &r, NULL);

if (bzon_cursor_path(bzon_root(r), "/city", &c) == BZON_OK &&
    bzon_cursor_string(c, &s, &n) == BZON_OK)
    printf("%.*s\n", (int)n, s);           /* zero-copy: points into file_bytes */
```

## Text and blobs together

A level file can keep its metadata and its binary assets in one container:

```json
{
  "$id": "game/level-v1",
  "type": "object",
  "properties": {
    "name":      { "type": "string", "required": true },
    "author":    { "type": "string" },
    "spawn":     { "type": "array", "items": { "type": "f32" }, "length": 3, "required": true },
    "heightmap": { "type": "blob", "compress": true, "required": true },
    "thumbnail": { "type": "blob", "description": "PNG, already compressed" }
  }
}
```

Reading `name` or `spawn` skips over the heightmap and thumbnail without touching their bytes. The heightmap is inflated only when you ask for it, straight into your own buffer if you like (`bzon_cursor_data_copy`).

## Supported types

`bool`, `u8`–`u64`, `s8`–`s64`, `f16`, `f32`, `f64`, `string` (UTF-8), `blob`, `enum`, `array` (including fixed-length tuples), `object`, `map` (keys chosen by the data: strings, integers or enum values, found by binary search), plus `nullable` on any type, `compress` on strings and blobs, and `$defs`/`$ref` for reusable and recursive types.

## Tools

- **`bzonc`** compiles an almanac to a binary `.bzal` file or to a C/C++ header, so a game can build its almanacs into the executable instead of shipping them as data. The header also defines constants for key IDs and enum values. A CMake helper (`bzon_add_almanac`) regenerates the header whenever the JSON changes.
- **`bzon`** converts between JSON and BZON, and reads, inspects and validates BZON files from the command line.
- **`ibzon`** browses BZON files in the terminal: pick a file, walk its objects, arrays and maps, see the offset, size and compression of every value, and write blobs out to files. POSIX systems only for now.

## Documentation

- **[docs/SPEC.md](docs/SPEC.md)**: the binary format and the almanac language. Normative.
- **[docs/API.md](docs/API.md)**: the C API, tools (`bzonc`, `bzon`), build options and the compatibility promise.
- **[docs/BENCHMARKS.md](docs/BENCHMARKS.md)**: speed and size compared with JSON, and how to run the benchmarks.
- **[samples/](samples/)**: sample JSON data with matching almanacs (`*.almanac.json`).

## Size on the samples

Size is a side benefit, not the main goal. Sizes in bytes; uncompressed BZON includes the CRC-32, and zlib runs at its default level:

| File | JSON (minified) | BZON | BZON + zlib | minified JSON + zlib |
|---|---|---|---|---|
| `samples/bios.json` | 56,697 | 46,957 | 10,355 | 9,507 |
| `samples/employees.json` | 4,472 | 2,348 | 1,546 | 1,427 |

Compressed JSON comes out about 8% smaller, because zlib removes repeated key names almost for free. But compressed JSON has to be inflated *and* fully parsed before you can read anything. Compressed BZON needs one inflate, and then any value can be reached by skipping, with no parsing. For large, blob-heavy files, leave whole-file compression off and mark blobs `compress` instead. Opening the file then costs nothing, and you pay only for the blobs you read.

## Speed

On 8–12 MB datasets, against libbzon's own JSON parser and writer (Apple M6; details and caveats in [docs/BENCHMARKS.md](docs/BENCHMARKS.md)):

- Opening a file takes about 15 ns whatever its size, and its first string or number is read in under 100 ns. Parsing the same JSON first takes 8–30 ms.
- Reading every value with cursors is 3–5× faster than parsing the JSON; decoding to a value tree is 1.6–3.5× faster.
- Each further lookup takes 20–60 ns, about twice a lookup in an already-parsed JSON tree.
- Encoding is 1.3–3.3× faster than writing JSON, and 28× for floating-point arrays.

## Building

CMake (≥ 3.16) and a C11 compiler; zlib is optional.

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
```

Build options are listed in [docs/API.md](docs/API.md#build-and-layout).

## License

[MIT](LICENSE). Changes are listed in [CHANGELOG.md](CHANGELOG.md).
