/*
 * libbzon: BZON (Binary + Zip Object Notation)
 *
 * Public API. The binary format is specified in docs/SPEC.md, and docs/API.md explains
 * the API and its compatibility promise.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef BZON_H
#define BZON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Library version (Semantic Versioning). CMakeLists.txt reads it from here.
 * BZON_VERSION_PRERELEASE is "" for a release, or e.g. "-rc1". */
#define BZON_VERSION_MAJOR 1
#define BZON_VERSION_MINOR 0
#define BZON_VERSION_PATCH 0
#define BZON_VERSION_PRERELEASE "-rc4"

/* Marks the public functions. BZON_SHARED is defined for a shared libbzon and the code
 * that uses it (the CMake target does both); BZON_BUILDING only inside the library. */
#if !defined(BZON_SHARED)
#  define BZON_API
#elif defined(_WIN32)
#  if defined(BZON_BUILDING)
#    define BZON_API __declspec(dllexport)
#  else
#    define BZON_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define BZON_API __attribute__((visibility("default")))
#else
#  define BZON_API
#endif

/* BZON container format version written in container headers (SPEC §5.1). */
#define BZON_FORMAT_VERSION 1

/* Layout version of the compiled almanac block (.bzal files, generated headers).
 * Bumped whenever the in-memory layout changes. */
#define BZON_ALMANAC_LAYOUT_VERSION 4

/* Alignment specifier usable from C11 and C++11. */
#if defined(__cplusplus)
#  define BZON_ALIGNED(n) alignas(n)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#  define BZON_ALIGNED(n) _Alignas(n)
#elif defined(_MSC_VER)
#  define BZON_ALIGNED(n) __declspec(align(n))
#else
#  define BZON_ALIGNED(n) __attribute__((aligned(n)))
#endif

/* Version of the library in use, e.g. "1.0.0" or "1.0.0-rc1". With a shared library it
 * can differ from the BZON_VERSION_* macros the caller was compiled with. */
BZON_API const char *bzon_version(void);

/* ------------------------------------------------------------------------ */
/* Errors                                                                    */
/* ------------------------------------------------------------------------ */

typedef enum bzon_status {
    BZON_OK = 0,
    BZON_E_NOMEM,            /* allocation failed */
    BZON_E_ARG,              /* invalid argument (NULL where not allowed, etc.) */
    BZON_E_ALMANAC,          /* almanac is invalid */
    BZON_E_ALMANAC_MISMATCH, /* container's almanac ID, fingerprint or identifier width
                                doesn't match */
    BZON_E_FORMAT,           /* container is malformed or corrupt */
    BZON_E_VERSION,          /* unknown format version or reserved flag set */
    BZON_E_UNSUPPORTED,      /* feature not available in this build or layout */
    BZON_E_TYPE,             /* value doesn't fit schema, or accessor used on wrong type */
    BZON_E_RANGE,            /* numeric value out of range, index out of bounds */
    BZON_E_NOT_FOUND,        /* key absent */
    BZON_E_LIMIT,            /* depth / size limit exceeded */
    BZON_E_JSON,             /* JSON syntax error */
    BZON_E_ZLIB,             /* inflate/deflate failure, or zlib Adler-32 mismatch */
    BZON_E_CHECKSUM,         /* CRC-32 mismatch */
    BZON_E_COMPRESSED        /* zero-copy accessor used on a compressed value */
} bzon_status;

typedef struct bzon_error {
    bzon_status status;
    char        message[160];  /* human-readable, NUL-terminated */
    uint64_t    offset;        /* byte offset in the input, if known (else 0) */
    char        path[128];     /* JSON pointer to the failing item, if known (else "") */
} bzon_error;

/* Short, static description of a status code. Never returns NULL. */
BZON_API const char *bzon_status_str(bzon_status s);

/* ------------------------------------------------------------------------ */
/* Memory                                                                    */
/* ------------------------------------------------------------------------ */

