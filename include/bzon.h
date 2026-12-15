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
 * malloc/realloc/free. If an allocator is given, all three functions must be set. */
typedef struct bzon_allocator {
    void *(*alloc)  (void *ctx, size_t size);
    void *(*realloc)(void *ctx, void *ptr, size_t old_size, size_t new_size);
    void  (*free)   (void *ctx, void *ptr, size_t size);
    void   *ctx;
} bzon_allocator;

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
    const char        *description;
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
