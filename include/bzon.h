/*
 * libbzon: BZON (Binary + Zip Object Notation)
 *
 * Public API. The binary format is specified in docs/SPEC.md and the full planned
 * API in docs/API.md. This header declares only what is implemented so far.
 */
#ifndef BZON_H
#define BZON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BZON_VERSION_MAJOR 0
#define BZON_VERSION_MINOR 1
#define BZON_VERSION_PATCH 0

/* BZON container format version written in container headers (SPEC §5.1). */
#define BZON_FORMAT_VERSION 0

/* Layout version of the compiled almanac block (.bzal files, generated headers).
 * Bumped whenever the in-memory layout changes. */
#define BZON_ALMANAC_LAYOUT_VERSION 1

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

/* ------------------------------------------------------------------------ */
/* Errors                                                                    */
/* ------------------------------------------------------------------------ */

typedef enum bzon_status {
    BZON_OK = 0,
    BZON_E_NOMEM,            /* allocation failed */
    BZON_E_ARG,              /* invalid argument (NULL where not allowed, etc.) */
    BZON_E_ALMANAC,          /* almanac is invalid */
    BZON_E_ALMANAC_MISMATCH, /* container's almanac ID or identifier width doesn't match */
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
const char *bzon_status_str(bzon_status s);

/* ------------------------------------------------------------------------ */
/* Memory                                                                    */
/* ------------------------------------------------------------------------ */

/* Custom allocator. Pass NULL wherever an allocator is accepted to use
 * malloc/realloc/free. If an allocator is given, all three functions must be set, and
 * returned memory must be aligned for any fundamental type (at least 8 bytes). */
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
void bzon_buffer_free(bzon_buffer *buf);

/* ------------------------------------------------------------------------ */
/* Almanac description (SPEC §4)                                             */
/* ------------------------------------------------------------------------ */

typedef enum bzon_type {
    BZON_BOOL, BZON_U8, BZON_S8, BZON_U16, BZON_S16, BZON_U32, BZON_S32,
    BZON_U64, BZON_S64, BZON_F16, BZON_F32, BZON_F64,
    BZON_ENUM, BZON_STRING, BZON_BLOB, BZON_ARRAY, BZON_OBJECT,
    BZON_REF                         /* reference to an entry in bzon_almanac_desc.defs */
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
    uint64_t    max_length;          /* hint only; 0 = unspecified */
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
bzon_status bzon_almanac_compile(const bzon_almanac_desc *desc, const bzon_allocator *alloc,
                                 bzon_almanac **out, bzon_error *err);

/* Parse the JSON form of an almanac (SPEC §4) and compile it. Property order is kept.
 * On failure, err->path is a JSON pointer into the document and err->offset the byte
 * offset of the offending value (or of the syntax error). */
bzon_status bzon_almanac_from_json(const char *json, size_t len, const bzon_allocator *alloc,
                                   bzon_almanac **out, bzon_error *err);

/* Write the almanac in its JSON form, appended to `out`. Compiling the result gives a
 * byte-identical almanac. Keyword order is canonical, so the text may differ from the
 * original document. */
bzon_status bzon_almanac_to_json(const bzon_almanac *a, bool pretty, bzon_buffer *out);

/* Rebuild a pointer-based description from a compiled almanac. It does not depend on
 * `a`; free it with bzon_almanac_desc_free. Compiling the result gives a byte-identical
 * almanac. The root's description is returned in desc->description. */
bzon_status bzon_almanac_to_desc(const bzon_almanac *a, const bzon_allocator *alloc,
                                 bzon_almanac_desc **out);
void bzon_almanac_desc_free(bzon_almanac_desc *desc, const bzon_allocator *alloc);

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
bzon_status bzon_almanac_save(const bzon_almanac *a, bzon_buffer *out);

/* Load a .bzal file. Unless BZON_ALM_LOAD_TRUSTED is given, the CRC is checked and the
 * block must be exactly what the compiler would produce, so untrusted files are safe. */
bzon_status bzon_almanac_load(const void *data, size_t size, uint32_t flags,
                              const bzon_allocator *alloc, bzon_almanac **out, bzon_error *err);

/* Free a compiled almanac. NULL is allowed. */
void bzon_almanac_free(bzon_almanac *a);

/* The 16-bit almanac ID written into container headers. */
uint16_t bzon_almanac_id(const bzon_almanac *a);

/* Identifier width I in bytes (1 or 2), fixed by the highest key identifier. */
unsigned bzon_almanac_id_width(const bzon_almanac *a);

/* Number of key identifiers, which is also the highest identifier (0 if none). */
unsigned bzon_almanac_key_count(const bzon_almanac *a);

/* Almanac ID for a string $id: 32-bit FNV-1a over the bytes, folded to 16 bits. */
uint16_t bzon_almanac_id_from_string(const char *s, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* BZON_H */