/* Custom allocator. Pass NULL wherever an allocator is accepted to use
 * malloc/realloc/free. If an allocator is given, all three functions must be set, and
 * returned memory must be aligned for any fundamental type (at least 8 bytes).
 * The library never passes a NULL ptr to realloc or free. */
typedef struct bzon_allocator {
    void *(*alloc)  (void *ctx, size_t size);
    void *(*realloc)(void *ctx, void *ptr, size_t old_size, size_t new_size);
    void  (*free)   (void *ctx, void *ptr, size_t size);
    void   *ctx;
} bzon_allocator;

/* Growable output buffer. Zero-initialise it, optionally setting .alloc before first
 * use. Functions that write to a buffer append to it; on failure they leave its size
 * as it was. Release the memory with bzon_buffer_free. */
typedef struct bzon_buffer {
    uint8_t              *data;
    size_t                size;
    size_t                capacity;
    const bzon_allocator *alloc;      /* NULL = malloc/realloc/free */
} bzon_buffer;

/* Free the buffer's memory and reset it to empty (keeping .alloc). NULL is allowed. */
BZON_API void bzon_buffer_free(bzon_buffer *buf);

/* ------------------------------------------------------------------------ */
/* Almanac description (SPEC §4)                                             */
/* ------------------------------------------------------------------------ */

typedef enum bzon_type {
    BZON_BOOL, BZON_U8, BZON_S8, BZON_U16, BZON_S16, BZON_U32, BZON_S32,
    BZON_U64, BZON_S64, BZON_F16, BZON_F32, BZON_F64,
    BZON_ENUM, BZON_STRING, BZON_BLOB, BZON_ARRAY, BZON_OBJECT,
    BZON_REF,                        /* reference to an entry in bzon_almanac_desc.defs */
    BZON_MAP                         /* string keys chosen by the data -> values of one schema */
} bzon_type;

typedef struct bzon_schema bzon_schema;

typedef struct bzon_property {
    const char        *name;
    const bzon_schema *schema;
    bool               required;
} bzon_property;

/*
 * One schema node. Unused fields must be zero, so designated initialisers work well:
 *
 *     static const bzon_schema zip = { .type = BZON_STRING, .has_length = true, .length = 5 };
 *
 * A schema node may be reused in several places of a description, but it is copied
 * at each place: every occurrence of an object gets its own key identifiers.
 * Recursive structures must use BZON_REF; a pointer cycle is an error.
 */
struct bzon_schema {
    bzon_type   type;
    bool        nullable;
    bool        has_length;          /* `length` is exact: string/blob bytes or array count */
    uint64_t    length;
    uint64_t    max_length;          /* hint only; 0 = unspecified (map: number of entries) */
    bool        compress;            /* string/blob: allow per-value compression (SPEC §6.3) */
    const char *description;         /* may be NULL */

    /* BZON_OBJECT */
    const bzon_property *properties;
    size_t               property_count;

    /* BZON_ARRAY. items == NULL means `items: false`. */
    const bzon_schema *const *prefix_items;
    size_t                    prefix_count;
    const bzon_schema        *items;

    /* BZON_ENUM */
    const char *const *enum_values;
    size_t             enum_count;

    /* BZON_REF: the name of an entry in bzon_almanac_desc.defs */
    const char *ref;

    /* BZON_MAP: the schema of every value (SPEC §6.6), and of the keys: a string, an
     * integer type or an enum, or a BZON_REF to one. keys == NULL means strings. */
    const bzon_schema *values;
    const bzon_schema *keys;
};

typedef struct bzon_def {
    const char        *name;
    const bzon_schema *schema;
} bzon_def;

typedef struct bzon_almanac_desc {
    const char        *id_string;    /* if non-NULL, ID = FNV-1a fold of this (SPEC §4.6)... */
    uint16_t           id;           /* ...otherwise this literal ID is used */
    const char        *description;  /* same field as root->description: set either (or both, equal) */
    const bzon_schema *root;
    const bzon_def    *defs;
    size_t             def_count;
} bzon_almanac_desc;

