# libbzon C API

This is the public API of `libbzon` 1.0. The binary format is defined in [SPEC.md](SPEC.md).

## Overview

| Layer | Purpose | Typical user |
|---|---|---|
| **Almanac** | Load or build a schema and compile it into an immutable, shareable object | everyone |
| **Cursor** | Zero-copy, lazy navigation of an encoded container. Reads one key or element without decoding the rest. | games, hot paths |
| **Value tree** | Build data in memory to encode, or decode a whole container (or subtree) into a tree | tools, general use |
| **JSON bridge** | JSON ↔ value tree ↔ BZON | research pipelines, the tools, tests |

Everything is in one header, `bzon.h`.

## Conventions

- **C11**, no global mutable state. Builds warning-free with `-Wall -Wextra -Wpedantic`.
- Fallible functions return `bzon_status`, where `BZON_OK == 0`. Functions that take a `bzon_error *err` fill it with details on failure. `err` may be `NULL`.
- Sizes and lengths are `size_t` in memory and `uint64_t` for values that come from the wire. On 32-bit targets, a wire value that doesn't fit in `size_t` gives `BZON_E_LIMIT`.
- All allocation goes through an optional `bzon_allocator`. Passing `NULL` uses `malloc`/`realloc`/`free`.
- **Thread safety:** a compiled `bzon_almanac` is immutable, so any number of threads can share it. Readers, docs and buffers belong to one thread at a time.

## Versions and compatibility

