/*
 * Internal: layout of a compiled almanac and helpers for reading it.
 *
 * A compiled almanac is one contiguous, relocatable block (docs/API.md, "Binary almanac
 * files"). Every reference inside it is a uint32_t offset from the start of the block,
 * and only fixed-width fields with explicit padding are used, so the same bytes are
 * valid on 32- and 64-bit builds. Offset 0 is the block header, so 0 also means "none".
 *
 * Changing anything in this file that affects the block layout requires bumping
 * BZON_ALMANAC_LAYOUT_VERSION in bzon.h.
 */
#ifndef BZON_ALMANAC_INTERNAL_H
#define BZON_ALMANAC_INTERNAL_H

#include "bzon.h"
#include "util.h"

/* Block header, at offset 0. */
typedef struct bzal_block {
    uint32_t size;            /* total block size in bytes */
    uint16_t layout_version;  /* BZON_ALMANAC_LAYOUT_VERSION */
    uint16_t almanac_id;
    uint32_t root;            /* node offset of the root schema */
    uint32_t description;     /* string offset, 0 = none */
    uint32_t id_string;       /* string offset if $id was a string, else 0 */
    uint32_t def_count;
    uint32_t defs;            /* offset of bzal_def[def_count], in declaration order */
    uint32_t key_count;       /* highest key identifier (0 if there are no keys) */
    uint32_t keys;            /* offset of bzal_key[key_count + 1]; entry 0 is unused */
    uint32_t node_count;
    uint32_t nodes;           /* offset of uint32_t[node_count]: every node, in build order */
    uint32_t fingerprint;     /* schema fingerprint (SPEC §4.8) */
    uint8_t  id_width;        /* I: 1 or 2 */
    uint8_t  reserved[3];
} bzal_block;

/* Node flags. */
enum {
    BZAL_F_NULLABLE     = 1u << 0,  /* declared nullable on this node */
    BZAL_F_HAS_LENGTH   = 1u << 1,  /* `length` is exact */
    BZAL_F_COMPRESS     = 1u << 2,  /* string/blob per-value compression */
    BZAL_F_EFF_NULLABLE = 1u << 3,  /* nullable here, or anywhere along this node's $ref chain */
    BZAL_F_INNER_FIXED  = 1u << 4,  /* a non-null value has constant encoded size `size` */
    BZAL_F_PACKED       = 1u << 5   /* array: every element schema is fixed-size (SPEC §6.5);
                                       map: the values schema is (SPEC §6.6) */
};

/* One schema node. 56 bytes, 8-byte aligned. */
typedef struct bzal_node {
    uint8_t  type;            /* bzon_type as declared; BZON_REF for references */
    uint8_t  flags;           /* BZAL_F_* */
    uint16_t scratch;         /* used during compilation only; always 0 in a finished block */
    uint32_t description;     /* string offset, 0 = none */
    uint64_t length;          /* exact length, if BZAL_F_HAS_LENGTH */
    uint64_t max_length;      /* hint, 0 = unspecified */
    uint64_t size;            /* S (SPEC §4.3) of a non-null value, if BZAL_F_INNER_FIXED */
    uint32_t count;           /* object: properties; array: prefix items; enum: values */
    uint32_t list;            /* object: bzal_prop[count]; array: uint32_t node[count];
                                 enum: uint32_t string[count]; map: the keys node */
    uint32_t items;           /* array: items node, 0 = `items: false`;
                                 map: the values node;
                                 ref: the resolved target node (never itself a ref) */
    uint32_t ref_name;        /* ref: string offset of the $defs name */
    uint32_t hash;            /* object/enum: uint32_t[hash_mask + 1] of (index + 1), 0 = empty */
    uint32_t hash_mask;       /* hash table size - 1 (table size is a power of two) */
} bzal_node;

/* One object property. */
typedef struct bzal_prop {
    uint32_t name;            /* string offset */
    uint32_t node;            /* schema node offset */
    uint16_t id;              /* key identifier (SPEC §4.5) */
    uint8_t  required;
    uint8_t  reserved;
} bzal_prop;

typedef struct bzal_def {
    uint32_t name;            /* string offset */
    uint32_t node;            /* schema node offset */
} bzal_def;

/* Key identifier table entry. */
typedef struct bzal_key {
    uint32_t object;          /* node offset of the object that declares the property */
    uint32_t prop;            /* offset of its bzal_prop */
} bzal_key;

/* The layout must be identical on every platform with the same byte order. */
_Static_assert(sizeof(bzal_block) == 52, "bzal_block layout");
_Static_assert(sizeof(bzal_node) == 56, "bzal_node layout");
_Static_assert(sizeof(bzal_prop) == 12, "bzal_prop layout");
_Static_assert(sizeof(bzal_def) == 8, "bzal_def layout");
_Static_assert(sizeof(bzal_key) == 8, "bzal_key layout");