/* ------------------------------------------------------------------------ */
/* Compiled almanac                                                          */
/* ------------------------------------------------------------------------ */

typedef struct bzon_almanac bzon_almanac;   /* opaque, immutable once compiled */

/* Validate a description, resolve $refs, assign key identifiers (SPEC §4.5), compute
 * fixed sizes (SPEC §4.3) and build name lookup tables. Everything is deep-copied into
 * one relocatable block, so `desc` may be freed afterwards.
 * On failure *out is set to NULL and `err` (if non-NULL) describes the problem; its
 * `path` is a JSON pointer into the equivalent JSON almanac, e.g. "/properties/dob". */
BZON_API bzon_status bzon_almanac_compile(const bzon_almanac_desc *desc, const bzon_allocator *alloc,
                                          bzon_almanac **out, bzon_error *err);

/* Parse the JSON form of an almanac (SPEC §4) and compile it. Property order is kept.
 * On failure, err->path is a JSON pointer into the document and err->offset the byte
 * offset of the offending value (or of the syntax error). */
BZON_API bzon_status bzon_almanac_from_json(const char *json, size_t len, const bzon_allocator *alloc,
                                            bzon_almanac **out, bzon_error *err);

/* Write the almanac in its JSON form, appended to `out`. Compiling the result gives a
 * byte-identical almanac. Keyword order is canonical, so the text may differ from the
 * original document. */
BZON_API bzon_status bzon_almanac_to_json(const bzon_almanac *a, bool pretty, bzon_buffer *out);

/* Rebuild a pointer-based description from a compiled almanac. It does not depend on
 * `a`; free it with bzon_almanac_desc_free. Compiling the result gives a byte-identical
 * almanac. The root's description is returned in desc->description. */
BZON_API bzon_status bzon_almanac_to_desc(const bzon_almanac *a, const bzon_allocator *alloc,
                                          bzon_almanac_desc **out);
BZON_API void bzon_almanac_desc_free(bzon_almanac_desc *desc, const bzon_allocator *alloc);

/* Binary almanac files (.bzal): a 32-byte header plus the compiled block exactly as it
 * sits in memory. A cache for one byte order and BZON_ALMANAC_LAYOUT_VERSION, not an
 * interchange format: on a mismatch, load fails with BZON_E_UNSUPPORTED. */
enum {
    /* Use `data` directly instead of copying it. It must stay valid and unmodified for
     * the almanac's lifetime and be 8-byte aligned. */
    BZON_ALM_LOAD_IN_PLACE = 1u << 0,
    /* Skip the CRC and the structural check. Only for data you produced yourself. */
    BZON_ALM_LOAD_TRUSTED  = 1u << 1
};

/* Append the .bzal form of `a` to `out`. */
BZON_API bzon_status bzon_almanac_save(const bzon_almanac *a, bzon_buffer *out);

/* Load a .bzal file. Unless BZON_ALM_LOAD_TRUSTED is given, the CRC is checked and the
 * block must be exactly what the compiler would produce, so untrusted files are safe. */
BZON_API bzon_status bzon_almanac_load(const void *data, size_t size, uint32_t flags,
                                       const bzon_allocator *alloc, bzon_almanac **out, bzon_error *err);

/* Free a compiled almanac. NULL is allowed. */
BZON_API void bzon_almanac_free(bzon_almanac *a);

/* The 16-bit almanac ID written into container headers. */
BZON_API uint16_t bzon_almanac_id(const bzon_almanac *a);

/* The 32-bit schema fingerprint written into container headers (SPEC §4.8). It changes
 * whenever names, types, order, lengths, nullability, compression or enum values do, so
 * a container written before such an edit is rejected even if $id stayed the same. */