libbzon follows [Semantic Versioning](https://semver.org). `BZON_VERSION_MAJOR`, `_MINOR`, `_PATCH` and `_PRERELEASE` give the version of the header, and `bzon_version()` that of the library in use.

- **The API is stable within a major version.** Code that compiles with 1.x compiles with any later 1.y, and behaves the same except for bug fixes.
- **The ABI is stable only within a minor version.** A minor release may add fields to public structs. Recompile when you move to a new minor version. The soname contains it (`libbzon.so.1.0`), so a program never loads a shared library that doesn't match. With a static library this makes no difference.
- **Initialise public structs by name, or zero them first.** In a new field, zero always means the default. `bzon_encode_opts` has one older exception: set `level` to `-1`, because `0` means no compression.
- **Status codes, types and flags may be added** in a minor release, so give a `switch` over them a `default`.
- Treat the fields of `bzon_cursor` and `bzon_iter` as private. The text of error messages and anything in `src/` may change at any time.
- **The format has its own version** (`BZON_FORMAT_VERSION`), which is `0x01` whatever the library version is. `.bzal` files and generated headers depend on `BZON_ALMANAC_LAYOUT_VERSION`, which may change in a minor release. A mismatch is always detected; regenerate them.

## Errors

```c
typedef enum bzon_status {
    BZON_OK = 0,
    BZON_E_NOMEM,            /* allocation failed */
    BZON_E_ARG,              /* invalid argument (NULL where not allowed, etc.) */
    BZON_E_ALMANAC,          /* almanac is invalid (bad keyword, bad $ref, infinite type, >65535 keys...) */
    BZON_E_ALMANAC_MISMATCH, /* container's almanac ID, fingerprint or identifier width
                                doesn't match */
    BZON_E_FORMAT,           /* container is malformed or corrupt */
    BZON_E_VERSION,          /* unknown format version or reserved flag set */
    BZON_E_UNSUPPORTED,      /* e.g. compressed container but built without zlib */
    BZON_E_TYPE,             /* value doesn't fit schema, or accessor used on wrong type */
    BZON_E_RANGE,            /* numeric value out of range for its type, index out of bounds */
    BZON_E_NOT_FOUND,        /* key absent */
    BZON_E_LIMIT,            /* depth / size limit exceeded */
    BZON_E_JSON,             /* JSON syntax error */
    BZON_E_ZLIB,             /* inflate/deflate failure, or zlib Adler-32 mismatch */
    BZON_E_CHECKSUM,         /* container CRC-32 trailer mismatch (SPEC §5.4) */
    BZON_E_COMPRESSED        /* zero-copy accessor used on a compressed value; use the _copy variant */
} bzon_status;

typedef struct bzon_error {
    bzon_status status;
    char        message[160];  /* human-readable, NUL-terminated */
    uint64_t    offset;        /* byte offset in input (container or JSON text), if known */
    char        path[128];     /* JSON pointer of the failing value, e.g. "/3/employee/name", if known */
} bzon_error;

const char *bzon_status_str(bzon_status s);
```

## Memory

```c
typedef struct bzon_allocator {
    void *(*alloc)  (void *ctx, size_t size);
    void *(*realloc)(void *ctx, void *ptr, size_t old_size, size_t new_size);
    void  (*free)   (void *ctx, void *ptr, size_t size);
    void   *ctx;
} bzon_allocator;

/* Growable output buffer. Zero-initialise, or set .alloc before first use.
 * Functions that write to a buffer append to it, and leave its size unchanged on failure. */
typedef struct bzon_buffer {
    uint8_t              *data;
    size_t                size;
    size_t                capacity;
    const bzon_allocator *alloc;
} bzon_buffer;

void bzon_buffer_free(bzon_buffer *buf);
```

The functions pass old and new sizes so that arena and pool allocators, which are common in game engines, don't need to keep their own size headers. The library never passes a `NULL` pointer to `realloc` or `free`.

## Almanac

### Describing an almanac in C

These public structs can be written as `static const` data, so a game can ship its almanacs with no JSON parsing at runtime.

```c
typedef enum bzon_type {
    BZON_BOOL, BZON_U8, BZON_S8, BZON_U16, BZON_S16, BZON_U32, BZON_S32,
    BZON_U64, BZON_S64, BZON_F16, BZON_F32, BZON_F64,
    BZON_ENUM, BZON_STRING, BZON_BLOB, BZON_ARRAY, BZON_OBJECT,
    BZON_REF,                        /* resolved to the target's type at compile time */
    BZON_MAP                         /* string keys chosen by the data (SPEC §6.6) */
} bzon_type;

typedef struct bzon_schema   bzon_schema;
typedef struct bzon_property {
    const char        *name;
    const bzon_schema *schema;
    bool               required;
} bzon_property;

struct bzon_schema {
    bzon_type   type;
    bool        nullable;
    bool        has_length;          /* if true, `length` is exact (string/blob bytes, array count) */
    uint64_t    length;
    uint64_t    max_length;          /* hint only; 0 = unspecified. For a map: its entry count */
    bool        compress;            /* string/blob: allow per-value zlib compression (SPEC §6.3) */
    const char *description;         /* may be NULL */

    /* BZON_OBJECT */
    const bzon_property *properties;  size_t property_count;
    /* BZON_ARRAY: items == NULL means `items: false` */
    const bzon_schema *const *prefix_items; size_t prefix_count;
    const bzon_schema *items;
    /* BZON_ENUM */
    const char *const *enum_values;  size_t enum_count;
    /* BZON_REF: name of an entry in bzon_almanac_desc.defs */
    const char *ref;
    /* BZON_MAP: the schema of every value, and of the keys: a string, an integer type
     * or an enum, or a BZON_REF to one. keys == NULL means strings. */
    const bzon_schema *values;
    const bzon_schema *keys;
};

typedef struct bzon_def { const char *name; const bzon_schema *schema; } bzon_def;

typedef struct bzon_almanac_desc {
    const char        *id_string;    /* if non-NULL, ID = FNV-1a fold of this (SPEC §4.6) ... */
    uint16_t           id;           /* ... otherwise this literal ID is used */
    const char        *description;
    const bzon_schema *root;
    const bzon_def    *defs;  size_t def_count;
} bzon_almanac_desc;
```

### Compiling, loading, saving

```c
typedef struct bzon_almanac bzon_almanac;   /* opaque, immutable once compiled */

/* Validates the description, resolves $refs, assigns key identifiers (SPEC §4.5),
 * computes fixed sizes and builds per-object name→id hash tables.
 * The compiled almanac deep-copies everything; `desc` may be freed afterwards. */
bzon_status bzon_almanac_compile(const bzon_almanac_desc *desc, const bzon_allocator *alloc,
                                 bzon_almanac **out, bzon_error *err);

/* Parse the JSON form (SPEC §4) and compile it. Preserves property order.
 * On failure err->path is a JSON pointer into the document, err->offset the byte offset
 * of the offending value, and the message starts with "line L, column C: ". */
bzon_status bzon_almanac_from_json(const char *json, size_t len, const bzon_allocator *alloc,
                                   bzon_almanac **out, bzon_error *err);

/* Serialise back to the JSON form, in canonical keyword order. Compiling the output gives
 * a byte-identical almanac. */
bzon_status bzon_almanac_to_json(const bzon_almanac *a, bool pretty, bzon_buffer *out);

/* Rebuild a pointer-based description from a compiled almanac (allocated; free with
 * bzon_almanac_desc_free). The compiled form uses offsets, not pointers (see below),
 * so it cannot hand out a bzon_almanac_desc view directly. */
bzon_status bzon_almanac_to_desc(const bzon_almanac *a, const bzon_allocator *alloc,
                                 bzon_almanac_desc **out);
void        bzon_almanac_desc_free(bzon_almanac_desc *desc, const bzon_allocator *alloc);

uint16_t bzon_almanac_id(const bzon_almanac *a);
uint32_t bzon_almanac_fingerprint(const bzon_almanac *a);           /* SPEC §4.8 */
unsigned bzon_almanac_id_width(const bzon_almanac *a);              /* I: 1 or 2 (SPEC §5.2) */
unsigned bzon_almanac_key_count(const bzon_almanac *a);             /* highest key identifier */
uint16_t bzon_almanac_id_from_string(const char *s, size_t len);      /* SPEC §4.6 */
void     bzon_almanac_free(bzon_almanac *a);
```

### Binary almanac files

A compiled almanac can be saved and loaded as a binary file (`.bzal`). This skips JSON parsing and compiling at startup, and lets a game embed its almanacs in the executable.

The file is the compiled almanac **exactly as it sits in memory**, after a small header. To make that possible, the implementation keeps each compiled almanac in **one contiguous, relocatable block**:

- everything lives in one allocation: schema nodes, property tables, name→id hash tables, fixed sizes, and every string (property names, enum values, descriptions, `$defs` names);
- internal references are **offsets from the start of the block**, never pointers;
- only fixed-width integer types are used, laid out with explicit padding, so the layout is the same on 32-bit and 64-bit builds.

Saving writes the block. Loading reads it back and uses it as is.

File header (32 bytes, then the block):

| Offset | Size | Field |
|---|---|---|
| 0  | 4 | Magic `"BZAL"` |
| 4  | 2 | Layout version. Bumped whenever the in-memory layout changes. |
| 6  | 1 | Byte order of the block: `1` = little-endian, `2` = big-endian |
| 7  | 1 | Reserved, `0` |
| 8  | 2 | Almanac ID |
| 10 | 2 | Reserved, `0` |
| 12 | 4 | CRC-32 of the block (same CRC-32 as SPEC §5.4) |
| 16 | 8 | Block size in bytes |
| 24 | 8 | Reserved, `0` |

```c
enum {
    BZON_ALM_LOAD_IN_PLACE = 1u << 0,  /* use `data` directly, with no copy. It must stay valid and
                                          unmodified for the almanac's lifetime and be 8-byte aligned. */
    BZON_ALM_LOAD_TRUSTED  = 1u << 1,  /* skip CRC and structural checks (data you built yourself) */
};

bzon_status bzon_almanac_save(const bzon_almanac *a, bzon_buffer *out);
bzon_status bzon_almanac_load(const void *data, size_t size, uint32_t flags,
                              const bzon_allocator *alloc, bzon_almanac **out, bzon_error *err);
```

- **Portability.** A `.bzal` file is a cache of the compiled form for one byte order and one library layout version. It is not an interchange format. On a mismatch, `bzon_almanac_load` fails with `BZON_E_UNSUPPORTED`. The caller should then fall back to the JSON almanac, and can rebuild the `.bzal` from it. The JSON form (SPEC §4) is still the portable, canonical almanac. Binary almanacs are a library feature, not part of the BZON format.
- **Safety.** Unless `BZON_ALM_LOAD_TRUSTED` is set, loading checks the CRC, then rebuilds the description from the block with bounds-checked reads (every offset in range, every string terminated, every node reached exactly once), compiles that description again and requires the result to be **byte-identical** to the block. So a loaded block is always one the compiler could have produced, and untrusted `.bzal` files are safe to load. This costs about as much as compiling from C structs: still much cheaper than parsing JSON, but `BZON_ALM_LOAD_TRUSTED` skips it for files you built yourself.
- **Lossless.** Descriptions and property order are kept, so `save` → `load` → `bzon_almanac_to_json` gives the same almanac back.
- **One description for the root.** The almanac's `description` and the root schema's `description` are the same field (in JSON both are the top-level `"description"`). A C description may set either one, or both if they are equal.
- **Embedding.** `bzonc` (see [Tools](#tools)) can emit the block as a C header, so the almanac is compiled into the game. Loading it in place costs no parsing and no copy, only the allocation of a small handle.

## Cursor API (lazy reading)

This is the main reading API. Opening a stored (uncompressed) container is O(1) and allocates nothing beyond the reader. A cursor is a small struct passed by value, so navigating allocates nothing at all.

```c
typedef struct bzon_decode_opts {    /* zero fields mean the defaults */
    uint64_t max_uncompressed_size;  /* default 1 GiB, for a compressed container's data section,
                                        each compressed value, and the total inflated by one decode */
    uint32_t max_depth;              /* default 256, at most 4096; bounds recursion on recursive almanacs */
    bool     verify_checksum;        /* check the CRC-32 trailer at open, if present (reads the whole file) */
    bool     validate;               /* full structural validation at open (SPEC §10); implies verify_checksum */
    bool     validate_utf8;          /* also check strings are valid UTF-8 (implies validate) */
} bzon_decode_opts;                  /* NULL = defaults */

typedef struct bzon_reader bzon_reader;

/* Stored containers are read in place: `data` must outlive the reader.
 * Compressed containers are inflated into a buffer the reader owns; error offsets then
 * count as if the container were stored (header, then the inflated data section). */
bzon_status bzon_reader_open(const bzon_almanac *a, const void *data, size_t size,
                             const bzon_decode_opts *opts, const bzon_allocator *alloc,
                             bzon_reader **out, bzon_error *err);
void        bzon_reader_close(bzon_reader *r);

typedef struct bzon_cursor {         /* treat as opaque; fields may change */
    const bzon_reader *reader;
    const void        *schema;       /* compiled schema node */
    const uint8_t     *payload;
    uint64_t           size;
    uint8_t            flags;        /* null, etc. */
} bzon_cursor;

bzon_cursor bzon_root(const bzon_reader *r);

/* Introspection */
bzon_type   bzon_cursor_type(bzon_cursor c);       /* never BZON_REF */
bool        bzon_cursor_is_null(bzon_cursor c);

/* Navigation. These walk key blocks or index the offset table (SPEC §7) and
 * return BZON_E_NOT_FOUND for an absent key and BZON_E_RANGE for a bad index. */
bzon_status bzon_cursor_key  (bzon_cursor obj, const char *key, bzon_cursor *out);
/* Same, by key identifier (e.g. a constant from a bzonc-generated header): no name hashing. */
bzon_status bzon_cursor_key_id(bzon_cursor obj, uint16_t key_id, bzon_cursor *out);
bzon_status bzon_cursor_index(bzon_cursor arr, uint64_t index,  bzon_cursor *out);
uint64_t    bzon_cursor_count(bzon_cursor c);      /* array elements or map entries; 0 for anything else */

/* Maps (SPEC §6.6). bzon_cursor_map_get takes the key as text and works on every map:
 * a string key is its bytes (with a length: not NUL-terminated, and NUL is allowed),
 * an integer key is the number in plain decimal ("300", "-5"), an enum key is the
 * value's name. Text that is no key of the map's type is BZON_E_NOT_FOUND.
 * bzon_cursor_key(map, "name", &out) does the same for a C string. */
bzon_status bzon_cursor_map_get     (bzon_cursor map, const char *key, size_t key_len, bzon_cursor *out);
/* Integer and enum keys by number, with no parsing: an integer key by value, an enum
 * key by its index. BZON_E_TYPE on a map with string keys. */
bzon_status bzon_cursor_map_get_int (bzon_cursor map, int64_t key,  bzon_cursor *out);
bzon_status bzon_cursor_map_get_uint(bzon_cursor map, uint64_t key, bzon_cursor *out);

/* Entry `index` in key order: ascending bytes for strings, numeric for integers, by
 * index for enums. BZON_E_RANGE past the last entry. The key comes as a cursor of the
 * map's key type: read it with bzon_cursor_string, _int, _uint or _enum. Works on
 * every map. `key` and `value` may each be NULL. */
bzon_status bzon_cursor_map_entry_at(bzon_cursor map, uint64_t index, bzon_cursor *key, bzon_cursor *value);
/* The shortcut for string keys: the key points into the container. `key`, `key_len`
 * and `value` may each be NULL. BZON_E_TYPE on a map with integer or enum keys. */
bzon_status bzon_cursor_map_entry   (bzon_cursor map, uint64_t index,
                                     const char **key, size_t *key_len, bzon_cursor *value);

/* RFC 6901 JSON pointer, e.g. "/3/employee/projects/0/tasks/1/title". "" = c itself.
 * A segment under a map is a key as text, with "~1" for "/" and "~0" for "~". */
bzon_status bzon_cursor_path (bzon_cursor c, const char *pointer, bzon_cursor *out);

/* Scalar access. Integer accessors accept any integer type whose value fits
 * (BZON_E_RANGE otherwise); bzon_cursor_double accepts any numeric type. */
bzon_status bzon_cursor_bool  (bzon_cursor c, bool *out);
bzon_status bzon_cursor_int   (bzon_cursor c, int64_t *out);
bzon_status bzon_cursor_uint  (bzon_cursor c, uint64_t *out);
bzon_status bzon_cursor_double(bzon_cursor c, double *out);
bzon_status bzon_cursor_enum  (bzon_cursor c, uint32_t *index, const char **name);

/* Zero-copy: pointers into the container buffer, valid while the reader lives.
 * Strings are NOT NUL-terminated. Return BZON_E_COMPRESSED for a value stored
 * with per-value compression (SPEC §6.3). */
bzon_status bzon_cursor_string(bzon_cursor c, const char **data, size_t *len);
bzon_status bzon_cursor_blob  (bzon_cursor c, const void **data, size_t *len);

/* Work for stored and compressed values alike. */
bool        bzon_cursor_is_compressed(bzon_cursor c);
bzon_status bzon_cursor_data_size(bzon_cursor c, uint64_t *uncompressed_size); /* no inflate */
/* Copy (inflating if needed) into a caller buffer of at least data_size bytes,
 * e.g. straight into a GPU staging buffer. */
bzon_status bzon_cursor_data_copy(bzon_cursor c, void *dst, size_t dst_size);
/* Or let the library allocate; free with the reader's allocator via bzon_free(). */
bzon_status bzon_cursor_data_alloc(bzon_cursor c, void **out, size_t *len);
void        bzon_free(const bzon_reader *r, void *p, size_t len);

/* Iteration over object keys (present ones only, in almanac order) or array elements.
 * Not for maps, whose keys are not NUL-terminated: loop over bzon_cursor_map_entry
 * from 0 to bzon_cursor_count. */
typedef struct bzon_iter { bzon_cursor parent; uint64_t pos, index; bzon_status status; } bzon_iter;
bzon_iter bzon_iter_begin(bzon_cursor obj_or_arr);
bool      bzon_iter_next (bzon_iter *it, const char **key /* NULL for arrays */, bzon_cursor *value);
/* bzon_iter_next returns false at the end, or on a malformed container; check bzon_iter_status(). */
bzon_status bzon_iter_status(const bzon_iter *it);

/* Decode a subtree into a value tree, checking all of it (see below). */
bzon_status bzon_cursor_to_value(bzon_cursor c, bzon_doc *doc, bzon_value **out);
```

### Reading a file without loading it

The reader takes a pointer, not a file handle. To read from a large file without loading all of it, **memory-map it** (`mmap`, or `CreateFileMapping` and `MapViewOfFile` on Windows) and pass the mapping to `bzon_reader_open`. The operating system then loads only the pages that the cursors touch, plus some read-ahead. For this to work:

- the container must be stored, not written with `BZON_ENC_COMPRESS` (`bzon -z`), which is inflated whole at open. Per-value `compress` is fine: each value is inflated when it is read;
- leave `validate` and `verify_checksum` off, because they read the whole file;
- keep the file mapped, and unchanged, until the reader is closed: strings and blobs point into the mapping.

A cursor checks only the bytes it reads. On a container that was not validated at open, any accessor may therefore return `BZON_E_FORMAT`, and a lookup can succeed in a container that is malformed elsewhere (for example one missing a `required` key it was not asked for). Open with `validate`, or use `bzon_decode`, to check everything.

For per-value compression, strings and blobs share one set of `data` accessors. The type check (string vs blob) is the only difference between them.

A map lookup is a binary search over the map's keys. It reads none of the values, so finding one texture among thousands in a memory-mapped pack touches a few pages of keys and then that texture. On a container that was not validated, a map whose keys are out of order can make a lookup miss a key that is there. It cannot make one read out of bounds.

```c
bzon_cursor textures, tex;
if (bzon_cursor_key_id(bzon_root(r), ALM_PACK_KEY_TEXTURES, &textures) == BZON_OK &&
    bzon_cursor_map_get(textures, name, name_len, &tex) == BZON_OK) { /* bzon_cursor_data_copy(tex, ...) */ }

for (uint64_t i = 0, n = bzon_cursor_count(textures); i < n; i++) {   /* every entry, in key order */
    const char *key; size_t key_len;
    if (bzon_cursor_map_entry(textures, i, &key, &key_len, &tex) != BZON_OK) break;
    printf("%.*s\n", (int)key_len, key);
}
```

With integer or enum keys (`"keys": { "type": "u32" }`, or an enum), the keys are a packed column of numbers and a lookup compares numbers:

```c
bzon_cursor entities, e, key;
if (bzon_cursor_key_id(bzon_root(r), ALM_WORLD_KEY_ENTITIES, &entities) == BZON_OK &&
    bzon_cursor_map_get_uint(entities, entity_id, &e) == BZON_OK) { /* ... */ }

bzon_cursor_map_get_uint(resist, ALM_WORLD_ELEMENT_POISON, &e);     /* an enum key, by its constant */

for (uint64_t i = 0, n = bzon_cursor_count(entities); i < n; i++) {   /* in numeric order */
    uint64_t id;
    if (bzon_cursor_map_entry_at(entities, i, &key, &e) != BZON_OK) break;
    bzon_cursor_uint(key, &id);
}
```

The text form reaches the same entries, so paths need nothing special: `bzon_cursor_path(root, "/entities/300/name", &out)`. It accepts exactly one spelling of each number. `"0300"` is not a key, and is not found.

Example: read one field from a large roster without touching anything else.

```c
bzon_reader *r;
if (bzon_reader_open(roster_almanac, buf, len, NULL, NULL, &r, &err) != BZON_OK) { /* ... */ }

bzon_cursor name;
const char *s; size_t n;
if (bzon_cursor_path(bzon_root(r), "/41/firstName", &name) == BZON_OK &&
    bzon_cursor_string(name, &s, &n) == BZON_OK)
    printf("%.*s\n", (int)n, s);

bzon_reader_close(r);
```

## Value tree

The tree is a schema-agnostic, JSON-like document. All of its values are owned by a `bzon_doc` arena and freed together.

```c
typedef struct bzon_doc   bzon_doc;
typedef struct bzon_value bzon_value;

typedef enum bzon_kind {
    BZON_KIND_NULL, BZON_KIND_BOOL, BZON_KIND_INT, BZON_KIND_UINT, BZON_KIND_FLOAT,
    BZON_KIND_STRING, BZON_KIND_BLOB, BZON_KIND_ARRAY, BZON_KIND_OBJECT
} bzon_kind;

bzon_doc   *bzon_doc_new (const bzon_allocator *alloc);
void        bzon_doc_free(bzon_doc *doc);

/* Constructors copy their input into the doc. On allocation failure they return NULL
 * and mark the doc as failed; bzon_encode on a failed doc returns BZON_E_NOMEM, so
 * builders can chain calls without checking each one. */
bzon_value *bzon_new_null  (bzon_doc *d);
bzon_value *bzon_new_bool  (bzon_doc *d, bool v);
bzon_value *bzon_new_int   (bzon_doc *d, int64_t v);
bzon_value *bzon_new_uint  (bzon_doc *d, uint64_t v);
bzon_value *bzon_new_float (bzon_doc *d, double v);
bzon_value *bzon_new_string(bzon_doc *d, const char *s, size_t len);
bzon_value *bzon_new_blob  (bzon_doc *d, const void *p, size_t len);
bzon_value *bzon_new_array (bzon_doc *d);
bzon_value *bzon_new_object(bzon_doc *d);

/* Both values must belong to the same doc. A value may be added in several places,
 * but must not contain itself (the encoder's depth limit stops such a cycle). */
bzon_status bzon_array_push(bzon_value *arr, bzon_value *v);
bzon_status bzon_object_set(bzon_value *obj, const char *key, bzon_value *v); /* replaces existing, in place */

/* Reading a tree. Accessors used on the wrong kind return 0, false or NULL. INT and UINT
 * can be read with either integer accessor when the value fits; bzon_value_float reads
 * every numeric kind. */
bzon_kind   bzon_value_kind  (const bzon_value *v);
bzon_value *bzon_object_get  (const bzon_value *obj, const char *key);   /* NULL if absent */
bzon_value *bzon_array_get   (const bzon_value *arr, size_t i);
size_t      bzon_value_count (const bzon_value *v);                       /* array/object size */
bool        bzon_object_entry(const bzon_value *obj, size_t i, const char **key, bzon_value **val);
bool        bzon_value_bool  (const bzon_value *v);
int64_t     bzon_value_int   (const bzon_value *v);
uint64_t    bzon_value_uint  (const bzon_value *v);
double      bzon_value_float (const bzon_value *v);
const char *bzon_value_string(const bzon_value *v, size_t *len); /* NUL-terminated copy */
const void *bzon_value_blob  (const bzon_value *v, size_t *len);
```

### How tree values map to almanac types when encoding

| Almanac type | Accepted tree kinds | Notes |
|---|---|---|
| integers | INT, UINT, or FLOAT with an integral value (`3.0`, `1e3`) | range-checked → `BZON_E_RANGE`; other floats → `BZON_E_TYPE` |
| floats | FLOAT, INT, UINT | `f16`/`f32`: finite input that overflows to ±inf → `BZON_E_RANGE` |
| bool | BOOL | |
| enum | STRING | must match a listed value → `BZON_E_TYPE` |
| string | STRING | must be valid UTF-8 → `BZON_E_TYPE`; with `length`, exactly that many bytes |
| blob | BLOB, or STRING holding **base64** | base64 is how blobs travel through JSON: standard alphabet, padded, no whitespace |
| array / object | ARRAY / OBJECT | object keys must exist in the almanac (unless `BZON_ENC_IGNORE_UNKNOWN`) |
| map | OBJECT | string keys: any, each valid UTF-8 → `BZON_E_TYPE`. Integer keys: the number in plain decimal (`"300"`, `"-5"`); other text (`"0300"`, `"+5"`, `"3.0"`) → `BZON_E_TYPE`, a number the key type cannot hold → `BZON_E_RANGE`. Enum keys: a listed value → `BZON_E_TYPE`. The encoder sorts the entries, so the order of the tree's members does not matter |
| nullable anything | NULL also accepted | |

Other encoding errors are `BZON_E_TYPE` too: a missing `required` property, an unknown key, or an array with the wrong number of elements. `err->path` is a JSON pointer to the failing value in the tree (for example `/employee/projects/0/tasks/1/status`). `bzon_encode_json` also sets `err->offset` to the value's position in the JSON text and starts the message with `line L, column C: `.

`bzon_json_parse` makes INT for integers that fit `int64_t`, UINT for larger ones up to `UINT64_MAX`, and FLOAT for every other number. A repeated object key replaces the earlier value.

Decoding produces INT for signed types, UINT for unsigned types, FLOAT for floats, and STRING (the name) for enums. A map decodes to an OBJECT whose members are in key order, whatever order they were encoded from: a map does not keep insertion order. That is ascending bytes for string keys, numeric order for integer keys (`"2"` before `"10"`), and the enum's own order for enum keys. Integer and enum keys become the member names, as the same text the encoder takes.

Tree and JSON object keys are NUL-terminated strings, so a map key that contains a NUL byte can be read through cursors but not built with `bzon_object_set`. Since `bzon_object_set` and `bzon_json_parse` replace a repeated key, a tree never holds a map key twice; in JSON input, the last value of a repeated key wins.

## Encoding and decoding

```c
enum {
    BZON_ENC_COMPRESS        = 1u << 0,  /* zlib-compress the whole data section (Z=1) */
    BZON_ENC_IGNORE_UNKNOWN  = 1u << 1,  /* drop object keys not in the almanac instead of failing */
    BZON_ENC_NO_CHECKSUM     = 1u << 2,  /* omit the CRC-32 trailer on uncompressed containers */
    BZON_ENC_NO_VALUE_COMPRESSION = 1u << 3, /* store `compress` fields raw (tag 0x00), e.g. for speed */
};

typedef struct bzon_encode_opts {
    uint32_t flags;
    int      level;      /* zlib level 0-9, -1 = default */
    uint32_t max_depth;  /* nesting of arrays and objects; 0 = 256, at most 4096 */
    uint64_t max_uncompressed_size;  /* 0 = 1 GiB: fail with BZON_E_LIMIT rather than write
                                        a container that inflates to more */
} bzon_encode_opts;      /* NULL = defaults (no compression) */

/* Values of `compress` fields are deflated first, and kept raw unless that saves bytes
 * even at W = 5 (values under 16 bytes are always raw; so is every value inside a
 * BZON_ENC_COMPRESS container); then sizes are computed bottom-up to pick the minimal W (SPEC §5.2),
 * then everything is written. A CRC-32 trailer is added unless BZON_ENC_COMPRESS or
 * BZON_ENC_NO_CHECKSUM is set. Output is appended to `out`. */
bzon_status bzon_encode(const bzon_almanac *a, const bzon_value *root,
                        const bzon_encode_opts *opts, bzon_buffer *out, bzon_error *err);

/* Decode a whole container into a new doc. Every byte is checked, as with `validate`,
 * including the CRC-32 trailer. Strings and blobs are copied, so the input buffer may be
 * freed afterwards. Errors carry the JSON pointer of the failing value and its byte
 * offset in the container. */
bzon_status bzon_decode(const bzon_almanac *a, const void *data, size_t size,
                        const bzon_decode_opts *opts, const bzon_allocator *alloc,
                        bzon_doc **out_doc, bzon_value **out_root, bzon_error *err);
```

## JSON bridge

```c
bzon_status bzon_json_parse(const char *json, size_t len, bzon_doc *doc,
                            bzon_value **out, bzon_error *err);

enum { BZON_JSON_PRETTY = 1u << 0 };
bzon_status bzon_json_write(const bzon_value *v, uint32_t flags, bzon_buffer *out, bzon_error *err);

/* Convenience wrappers: JSON text → container, container → JSON text. */
bzon_status bzon_encode_json(const bzon_almanac *a, const char *json, size_t len,
                             const bzon_encode_opts *opts, bzon_buffer *out, bzon_error *err);
bzon_status bzon_decode_json(const bzon_almanac *a, const void *data, size_t size,
                             const bzon_decode_opts *opts, uint32_t json_flags,
                             bzon_buffer *out, bzon_error *err);
```

JSON rules:

- Integers are parsed exactly, including full-range `u64`/`s64`. They are not routed through `double`.
- Floats are written with the shortest decimal that round-trips **at the stored precision**. An `f32` holding `6.1` prints as `6.1`, not `6.099999904632568`. Trees remember the precision a float was decoded from; floats built with `bzon_new_float` are `f64`.
- Floats always look like floats: `2.0`, `-0.0`. Exponents from −5 to 15 use plain notation (`0.00001`, `1500000000000000.0`), others scientific (`1e+16`, `1e-7`). Output never depends on the C locale.
- NaN and ±Inf have no JSON form, so `bzon_json_write` fails with `BZON_E_RANGE` if it meets one.
- Blobs are written as standard base64 strings (RFC 4648, with padding).

## Tools

There are three command-line tools, all thin wrappers over the library:

- **`bzonc`**, the almanac compiler. It turns a JSON almanac into a binary `.bzal` file or a C/C++ header, at build time.
- **`bzon`**, the data tool. It converts, inspects and validates BZON files.
- **`ibzon`**, the browser. It shows BZON files full-screen in a terminal. POSIX systems only for now.

### `bzonc`: almanac compiler

```
bzonc almanac.json --check                   # compile and report errors only (exit code for CI)
bzonc almanac.json --dump                    # print key ids, fixed sizes, almanac ID
bzonc almanac.json -o scene.bzal             # binary almanac (format chosen by extension)
bzonc almanac.json -o alm_scene.h            # C/C++ header with the almanac embedded
bzonc scene.bzal   -o almanac.json           # decompile back to JSON
bzonc --id "game/scene-v1"                   # → 0x6d93
```

| Option | Meaning |
|---|---|
| `-o FILE` | Output. `.bzal` = binary, `.h`/`.hpp` = header, `.json` = JSON. `--format bzal\|header\|json` overrides the extension. |
| `--prefix NAME` | Prefix for generated C identifiers. Defaults to the output file name (`alm_scene.h` → `alm_scene` / `ALM_SCENE_`). |
| `--endian little\|big` | Byte order of the embedded block. Default `little`, which covers x86, ARM, and current consoles and phones. |
| `--split` | Write `alm_scene.h` with declarations and `alm_scene.c` with the data, for large almanacs or for keeping one copy across translation units. |
| `--no-data` | Header with constants only (IDs, key ids, enums). Use it when the almanac itself is loaded at runtime. |
| `--no-keys`, `--no-enums` | Leave out those constant groups. |
| `--depfile FILE` | Write a Make/Ninja depfile, so build systems rebuild when the JSON changes. |

The input may be a JSON almanac or a `.bzal` file (checked in full, as an untrusted file). Exit codes are 0 for success, 1 for an invalid almanac or an I/O error, and 2 for a usage error. Almanac errors are printed as `file:line:column: error: message (at /json/pointer)`, which IDEs and build logs pick up. A header is written only after the whole almanac has compiled and every generated name has been checked, so a failed run leaves the previous output untouched.

#### What the generated header contains

For the scene-graph almanac (SPEC §4.7, Example 3), `bzonc scene.almanac.json -o alm_scene.h` produces roughly:

```c
/* Generated by bzonc 1.0.0 from scene.almanac.json. DO NOT EDIT. */
#ifndef ALM_SCENE_H
#define ALM_SCENE_H

#include <bzon.h>

/* Fails at build time, not at runtime, if libbzon's layout changed since generation. */
#if BZON_ALMANAC_LAYOUT_VERSION != 4
#error "alm_scene.h is stale: regenerate it with this libbzon's bzonc"
#endif

#define ALM_SCENE_ID 0x6d93u   /* almanac ID, as written in container headers */
#define ALM_SCENE_FINGERPRINT 0x9feb1d32u   /* schema fingerprint, likewise */

/* Key identifiers (SPEC 4.5), named by schema path. Use with bzon_cursor_key_id(). */
#define ALM_SCENE_KEY_NODE_NAME     1u
#define ALM_SCENE_KEY_NODE_POSITION 2u
#define ALM_SCENE_KEY_NODE_MESH     3u
#define ALM_SCENE_KEY_NODE_CHILDREN 4u

/* The compiled almanac (.bzal file), 8-byte aligned for in-place loading. */
BZON_ALIGNED(8) static const unsigned char alm_scene_bzal[920] = {
    0x42, 0x5a, 0x41, 0x4c, 0x02, 0x00, 0x01, 0x00, 0x93, 0x6d, 0x00, 0x00,
    /* ... */
};

/* Load it in place: no parsing, no copy. Free with bzon_almanac_free(). */
static inline bzon_status alm_scene_load(bzon_almanac **out) {
    return bzon_almanac_load(alm_scene_bzal, sizeof alm_scene_bzal,
                             BZON_ALM_LOAD_IN_PLACE | BZON_ALM_LOAD_TRUSTED, NULL, out, NULL);
}

#endif /* ALM_SCENE_H */
```

Enum fields also get a C enum. For example, `status` in `samples/employees.almanac.json` generates:

```c
/* Enum at /items/properties/employee/properties/projects/items/properties/tasks/items/properties/status.
   Compare with the index from bzon_cursor_enum(). */
typedef enum alm_employees_status {
    ALM_EMPLOYEES_STATUS_PENDING     = 0,
    ALM_EMPLOYEES_STATUS_IN_PROGRESS = 1,
    ALM_EMPLOYEES_STATUS_COMPLETED   = 2
} alm_employees_status;
```

Naming rules:

- **Key constants** are `PREFIX_KEY_` plus the property's schema path, upper-cased, with array and map levels dropped (map keys are data, and have no constants). A path that passes through a `$defs` entry starts at the definition's name, as in `NODE_NAME` above. So `/employee/department/manager/name` becomes `ALM_EMPLOYEES_KEY_EMPLOYEE_DEPARTMENT_MANAGER_NAME`.
- **Enum constants** are `PREFIX_<FIELD>_<VALUE>`, and the type is `prefix_<field>`. FIELD is the name of the property that holds the enum, also through arrays (`tags: {items: {enum: …}}` gives `TAGS`). It is the definition's name for an enum that is itself a `$defs` entry, and `ROOT` for an enum root. A property that refers to a `$defs` enum uses that definition's type, which is emitted once.
- An enum written in a map's `keys` is named FIELD`_KEY` (`slots: {keys: {enum: …}}` gives `PREFIX_SLOTS_KEY_<VALUE>` and `prefix_slots_key`), which keeps it apart from an enum in the same map's values. Pass these constants to `bzon_cursor_map_get_uint`. A `keys` that refers to a `$defs` enum uses that definition's type.
- Enums with the same FIELD and the same values (say `status` in two objects) are emitted once. If their values differ, `bzonc` fails and names both.
- Characters other than ASCII letters and digits become `_`, one per character (so `état` gives `_TAT`). If the whole prefix starts with a digit, it gets a `_` in front. Name parts are upper-cased as they are, so `projectId` gives `PROJECTID`.
- If two generated names collide after this cleanup, `bzonc` fails and names both sources, rather than inventing a suffix. This covers keys, enum constants, enum types, and the fixed names (`PREFIX_ID`, `PREFIX_FINGERPRINT`, `PREFIX_H`, `prefix_bzal`, `prefix_load`).

Other properties of the header:

- It compiles as **C99/C11 and as C++** (the tests build it with `-std=c99`, the default C11 flags, and `-std=c++11`, all with `-Wpedantic -Werror`). `BZON_ALIGNED` is defined in `bzon.h` and maps to `_Alignas`, `alignas`, or the compiler attribute.
- **Single header vs. split:** the default is one header with `static const` data, the simplest thing to drop into a game. Compilers discard it from translation units that don't call `alm_scene_load`. For a big almanac included from many files, use `--split` so the data exists once.
- Output is **deterministic**: the same input always gives byte-identical files, so generated headers can be committed and diffed. Only the input's file name (not its directory) appears in the output.
- **`--split`** writes `alm_scene.c` next to `alm_scene.h` (`.cpp` next to `.hpp`), with `extern "C"` declarations in the header.
- **`--endian big`** byte-swaps every integer field of the block. Such a header loads only on big-endian targets; a mismatch is reported by `alm_scene_load` as `BZON_E_UNSUPPORTED`.

Reading with generated constants (no strings at all on the hot path):

```c
bzon_almanac *alm;
alm_scene_load(&alm);                                   /* once at startup */

bzon_cursor node = bzon_root(reader), mesh;
if (bzon_cursor_key_id(node, ALM_SCENE_KEY_NODE_MESH, &mesh) == BZON_OK &&
    !bzon_cursor_is_null(mesh)) { /* ... */ }
```

#### CMake integration

The library installs `BzonAlmanac.cmake`, which wraps `bzonc` so almanacs are rebuilt as part of the build:

```cmake
find_package(bzon REQUIRED)

bzon_add_almanac(mygame                       # target that uses the header
    ALMANAC  assets/scene.almanac.json
    OUTPUT   alm_scene.h                      # written into the build tree; include dir is added
    # PREFIX alm_scene   SPLIT   ENDIAN little   (optional)
)
```

Editing the JSON regenerates the header on the next build. Almanac errors show up as build errors, reported with the JSON file and line.

- The header (and with `SPLIT` its `.c`) is added to the target's sources. Its directory is added to the include path as `PUBLIC`, so a library that carries almanacs passes them on.
- The target must link `bzon::bzon` itself.
- Other options: `NO_DATA`, `NO_KEYS`, `NO_ENUMS`.
- Within libbzon's own build (`add_subdirectory`), the function is available without `find_package`.

### `bzon`: data tool

```
bzon encode   -a almanac.json in.json  -o out.bzon [-z] [--level N]
bzon decode   -a almanac.json in.bzon  [-o out.json] [--pretty]
bzon get      -a almanac.json in.bzon  /3/employee/name
bzon inspect  -a almanac.json in.bzon         # dump header and block structure with offsets
bzon validate -a almanac.json in.bzon [--utf8]   # includes CRC-32 and inflating compressed values
```

`-a` accepts either a JSON almanac or a `.bzal` file. `-` reads stdin or writes stdout.

- **Exit codes:** 0 success, 1 invalid input, 2 usage error.
- **`--max-size SIZE`** works with every command. It sets `max_uncompressed_size`, the limit on inflated data (default 1 GiB), for example `--max-size 4G`. A file encoded with a higher limit needs it for reading too.
- **`encode`** writes only on success. It takes `-z`/`--compress`, `--level N`, `--no-checksum`, `--no-value-compression` and `--ignore-unknown`. Errors point into the JSON as `file:line:column: error: message (at /path)`.
- **`decode`** and **`validate`** report errors in containers as `file: error: message (at /path, byte N)`. Offsets in a compressed container count in its inflated layout. `--utf8` also checks strings.
- **`get`** reads lazily: only the path and the subtree it selects are checked. A map key in the path is escaped as in any JSON pointer: `/textures/ui~1button` for the key `ui/button`. Integer and enum keys are written as text: `/entities/300/name`, `/resist/poison`. It prints the subtree as JSON (`--pretty` to indent). `--raw` writes a string's or blob's bytes instead, inflated if needed: the way to pull a binary asset out of a file.
- **`inspect`** decodes the header by hand, so it can describe broken files. It checks the schema fingerprint and the CRC-32 trailer, then lists every value as `offset size path value`:
  - the offset is where the value's payload starts;
  - the value shows key ids, the array or map layout, and the stored versus inflated size of compressed values;
  - `--depth N` limits nesting, and `--items N` limits elements per array and entries per map (default 10).
  - It ends with the result of full validation.

### `ibzon`: browser

```
ibzon almanac.json              # list the BZON files of this almanac in the current directory
ibzon almanac.json assets/      # ... or in another directory
ibzon almanac.json level.bzon   # open one file
```

The almanac is a JSON almanac or a `.bzal` file, as for `bzon`. `ibzon` runs on POSIX systems (Linux, macOS, the BSDs) and needs no terminal library; it is not built on Windows yet.

- **The file list** shows the folders of the directory, and those of its files that are containers written with the given almanac: same almanac ID and same schema fingerprint. Containers of other almanacs are counted but not listed. Enter opens a folder or a file; `.` shows names that start with a dot, and `r` reads the directory again.
- **An open file** shows the container's header at the top: size, format version, the offset width `W` and identifier width `I`, whether the data section is compressed, and the CRC-32. Below it is one object, array or map at a time, a row per key, element or map entry with its type and value. Enter opens the selected row, Left goes back out, and `c` closes the file and returns to the list.
- **The selected value** is described under the list: its JSON pointer, what the almanac says about it (type, `nullable`, `compress`, `length`, key identifier, required or optional), the size and offset of its payload, and how it is stored. For a string or blob that is whether it is compressed, with its stored and inflated sizes; for an array, whether it is packed or has an offset table.
- **Strings and blobs** open in a viewer (Enter): text for a string, a hex dump for a blob. `x` writes the bytes to a file, inflated if needed, under a name you can edit. Relative names are relative to the directory of the file list. An existing file is replaced only after a `y`.
- **Validation.** Files are memory-mapped and read lazily, so a large stored container opens at once and the browser reads only what it shows. Files up to 16 MiB are validated when they are opened; for larger ones press `v`. A file that fails validation can still be browsed, and the header says what is wrong and where.
- **Keys:** arrows or `h` `j` `k` `l`, Page Up and Page Down, Home and End (`g`, `G`), Enter, `x` extract, `v` validate, `c` close the file, `q` quit.
- **`--max-size SIZE`** is the limit on inflated data, as for `bzon`.
- **`--play KEYS [--size COLSxROWS]`** runs the keys as if they were typed, prints the last screen as plain text and exits, for scripts and tests. Keys are characters, or names such as `<enter>`, `<down>` and `<esc>` (`ibzon --help` lists them). For example, `ibzon almanac.json level.bzon --play "jjx<enter>"` moves down two rows and writes that value, if it is a string or blob, to a file.
- **Exit codes:** 0 success, 1 a file that cannot be opened, 2 usage error.

## Build and layout

- **CMake** (≥ 3.16), C11. The library builds static or shared (`BUILD_SHARED_LIBS`). A shared build exports only the functions marked `BZON_API`. If you use a shared libbzon on Windows without its CMake target, define `BZON_SHARED`.
- Options:
  - `BZON_WITH_ZLIB` (default `ON`): uses the system zlib via `find_package(ZLIB)`. With `OFF`:
    - compressed containers and compressed values are rejected with `BZON_E_UNSUPPORTED`;
    - `BZON_ENC_COMPRESS` fails the same way;
    - `compress` fields are written raw (tag `0x00`), which is still valid;
    - CRC-32 keeps working, because the library has its own implementation. (Bundling miniz as an alternative for console targets can come later.)
  - `BZON_BUILD_TOOLS` (default `ON`; builds `bzonc`, `bzon` and, on POSIX systems, `ibzon`), `BZON_BUILD_TESTS`.
  - `BZON_BUILD_FUZZERS` (default `OFF`) instruments the build for fuzzing. It uses libFuzzer when the compiler has it, and otherwise the coverage-guided driver in `fuzz/` (clang's `trace-pc-guard`). Test builds always build the fuzz targets and run them briefly over a seed corpus. Fuzzing needs a POSIX system.
  - `BZON_BUILD_BENCHMARKS` (default `ON` for a top-level build; needs `BZON_BUILD_TOOLS`) builds `bzon_bench`, see [BENCHMARKS.md](BENCHMARKS.md).
  - `BZON_INSTALL` (default `ON` for a top-level build): install rules and a CMake package (`find_package(bzon)` gives `bzon::bzon`, `bzon::bzonc` and `bzon_add_almanac`).
  - When cross-compiling a game, build `bzonc` for the host and point `bzon_add_almanac` at it with `BZON_BZONC_EXECUTABLE`.

```
include/bzon.h
src/
  almanac.c      compile into the relocatable block, id assignment, fixed sizes, name→id hashing
  almanac_bin.c  .bzal save/load and block validation
  almanac_json.c JSON <-> almanac
  encode.c       tree → container (size pass + write pass)
  reader.c       header, inflate, cursor navigation, skipping
  decode.c       one walker for full validation (SPEC §10), container → tree and container → JSON
  value.c        doc arena and value tree
  json.c         JSON parser/writer (order-preserving, exact ints, shortest floats)
  util.c         f16 conversion, FNV-1a, CRC-32, base64, little-endian helpers
tools/bzonc.c    almanac compiler (bzal / header / json emitters)
tools/bzon.c     data tool
tools/ibzon.c    browser (POSIX)
tools/common.c   helpers shared by the tools
cmake/BzonAlmanac.cmake   bzon_add_almanac()
tests/           unit tests, golden files, round-trip tests over samples/
fuzz/            fuzz targets (decode, reader, encode, almanac_json, bzal, json_parse), a seed
                 corpus generator, and a coverage-guided driver for compilers without libFuzzer;
                 see fuzz/README.md
bench/           bzon_bench: throughput and random-access latency against JSON, on generated
                 datasets; see docs/BENCHMARKS.md
```

## Implementation milestones

All complete as of 1.0.

1. **Almanac**: C structs, `bzon_almanac_compile` producing the single relocatable block, id assignment, fixed-size calculation, `$ref` resolution and cycle checks. Golden tests of key ids for every SPEC example.
2. **JSON** parser and writer, plus `bzon_almanac_from_json` / `to_json`, and `.bzal` save/load. Round-trip tests: JSON → compile → save → load → JSON is unchanged.
3. **Value tree + encoder** (uncompressed) and the CRC-32 trailer. Golden test: SPEC §8's 46 bytes, byte for byte.
4. **Reader + cursor + decoder**. Round-trip `samples/*.json` through encode → decode → JSON.
5. **zlib**: whole-container and per-value compression.
6. **`bzonc`** with header generation and `bzon_add_almanac`. Golden-file tests of generated headers, compiled as both C and C++.
7. **Validation pass, fuzzers, `bzon` data tool.**
8. **Benchmarks**: encode/decode throughput and random-access latency compared with parsing JSON ([BENCHMARKS.md](BENCHMARKS.md)).
9. **Maps** (SPEC §6.6): the `map` type, sorted keys with an offset table, binary-search lookup through cursors. Golden test: SPEC §8's 31 bytes.
10. **Integer and enum map keys**: the `keys` schema, a packed key column sorted by value, lookups by number. Golden test: SPEC §8's second map example.
