/* Internal: layout of the value tree (bzon_doc / bzon_value). */
#ifndef BZON_VALUE_INTERNAL_H
#define BZON_VALUE_INTERNAL_H

#include "json.h"
#include "util.h"

typedef struct bzv_member {
    const char *key;          /* NUL-terminated copy (may also contain NUL: use key_len) */
    size_t      key_len;
    uint32_t    hash;         /* FNV-1a of the key */
    bzon_value *val;
} bzv_member;

/* Objects with at least this many members get a hash index for lookups. */
#define BZV_INDEX_MIN 8u

struct bzon_value {
    bzon_doc *doc;
    bzon_kind kind;
    uint8_t   float_bits;   /* FLOAT: precision it was decoded from (16, 32), 0 = 64 */
    union {
        bool     b;
        int64_t  i;
        uint64_t u;
        double   f;
        struct { const char *p; size_t len; } str;   /* STRING (NUL-terminated) and BLOB */
        struct { bzon_value **items; size_t count, cap; } arr;
        struct {
            bzv_member *m;
            size_t      count, cap;
            uint32_t   *index;    /* (member index + 1) per slot, 0 = empty; NULL if small */
            uint32_t    index_mask;
        } obj;
    } u;
};

struct bzon_doc {
    bzon_allocator alloc;
    bzon_arena     arena;     /* every value, string and member table */
    bool           failed;    /* an allocation failed (bzon_encode then returns E_NOMEM) */
};

/* Set or replace `key[0..len)` in an object. */
bzon_status bzv_object_set(bzon_value *obj, const char *key, size_t len, bzon_value *v);
/* Member index of `key[0..len)`, or -1. */
long bzv_object_find(const bzon_value *obj, const char *key, size_t len);

/* A STRING or BLOB value of `len` bytes whose contents the caller fills in through
 * *buf (NUL-terminated after them). NULL on allocation failure (doc marked failed). */
bzon_value *bzv_new_bytes(bzon_doc *d, bzon_kind kind, size_t len, uint8_t **buf);

/* Build a value tree from a parsed JSON document. Integers that fit int64 become INT,
 * larger ones UINT, everything else FLOAT. Errors: BZON_E_NOMEM (doc marked failed) or
 * BZON_E_RANGE for a number beyond the range of double, with err->offset set. */
bzon_status bzv_from_json(bzon_doc *doc, const json_val *v, bzon_value **out, bzon_error *err);

#endif /* BZON_VALUE_INTERNAL_H */