BZON_API uint32_t bzon_almanac_fingerprint(const bzon_almanac *a);

/* Identifier width I in bytes (1 or 2), fixed by the highest key identifier. */
BZON_API unsigned bzon_almanac_id_width(const bzon_almanac *a);

/* Number of key identifiers, which is also the highest identifier (0 if none). */
BZON_API unsigned bzon_almanac_key_count(const bzon_almanac *a);

/* Almanac ID for a string $id: 32-bit FNV-1a over the bytes, folded to 16 bits. */
BZON_API uint16_t bzon_almanac_id_from_string(const char *s, size_t len);

/* ------------------------------------------------------------------------ */
/* Value tree                                                                */
/* ------------------------------------------------------------------------ */

/* A schema-agnostic, JSON-like document. Every value belongs to one bzon_doc, which
 * owns its memory: values are freed together with the doc. */
typedef struct bzon_doc   bzon_doc;
typedef struct bzon_value bzon_value;

typedef enum bzon_kind {
    BZON_KIND_NULL, BZON_KIND_BOOL, BZON_KIND_INT, BZON_KIND_UINT, BZON_KIND_FLOAT,
    BZON_KIND_STRING, BZON_KIND_BLOB, BZON_KIND_ARRAY, BZON_KIND_OBJECT
} bzon_kind;

/* NULL if the allocator is incomplete or the allocation fails. */
BZON_API bzon_doc *bzon_doc_new(const bzon_allocator *alloc);
BZON_API void      bzon_doc_free(bzon_doc *doc);   /* NULL is allowed */

/* Constructors copy their input into the doc. On allocation failure they return NULL
 * and mark the doc as failed; bzon_encode then returns BZON_E_NOMEM for any tree in
 * that doc, so a builder can chain calls and check once at the end. */
BZON_API bzon_value *bzon_new_null  (bzon_doc *d);
BZON_API bzon_value *bzon_new_bool  (bzon_doc *d, bool v);
BZON_API bzon_value *bzon_new_int   (bzon_doc *d, int64_t v);
BZON_API bzon_value *bzon_new_uint  (bzon_doc *d, uint64_t v);
BZON_API bzon_value *bzon_new_float (bzon_doc *d, double v);
BZON_API bzon_value *bzon_new_string(bzon_doc *d, const char *s, size_t len);
BZON_API bzon_value *bzon_new_blob  (bzon_doc *d, const void *p, size_t len);
BZON_API bzon_value *bzon_new_array (bzon_doc *d);
BZON_API bzon_value *bzon_new_object(bzon_doc *d);

/* Add a value to an array, or set an object member (replacing an existing member of the
 * same name in its original position). A map (BZON_MAP) is built as an object too: its
 * members are the entries, in any order. Both values must belong to the same doc. A value
 * may be added in several places, but must not contain itself.
 * Errors: BZON_E_ARG (NULL, other doc, or v == container; BZON_E_NOMEM instead if the
 * doc has failed), BZON_E_TYPE (container has the wrong kind), BZON_E_NOMEM. */
BZON_API bzon_status bzon_array_push(bzon_value *arr, bzon_value *v);
BZON_API bzon_status bzon_object_set(bzon_value *obj, const char *key, bzon_value *v);

/* Reading a tree. Accessors used on the wrong kind return 0, false or NULL. INT and
 * UINT values can be read with either integer accessor when the value fits, and
 * bzon_value_float accepts every numeric kind. */