/* Strings are stored as: uint32_t length, bytes, NUL. A string offset points at the
 * bytes, so it can be used directly as a C string. */

/* The handle returned to users. */
struct bzon_almanac {
    const uint8_t  *block;
    size_t          block_size;
    size_t          block_capacity;   /* allocated size, passed back to the allocator */
    bzon_allocator  alloc;
    bool            owns_block;
};

/* ---- Read helpers (no bounds checks: the block is trusted once compiled/loaded) ---- */

static inline const bzal_block *bzal_header(const bzon_almanac *a) {
    return (const bzal_block *)(const void *)a->block;
}

static inline const bzal_node *bzal_node_at(const bzon_almanac *a, uint32_t off) {
    return (const bzal_node *)(const void *)(a->block + off);
}

static inline const char *bzal_str(const bzon_almanac *a, uint32_t off) {
    return off ? (const char *)(a->block + off) : NULL;
}

static inline uint32_t bzal_str_len(const bzon_almanac *a, uint32_t off) {
    uint32_t n;
    bzon_memcpy(&n, a->block + off - sizeof n, sizeof n);
    return n;
}

static inline const bzal_prop *bzal_props(const bzon_almanac *a, const bzal_node *obj) {
    return (const bzal_prop *)(const void *)(a->block + obj->list);
}

static inline const uint32_t *bzal_u32s(const bzon_almanac *a, uint32_t off) {
    return (const uint32_t *)(const void *)(a->block + off);
}

static inline const bzal_def *bzal_defs(const bzon_almanac *a) {
    return (const bzal_def *)(const void *)(a->block + bzal_header(a)->defs);
}

static inline const bzal_key *bzal_keys(const bzon_almanac *a) {
    return (const bzal_key *)(const void *)(a->block + bzal_header(a)->keys);
}

/* The node that carries the type information: the target for references, else itself.
 * Nullability must still be read from the original node (BZAL_F_EFF_NULLABLE). */
static inline const bzal_node *bzal_resolve(const bzon_almanac *a, const bzal_node *n) {
    return n->type == BZON_REF ? bzal_node_at(a, n->items) : n;
}

/* The key type of a map: a string, integer or enum node (SPEC §6.6). */
static inline const bzal_node *bzal_map_key(const bzon_almanac *a, const bzal_node *map) {
    return bzal_resolve(a, bzal_node_at(a, map->list));
}

static inline bool bzal_is_nullable(const bzal_node *n) {
    return (n->flags & BZAL_F_EFF_NULLABLE) != 0;
}

/* Fixed-size in the sense of SPEC §4.3: constant size and not nullable. */
static inline bool bzal_is_fixed(const bzal_node *n) {
    return (n->flags & (BZAL_F_INNER_FIXED | BZAL_F_EFF_NULLABLE)) == BZAL_F_INNER_FIXED;
}

/* Look up a property of an object (or a reference to one) by name.
 * Returns the property index, or -1 if there is no such property. */
long bzal_find_prop(const bzon_almanac *a, const bzal_node *obj, const char *name, size_t len);

/* Look up an enum value by name. Returns its index, or -1. */
long bzal_find_enum(const bzon_almanac *a, const bzal_node *en, const char *name, size_t len);

/* Look up a $defs entry by name. Returns its node, or NULL. */
const bzal_node *bzal_find_def(const bzon_almanac *a, const char *name, size_t len);

/* Rebuild a description from a block that may be untrusted: every read is
 * bounds-checked. Errors are BZON_E_FORMAT or BZON_E_NOMEM. Free with
 * bzon_almanac_desc_free. (almanac_desc.c) */
bzon_status bzal_block_to_desc(const uint8_t *block, size_t size, const bzon_allocator *al,
                               bzon_almanac_desc **out, bzon_error *err);

/* ---- Byte order (almanac_bin.c) ------------------------------------------------- */

/* Called once per field of a block: `len` bytes at `off`, which hold one integer of
 * `width` bytes (2, 4 or 8), or `len` bytes that never change with byte order
 * (width 1: u8 fields, reserved bytes, string contents with their NUL). */
typedef void (*bzal_field_fn)(void *ctx, uint32_t off, uint32_t len, unsigned width);

/* Report every field of a block in host byte order (a compiled or loaded almanac).
 * Bytes that are never reported are alignment padding, and are zero. */
void bzal_block_fields(const uint8_t *block, bzal_field_fn fn, void *ctx);

/* Write the .bzal file for `a` with its block in the given byte order (true = big
 * endian). Errors: BZON_E_ARG, BZON_E_NOMEM. */
bzon_status bzal_save(const bzon_almanac *a, bool big_endian, bzon_buffer *out);

#endif /* BZON_ALMANAC_INTERNAL_H */
