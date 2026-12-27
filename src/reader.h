/* Internal: the reader and the bounds-checked primitives cursors are built on. */
#ifndef BZON_READER_INTERNAL_H
#define BZON_READER_INTERNAL_H

#include "almanac.h"

struct bzon_reader {
    const bzon_almanac *a;
    bzon_allocator      alloc;
    const uint8_t      *base;        /* start of the container (for error offsets); for a
                                        compressed container, a copy of the header
                                        followed by the inflated data section */
    uint8_t            *owned;       /* that buffer, if compressed */
    size_t              owned_size;
    uint64_t            max_usize;   /* max_uncompressed_size */
    const uint8_t      *data;        /* data section */
    size_t              data_size;
    unsigned            w;           /* offset width W */
    unsigned            iw;          /* identifier width I */
    uint32_t            max_depth;
    bool                validate_utf8;
    bzon_cursor         root;
};

/* Cursor flags. */
enum { CUR_NULL = 1u << 0 };

static inline const bzal_node *cur_node(const bzon_cursor *c) {
    return (const bzal_node *)c->schema;
}

/* Every function below returns BZON_OK or an error status, and on BZON_E_FORMAT sets
 * *why to a short static description of what is malformed. */

/* Read the value encoding of a value of schema `n` (SPEC §6.2) that starts at p and
 * must end by `end`. `framed` is false for an element of an unpacked array, whose
 * extent is exactly [p, end) and which has no len field. Sets *next past the value. */
bzon_status bzr_value(const bzon_reader *r, const bzal_node *n, const uint8_t *p, const uint8_t *end,
                     bool framed, bzon_cursor *out, const uint8_t **next, const char **why);

/* Layout of an array value (SPEC §6.5). For unpacked arrays, end[N-1] has been checked
 * against the region size. */
typedef struct rd_array {
    uint64_t       n;
    bool           packed;
    const uint8_t *table;        /* unpacked: end[0..n-1] */
    const uint8_t *region;       /* first element */
    uint64_t       region_size;
} rd_array;

bzon_status bzr_array_info(const bzon_cursor *c, rd_array *ai, const char **why);
bzon_status bzr_array_elem(const bzon_cursor *c, const rd_array *ai, uint64_t i, bzon_cursor *out,
                          const char **why);

/* Layout of a map value (SPEC §6.6). The key table's last entry has been checked against
 * the map's size, and the value region against the count (packed) or the value table's
 * last entry. Other table entries are checked as they are read. */
typedef struct rd_map {
    uint64_t       n;
    bool           packed;       /* values are fixed-size: no value table */
    const uint8_t *ktable;       /* kend[0..n-1] */
    const uint8_t *vtable;       /* vend[0..n-1], NULL if packed */
    const uint8_t *keys;         /* key region */
    uint64_t       keys_size;
    const uint8_t *values;       /* value region */
    uint64_t       values_size;
} rd_map;

bzon_status bzr_map_info(const bzon_cursor *c, rd_map *mi, const char **why);
bzon_status bzr_map_key(const bzon_cursor *c, const rd_map *mi, uint64_t i, const uint8_t **key,
                       uint64_t *len, const char **why);
bzon_status bzr_map_value(const bzon_cursor *c, const rd_map *mi, uint64_t i, bzon_cursor *out,
                         const char **why);
/* Binary search. BZON_E_NOT_FOUND if the key is absent. */
bzon_status bzr_map_find(const bzon_cursor *c, const rd_map *mi, const void *key, size_t len,
                        uint64_t *index, const char **why);
/* Order of map keys: bytewise, and a key sorts before any longer key it is a prefix of. */
int bzr_key_cmp(const void *a, size_t alen, const void *b, size_t blen);

/* Next key block of an object, starting at payload offset *pos with the previous
 * identifier *prev (0 at the start). Sets *done at the end of the object. */
bzon_status bzr_obj_next(const bzon_cursor *c, uint64_t *pos, uint32_t *prev, const bzal_prop **prop,
                        bzon_cursor *val, bool *done, const char **why);

/* The bytes of a string or blob of type `type`. For a compressed value (codec 0x01),
 * *compressed is set and *data, *len are the zlib stream; *usize is the uncompressed size. */
bzon_status bzr_bytes(const bzon_cursor *c, bzon_type type, const uint8_t **data, uint64_t *len,
                     uint64_t *usize, bool *compressed, const char **why);

/* Inflate a compressed string or blob (from bzr_bytes) into dst[0..usize).
 * Errors: BZON_E_LIMIT (usize above max_uncompressed_size), BZON_E_ZLIB, BZON_E_FORMAT
 * (size mismatch), BZON_E_NOMEM, BZON_E_UNSUPPORTED (no zlib). */
bzon_status bzr_inflate(const bzon_reader *r, const uint8_t *src, uint64_t len, uint8_t *dst,
                       uint64_t usize, const char **why);

/* Check the whole subtree at c (SPEC §10), as bzon_decode does. (decode.c) */
bzon_status bzr_validate(bzon_cursor c, bzon_error *err);

/* Number of required properties of an object schema. */
uint32_t bzr_required_count(const bzon_almanac *a, const bzal_node *t);

#endif /* BZON_READER_INTERNAL_H */