BZON_API bzon_kind   bzon_value_kind  (const bzon_value *v);                         /* NULL -> NULL kind */
BZON_API bzon_value *bzon_object_get  (const bzon_value *obj, const char *key);      /* NULL if absent */
BZON_API bzon_value *bzon_array_get   (const bzon_value *arr, size_t i);             /* NULL if out of range */
BZON_API size_t      bzon_value_count (const bzon_value *v);                         /* array/object size */
BZON_API bool        bzon_object_entry(const bzon_value *obj, size_t i, const char **key, bzon_value **val);
BZON_API bool        bzon_value_bool  (const bzon_value *v);
BZON_API int64_t     bzon_value_int   (const bzon_value *v);
BZON_API uint64_t    bzon_value_uint  (const bzon_value *v);
BZON_API double      bzon_value_float (const bzon_value *v);
BZON_API const char *bzon_value_string(const bzon_value *v, size_t *len);   /* NUL-terminated */
BZON_API const void *bzon_value_blob  (const bzon_value *v, size_t *len);

/* ------------------------------------------------------------------------ */
/* Encoding (SPEC §5, §6)                                                    */
/* ------------------------------------------------------------------------ */

/* Default limit on inflated data (1 GiB), shared with the decoder. */
#define BZON_DEFAULT_MAX_UNCOMPRESSED_SIZE (UINT64_C(1) << 30)
/* Default limit on nesting of arrays and objects, shared with the decoder. */
#define BZON_DEFAULT_MAX_DEPTH 256u
/* Largest accepted max_depth: deeper recursion could overflow a thread's stack. */
#define BZON_MAX_DEPTH_LIMIT 4096u

enum {
    BZON_ENC_COMPRESS             = 1u << 0,  /* zlib-compress the data section (Z=1) */
    BZON_ENC_IGNORE_UNKNOWN       = 1u << 1,  /* drop object keys the almanac doesn't have */
    BZON_ENC_NO_CHECKSUM          = 1u << 2,  /* omit the CRC-32 trailer */
    BZON_ENC_NO_VALUE_COMPRESSION = 1u << 3   /* store `compress` fields raw (tag 0x00) */
};

/* Options structs may gain fields in a minor release, and zero will always mean the
 * default for a new one. So initialise them by name, or zero them and then assign:
 *     bzon_encode_opts o = { .level = -1, .flags = BZON_ENC_COMPRESS };
 * Note `level`: 0 is zlib's "no compression", and -1 the default. */
typedef struct bzon_encode_opts {
    uint32_t flags;      /* BZON_ENC_* */
    int      level;      /* zlib level 0-9, or -1 for the default */
    uint32_t max_depth;  /* 0 = BZON_DEFAULT_MAX_DEPTH; at most BZON_MAX_DEPTH_LIMIT */
    uint64_t max_uncompressed_size;  /* 0 = BZON_DEFAULT_MAX_UNCOMPRESSED_SIZE: fail with
                                        BZON_E_LIMIT rather than write a container that
                                        inflates to more. Readers need the same limit in
                                        bzon_decode_opts to read a larger one. */
} bzon_encode_opts;      /* NULL = defaults: uncompressed, with checksum */

/* Encode the tree `root` as a container for almanac `a` and append it to `out`.
 * The offset width W is the smallest that fits (SPEC §5.2). On failure `out` keeps its
 * size, and err->path is a JSON pointer to the failing value in the tree.
 * Errors: BZON_E_TYPE (value doesn't match the schema: wrong kind, unknown or missing
 * key, unknown enum value, wrong length, invalid UTF-8 or base64), BZON_E_RANGE (number
 * doesn't fit), BZON_E_LIMIT (too deep, too large, or over max_uncompressed_size), BZON_E_UNSUPPORTED
 * (BZON_ENC_COMPRESS in a build without zlib), BZON_E_ZLIB, BZON_E_NOMEM, BZON_E_ARG.
 *
 * Values of `compress` fields are deflated one by one and stored compressed only when
 * that is smaller (even at W = 5); values under 16 bytes are always stored. Inside a
 * BZON_ENC_COMPRESS container they are always stored (SPEC §6.3). Without zlib,
 * everything is stored, which is still valid. */
BZON_API bzon_status bzon_encode(const bzon_almanac *a, const bzon_value *root,
                                 const bzon_encode_opts *opts, bzon_buffer *out, bzon_error *err);

/* ------------------------------------------------------------------------ */
/* JSON bridge                                                               */
/* ------------------------------------------------------------------------ */

/* Parse JSON text into a tree in `doc`. Integers that fit int64 become INT, larger ones
 * UINT, and every other number FLOAT. A repeated object key replaces the earlier value.
 * Errors: BZON_E_JSON, BZON_E_LIMIT (nesting deeper than 1024), BZON_E_RANGE (number
 * beyond double), BZON_E_NOMEM; err->offset is the byte offset and the message starts
 * with "line L, column C: ". */
BZON_API bzon_status bzon_json_parse(const char *json, size_t len, bzon_doc *doc,
                                     bzon_value **out, bzon_error *err);

/* JSON text -> container: bzon_json_parse then bzon_encode, using out's allocator.
 * Encoding errors also get err->offset and a "line L, column C: " prefix that point at
 * the failing value in the JSON text. */
BZON_API bzon_status bzon_encode_json(const bzon_almanac *a, const char *json, size_t len,
                                      const bzon_encode_opts *opts, bzon_buffer *out, bzon_error *err);

/* ------------------------------------------------------------------------ */
/* Reading: reader and cursor (SPEC §7)                                      */
/* ------------------------------------------------------------------------ */

/* May gain fields in a minor release, like bzon_encode_opts: zero means the default. */
typedef struct bzon_decode_opts {
    uint64_t max_uncompressed_size;  /* 0 = BZON_DEFAULT_MAX_UNCOMPRESSED_SIZE (1 GiB):
                                        limits a compressed container's data
                                        section, each compressed value, and the total
                                        inflated by one decode; protects against zip bombs */
    uint32_t max_depth;              /* 0 = BZON_DEFAULT_MAX_DEPTH; at most BZON_MAX_DEPTH_LIMIT */
    bool     verify_checksum;        /* check the CRC-32 trailer at open (reads the whole file) */
    bool     validate;               /* full structural validation at open; implies verify_checksum */
    bool     validate_utf8;          /* also check that strings are UTF-8; implies validate */
} bzon_decode_opts;                  /* NULL = all defaults */

typedef struct bzon_reader bzon_reader;

/* Open a container. Without validation this checks the header and the root's bounds
 * only: O(1). A stored container is read in place, so `data` must outlive the reader; a
 * compressed one (Z=1) is inflated into memory the reader owns. Error offsets in a
 * compressed container count as if it were stored: header, then the inflated data.
 * Errors: BZON_E_FORMAT, BZON_E_VERSION, BZON_E_ALMANAC_MISMATCH, BZON_E_CHECKSUM,
 * BZON_E_UNSUPPORTED (compressed container in a build without zlib), BZON_E_ZLIB,
 * BZON_E_LIMIT,
 * BZON_E_NOMEM, BZON_E_ARG. */
BZON_API bzon_status bzon_reader_open(const bzon_almanac *a, const void *data, size_t size,
                                      const bzon_decode_opts *opts, const bzon_allocator *alloc,
                                      bzon_reader **out, bzon_error *err);
BZON_API void        bzon_reader_close(bzon_reader *r);   /* NULL is allowed */

/* A position in a container: a small value, copied freely, valid while its reader lives.
 * Treat the fields as private. A zeroed cursor is invalid; functions given one return
 * BZON_E_ARG. Cursors only check the bytes they touch, so on a container that was not
 * validated at open, any accessor may return BZON_E_FORMAT. */
typedef struct bzon_cursor {
    const bzon_reader *reader;
    const void        *schema;
    const uint8_t     *payload;
    uint64_t           size;
    uint8_t            flags;
} bzon_cursor;

BZON_API bzon_cursor bzon_root(const bzon_reader *r);

BZON_API bzon_type   bzon_cursor_type(bzon_cursor c);       /* the schema's type, never BZON_REF */
BZON_API bool        bzon_cursor_is_null(bzon_cursor c);

/* Navigation. BZON_E_NOT_FOUND for an absent key (or one the almanac doesn't have),
 * BZON_E_RANGE for an index out of bounds, BZON_E_TYPE on the wrong type or on null.
 * bzon_cursor_key also looks up an entry of a map. */
BZON_API bzon_status bzon_cursor_key   (bzon_cursor obj, const char *key, bzon_cursor *out);
BZON_API bzon_status bzon_cursor_key_id(bzon_cursor obj, uint16_t key_id, bzon_cursor *out);
BZON_API bzon_status bzon_cursor_index (bzon_cursor arr, uint64_t index, bzon_cursor *out);
/* Elements of an array or entries of a map; 0 for other types or on error. */
BZON_API uint64_t    bzon_cursor_count (bzon_cursor arr);

/* Maps (SPEC §6.6). Lookups are binary searches: O(log N) key comparisons, and no value
 * is touched. BZON_E_NOT_FOUND if the map has no such key.
 *
 * bzon_cursor_map_get takes the key as text and works on every map. String keys are
 * UTF-8 bytes, compared bytewise, and may contain NUL. For a map with integer keys the
 * text is the number in canonical decimal ("300", "-5"), and for enum keys the value's
 * name; any other text is not found. bzon_cursor_key and bzon_cursor_path do the same.
 *
 * bzon_cursor_map_get_int and _uint look up a typed key by number with no parsing: an
 * integer key by value, an enum key by its index (a constant from a generated header).
 * A number the key type cannot hold is not found. BZON_E_TYPE on a string-keyed map. */
BZON_API bzon_status bzon_cursor_map_get     (bzon_cursor map, const char *key, size_t key_len,
                                              bzon_cursor *out);
BZON_API bzon_status bzon_cursor_map_get_int (bzon_cursor map, int64_t key, bzon_cursor *out);
BZON_API bzon_status bzon_cursor_map_get_uint(bzon_cursor map, uint64_t key, bzon_cursor *out);

/* Entry `index` (0 <= index < bzon_cursor_count) in O(1); BZON_E_RANGE past the end.
 * Entries are in ascending key order: bytewise for strings, numeric for integers, by
 * index for enums.
 *
 * bzon_cursor_map_entry_at gives the key as a cursor of the map's key type, to read
 * with bzon_cursor_string, bzon_cursor_int, bzon_cursor_uint or bzon_cursor_enum. It
 * works on every map. `key` and `value` may each be NULL.
 *
 * bzon_cursor_map_entry is the shortcut for string keys: `*key` points into the
 * container and is NOT NUL-terminated. `key`, `key_len` and `value` may each be NULL.
 * BZON_E_TYPE on a map with typed keys. */
BZON_API bzon_status bzon_cursor_map_entry_at(bzon_cursor map, uint64_t index, bzon_cursor *key,
                                              bzon_cursor *value);
BZON_API bzon_status bzon_cursor_map_entry   (bzon_cursor map, uint64_t index, const char **key,
                                              size_t *key_len, bzon_cursor *value);

/* RFC 6901 JSON pointer from c, e.g. "/41/firstName". "" is c itself. A segment names a
 * property, an array index or a map key. */
BZON_API bzon_status bzon_cursor_path(bzon_cursor c, const char *pointer, bzon_cursor *out);

/* Scalars. The integer accessors read any integer type whose value fits the result
 * (BZON_E_RANGE otherwise); bzon_cursor_double reads any numeric type. */
BZON_API bzon_status bzon_cursor_bool  (bzon_cursor c, bool *out);
BZON_API bzon_status bzon_cursor_int   (bzon_cursor c, int64_t *out);
BZON_API bzon_status bzon_cursor_uint  (bzon_cursor c, uint64_t *out);
BZON_API bzon_status bzon_cursor_double(bzon_cursor c, double *out);
/* Enum index and name (a NUL-terminated string owned by the almanac); either may be NULL. */
BZON_API bzon_status bzon_cursor_enum  (bzon_cursor c, uint32_t *index, const char **name);

/* Zero-copy pointers into the container, valid while the reader lives. Strings are NOT
 * NUL-terminated. BZON_E_COMPRESSED for a value stored compressed (SPEC §6.3). */
BZON_API bzon_status bzon_cursor_string(bzon_cursor c, const char **data, size_t *len);
BZON_API bzon_status bzon_cursor_blob  (bzon_cursor c, const void **data, size_t *len);

/* For strings and blobs, stored or compressed alike. */
BZON_API bool        bzon_cursor_is_compressed(bzon_cursor c);
BZON_API bzon_status bzon_cursor_data_size(bzon_cursor c, uint64_t *size);   /* uncompressed size */
/* Copy the bytes into dst (at least data_size bytes). */
BZON_API bzon_status bzon_cursor_data_copy(bzon_cursor c, void *dst, size_t dst_size);
/* Or into memory from the reader's allocator; release it with bzon_free. */
BZON_API bzon_status bzon_cursor_data_alloc(bzon_cursor c, void **out, size_t *len);
BZON_API void        bzon_free(const bzon_reader *r, void *p, size_t len);

/* Iterate over the present keys of an object (in almanac order) or over the elements of
 * an array. bzon_iter_next returns false at the end or on an error: bzon_iter_status
 * tells them apart. `key` is NULL for arrays. Maps are not iterated this way, because
 * their keys are not NUL-terminated: use bzon_cursor_map_entry. */
typedef struct bzon_iter {
    bzon_cursor parent;
    uint64_t    pos, index;
    bzon_status status;
} bzon_iter;

BZON_API bzon_iter   bzon_iter_begin(bzon_cursor obj_or_arr);
BZON_API bool        bzon_iter_next(bzon_iter *it, const char **key, bzon_cursor *value);
BZON_API bzon_status bzon_iter_status(const bzon_iter *it);

/* Decode the subtree at c into a value tree in `doc` (fully checked). Enums become their
 * names, unsigned integers UINT, signed INT, floats FLOAT, and maps objects whose
 * members are in key order. */
BZON_API bzon_status bzon_cursor_to_value(bzon_cursor c, bzon_doc *doc, bzon_value **out);

/* Decode a whole container into a new doc (free with bzon_doc_free). Every byte is
 * checked, as with `validate`. Strings and blobs are copied: `data` may be freed after. */
BZON_API bzon_status bzon_decode(const bzon_almanac *a, const void *data, size_t size,
                                 const bzon_decode_opts *opts, const bzon_allocator *alloc,
                                 bzon_doc **out_doc, bzon_value **out_root, bzon_error *err);

/* ------------------------------------------------------------------------ */
/* JSON output                                                               */
/* ------------------------------------------------------------------------ */

enum { BZON_JSON_PRETTY = 1u << 0 };

/* Write a tree as JSON, appended to `out`. Floats use the shortest text that reads back
 * as the same value at the precision they were decoded from (an f32 6.1 prints as 6.1).
 * Blobs are base64 strings. Errors: BZON_E_RANGE (NaN or infinity), BZON_E_LIMIT (deeper
 * than BZON_MAX_DEPTH_LIMIT), BZON_E_NOMEM, BZON_E_ARG. */
BZON_API bzon_status bzon_json_write(const bzon_value *v, uint32_t flags, bzon_buffer *out, bzon_error *err);

/* Container -> JSON text, without building a tree. Same checks as bzon_decode. */
BZON_API bzon_status bzon_decode_json(const bzon_almanac *a, const void *data, size_t size,
                                      const bzon_decode_opts *opts, uint32_t json_flags,
                                      bzon_buffer *out, bzon_error *err);

#ifdef __cplusplus
}
#endif

#endif /* BZON_H */
