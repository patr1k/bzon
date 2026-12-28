/*
 * Value tree -> container (SPEC §5, §6).
 *
 * Two passes over the tree:
 *   1. The size pass checks every value against its schema and computes every length,
 *      count and offset field as a linear function a + b·W of the offset width W (each
 *      length includes b nested W-byte fields). Their maxima at W = 2..5 give the
 *      smallest W that fits, and the exact output size.
 *   2. The write pass writes into space reserved up front. It cannot fail: length
 *      fields are written as placeholders and patched once their payload is written,
 *      and offset tables are filled in as elements are written.
 *
 * Values of `compress` fields are deflated during the size pass (their compressed size
 * is needed to pick W) and kept, in visiting order, for the write pass. So is the key
 * order of every map, which the size pass works out by sorting member indices. With
 * BZON_ENC_COMPRESS the data section is written to a scratch buffer and deflated.
 */
#include "almanac.h"
#include "compress.h"
#include "json.h"
#include "reader.h"
#include "value.h"

#include <stdarg.h>
#include <stdio.h>

/* Size a + b·W. */
typedef struct lin {
    uint64_t a, b;
} lin;

/* Sizes are kept below this, so a + 5·b cannot overflow; anything this large could
 * not be written anyway (W = 5 fields reach 2^40 - 1). */
#define SIZE_CAP (UINT64_C(1) << 41)

typedef bzon_frame frame;

typedef struct enc {
    const bzon_almanac *a;
    uint32_t            flags;
    unsigned            max_depth;
    unsigned            id_width;   /* I */
    bzon_error         *err;
    bzon_status         status;
    uint64_t            max_field[4];   /* largest W-byte field for W = 2, 3, 4, 5 */

    /* Per-value compression. */
    uint64_t            max_usize;  /* max_uncompressed_size */
    uint64_t            inflated;   /* total uncompressed size of deflated values */
    bool                value_z;    /* deflate values of `compress` fields */
    int                 level;
    const bzon_allocator *al;
    bzon_buffer        *zv;         /* one per compressible value; size 0 = stored raw */
    size_t              zn, zcap, zi;

    /* Maps: member indices in key order, one run per map, in visiting order. */
    uint32_t           *ord;
    size_t              on, ocap, oi;

    /* Write pass. */
    uint8_t            *out;
    size_t              pos;
    unsigned            w;
} enc;

/* ------------------------------------------------------------------------ */
/* Errors                                                                    */
/* ------------------------------------------------------------------------ */

BZON_PRINTF(4, 5)
static bool fail(enc *c, const frame *f, bzon_status st, const char *fmt, ...) {
    if (c->status != BZON_OK) return false;
    c->status = st;
    if (c->err) {
        bzon_path p = { { 0 }, 0 };
        bzon_frame_path(f, &p);
        c->err->status = st;
        c->err->offset = 0;
        memcpy(c->err->path, p.s, sizeof c->err->path);
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(c->err->message, sizeof c->err->message, fmt, ap);
        va_end(ap);
    }
    return false;
}

static const char *kind_name(bzon_kind k) {
    static const char *const names[] = {
        "null", "boolean", "integer", "integer", "number", "string", "blob", "array", "object"
    };
    return (unsigned)k < sizeof names / sizeof *names ? names[k] : "?";
}

static const char *type_name(unsigned t) {
    static const char *const names[] = {
        "bool", "u8", "s8", "u16", "s16", "u32", "s32", "u64", "s64", "f16", "f32", "f64",
        "enum", "string", "blob", "array", "object", "$ref", "map"
    };
    return t < sizeof names / sizeof *names ? names[t] : "?";
}

static bool wrong_kind(enc *c, const frame *f, const bzal_node *t, const bzon_value *v) {
    return fail(c, f, BZON_E_TYPE, "expected %s, got %s", type_name(t->type), kind_name(v->kind));
}

/* ------------------------------------------------------------------------ */
/* Scalars                                                                   */
/* ------------------------------------------------------------------------ */

/* An integer from INT, UINT or an integral FLOAT: `neg` with magnitude-free storage. */
typedef struct intval {
    bool     neg;    /* value is i (< 0); otherwise u */
    int64_t  i;
    uint64_t u;
} intval;

static bool get_int(enc *c, const frame *f, const bzal_node *t, const bzon_value *v, intval *out) {
    out->neg = false;
    out->i = 0;
    out->u = 0;
    switch (v->kind) {
    case BZON_KIND_INT:
        if (v->u.i < 0) { out->neg = true; out->i = v->u.i; }
        else out->u = (uint64_t)v->u.i;
        return true;
    case BZON_KIND_UINT:
        out->u = v->u.u;
        return true;
    case BZON_KIND_FLOAT: {
        /* Accept floats with an integral value, such as 3.0 or 1e3. */
        double d = v->u.f;
        if (d >= 0 && d < 0x1p64) {
            out->u = (uint64_t)d;
            if ((double)out->u == d) return true;
        } else if (d < 0 && d >= -0x1p63) {
            out->neg = true;
            out->i = (int64_t)d;
            if ((double)out->i == d) return true;
        } else if (d == d && d - d == 0) {   /* finite but beyond 64 bits */
            return fail(c, f, BZON_E_RANGE, "%g does not fit in %s", d, type_name(t->type));
        }
        return fail(c, f, BZON_E_TYPE, "expected %s, got non-integral number %g",
                    type_name(t->type), d);
    }
    default:
        return wrong_kind(c, f, t, v);
    }
}

static bool check_int_range(enc *c, const frame *f, const bzal_node *t, const intval *x) {
    static const uint64_t umax[] = { 0xFF, 0xFFFF, 0, 0xFFFFFFFFu, 0, 0, 0, UINT64_MAX };
    bool is_signed = t->type == BZON_S8 || t->type == BZON_S16 || t->type == BZON_S32 ||
                     t->type == BZON_S64;
    unsigned bits = 8u * (unsigned)t->size;
    bool ok;
    if (is_signed) {
        int64_t lo = bits == 64 ? INT64_MIN : -(INT64_C(1) << (bits - 1));
        uint64_t hi = bits == 64 ? (uint64_t)INT64_MAX : (UINT64_C(1) << (bits - 1)) - 1;
        ok = x->neg ? x->i >= lo : x->u <= hi;
    } else {
        ok = !x->neg && x->u <= umax[t->size - 1];
    }
    if (ok) return true;
    if (x->neg)
        return fail(c, f, BZON_E_RANGE, "%lld does not fit in %s", (long long)x->i, type_name(t->type));
    return fail(c, f, BZON_E_RANGE, "%llu does not fit in %s", (unsigned long long)x->u,
                type_name(t->type));
}

static bool get_double(enc *c, const frame *f, const bzal_node *t, const bzon_value *v, double *out) {
    switch (v->kind) {
    case BZON_KIND_FLOAT: *out = v->u.f; return true;
    case BZON_KIND_INT:   *out = (double)v->u.i; return true;
    case BZON_KIND_UINT:  *out = (double)v->u.u; return true;
    default:              return wrong_kind(c, f, t, v);
    }
}

/* Encoded float bits, or false (with an error if c is non-NULL) if it overflows. */
static bool float_bits(enc *c, const frame *f, const bzal_node *t, double d, uint64_t *bits) {
    if (t->type == BZON_F64) {
        memcpy(bits, &d, sizeof d);
        return true;
    }
    if (t->type == BZON_F32) {
        float x;
        uint32_t b;
        if (!bzon_f64_to_f32(d, &x)) return fail(c, f, BZON_E_RANGE, "%g does not fit in f32", d);
        memcpy(&b, &x, sizeof b);
        *bits = b;
        return true;
    }
    uint16_t h;
    if (!bzon_f64_to_f16(d, &h)) return fail(c, f, BZON_E_RANGE, "%g does not fit in f16", d);
    *bits = h;
    return true;
}

/* Raw bytes of a string or blob value (for blobs given as base64 strings, the decoded
 * length). */
static bool get_bytes(enc *c, const frame *f, const bzal_node *t, const bzon_value *v,
                      uint64_t *len) {
    if (t->type == BZON_STRING) {
        if (v->kind != BZON_KIND_STRING) return wrong_kind(c, f, t, v);
        if (!bzon_utf8_valid(v->u.str.p, v->u.str.len))
            return fail(c, f, BZON_E_TYPE, "string is not valid UTF-8");
        *len = v->u.str.len;
    } else if (v->kind == BZON_KIND_BLOB) {
        *len = v->u.str.len;
    } else if (v->kind == BZON_KIND_STRING) {
        size_t n;
        if (!bzon_base64_decoded_len(v->u.str.p, v->u.str.len, &n))
            return fail(c, f, BZON_E_TYPE, "blob given as a string must be standard base64 with padding");
        *len = n;
    } else {
        return wrong_kind(c, f, t, v);
    }
    if ((t->flags & BZAL_F_HAS_LENGTH) && *len != t->length)
        return fail(c, f, BZON_E_TYPE, "%s has %llu bytes, but its length must be %llu",
                    type_name(t->type), (unsigned long long)*len, (unsigned long long)t->length);
    return true;
}

/* ------------------------------------------------------------------------ */
/* Pass 1: check and size                                                    */
/* ------------------------------------------------------------------------ */

static bool add(enc *c, const frame *f, lin *x, uint64_t a, uint64_t b) {
    x->a += a;   /* both terms are < SIZE_CAP, so this cannot wrap */
    x->b += b;
    if (x->a < SIZE_CAP && x->b < SIZE_CAP) return true;
    return fail(c, f, BZON_E_LIMIT, "container would exceed the format's 1 TiB size limit");
}

/* Record a W-byte field whose value is `x`. */
static void note_field(enc *c, lin x) {
    for (unsigned k = 0; k < 4; k++) {
        uint64_t v = x.a + x.b * (k + 2);
        if (v > c->max_field[k]) c->max_field[k] = v;
    }
}

static bool array_count(const bzal_node *t, uint64_t *n) {
    if (t->flags & BZAL_F_HAS_LENGTH) { *n = t->length; return true; }
    if (!t->items) { *n = t->count; return true; }
    return false;
}

static uint32_t element_node(const enc *c, const bzal_node *t, size_t i) {
    return i < t->count ? bzal_u32s(c->a, t->list)[i] : t->items;
}

static bool size_value(enc *c, const frame *f, const bzon_value *v, const bzal_node *n,
                       unsigned depth, bool framed, lin *out);

/* Values shorter than this are never worth deflating. */
#define VALUE_Z_MIN 16u

/* Deflate one string or blob value and queue the result for the write pass. The queued
 * buffer is empty when compression does not pay: the stream plus the uncompressed-size
 * field must be smaller than the raw bytes even at W = 5. */
static bool compress_value(enc *c, const frame *f, const bzal_node *t, const bzon_value *v,
                           size_t len, const bzon_buffer **out) {
    if (c->zn == c->zcap) {
        size_t ncap = c->zcap ? c->zcap * 2 : 16;
        bzon_buffer *nz = c->zv
            ? (bzon_buffer *)c->al->realloc(c->al->ctx, c->zv, c->zcap * sizeof *nz, ncap * sizeof *nz)
            : (bzon_buffer *)c->al->alloc(c->al->ctx, ncap * sizeof *nz);
        if (!nz) return fail(c, f, BZON_E_NOMEM, "out of memory");
        c->zv = nz;
        c->zcap = ncap;
    }
    bzon_buffer *z = &c->zv[c->zn++];
    memset(z, 0, sizeof *z);
    z->alloc = c->al;
    *out = z;
    if (len < VALUE_Z_MIN) return true;

    const void *src = v->u.str.p;
    uint8_t *tmp = NULL;
    if (t->type == BZON_BLOB && v->kind == BZON_KIND_STRING) {   /* base64: decode first */
        tmp = (uint8_t *)c->al->alloc(c->al->ctx, len);
        if (!tmp) return fail(c, f, BZON_E_NOMEM, "out of memory");
        bzon_base64_decode(v->u.str.p, v->u.str.len, tmp);
        src = tmp;
    }
    bzon_status st = bzz_deflate(src, len, c->level, len - 6, z);
    if (tmp) c->al->free(c->al->ctx, tmp, len);
    if (st == BZON_E_LIMIT) return true;   /* incompressible: store it */
    if (st != BZON_OK) return fail(c, f, st, st == BZON_E_NOMEM ? "out of memory" : "deflate failed");
    return true;
}

/* Order of two members of a map: by key bytes, or for typed keys (kn != NULL) by the
 * numbers their keys stand for, which were checked to parse. */
typedef struct key_order {
    const bzon_almanac *a;
    const bzal_node    *kn;
    const bzv_member   *m;
} key_order;

static int member_cmp(const key_order *k, uint32_t x, uint32_t y) {
    const bzv_member *m = k->m;
    if (!k->kn) return bzr_key_cmp(m[x].key, m[x].key_len, m[y].key, m[y].key_len);
    rd_key kx = { false, 0 }, ky = { false, 0 };
    (void)bzr_key_parse(k->a, k->kn, m[x].key, m[x].key_len, &kx);
    (void)bzr_key_parse(k->a, k->kn, m[y].key, m[y].key_len, &ky);
    return bzr_tkey_cmp(kx, ky);
}

/* Heap sort of member indices by key: in place, and O(n log n) whatever the input. */
static void sort_members(const key_order *m, uint32_t *o, size_t n) {
    for (size_t start = n / 2, end = n; end > 1;) {
        if (start > 0) {
            start--;
        } else {
            end--;
            uint32_t t = o[end];
            o[end] = o[0];
            o[0] = t;
        }
        for (size_t root = start, child; (child = 2 * root + 1) < end; root = child) {
            if (child + 1 < end && member_cmp(m, o[child], o[child + 1]) < 0) child++;
            if (member_cmp(m, o[root], o[child]) >= 0) break;
            uint32_t t = o[root];
            o[root] = o[child];
            o[child] = t;
        }
    }
}

/* Queue the member indices of map value `v` in key order (SPEC §6.6); *at is where the
 * run starts in c->ord. An object never holds the same key twice, and the text form of a
 * typed key is unique, so the order is strict. `kn` is the key type, NULL for strings. */
static bool map_order(enc *c, const frame *f, const bzon_value *v, const bzal_node *kn, size_t *at) {
    size_t n = v->u.obj.count;
    *at = c->on;
    if (n == 0) return true;
    if (n > c->ocap - c->on) {
        size_t ncap = c->ocap ? c->ocap : 64;
        while (ncap - c->on < n) {
            if (ncap > SIZE_MAX / (2 * sizeof *c->ord)) return fail(c, f, BZON_E_NOMEM, "out of memory");
            ncap *= 2;
        }
        uint32_t *no = c->ord
            ? (uint32_t *)c->al->realloc(c->al->ctx, c->ord, c->ocap * sizeof *no, ncap * sizeof *no)
            : (uint32_t *)c->al->alloc(c->al->ctx, ncap * sizeof *no);
        if (!no) return fail(c, f, BZON_E_NOMEM, "out of memory");
        c->ord = no;
        c->ocap = ncap;
    }
    uint32_t *o = c->ord + c->on;
    key_order ko = { c->a, kn, v->u.obj.m };
    bool sorted = true;
    for (size_t i = 0; i < n; i++) {
        o[i] = (uint32_t)i;   /* an object has fewer than 2^32 members */
        if (i && sorted && member_cmp(&ko, (uint32_t)(i - 1), (uint32_t)i) > 0) sorted = false;
    }
    if (!sorted) sort_members(&ko, o, n);
    *at = c->on;
    c->on += n;
    return true;
}

static bool size_payload(enc *c, const frame *f, const bzon_value *v, const bzal_node *t,
                         unsigned depth, lin *p) {
    p->a = p->b = 0;
    switch ((bzon_type)t->type) {
    case BZON_BOOL:
        if (v->kind != BZON_KIND_BOOL) return wrong_kind(c, f, t, v);
        p->a = 1;
        return true;
    case BZON_U8: case BZON_S8: case BZON_U16: case BZON_S16:
    case BZON_U32: case BZON_S32: case BZON_U64: case BZON_S64: {
        intval x;
        if (!get_int(c, f, t, v, &x) || !check_int_range(c, f, t, &x)) return false;
        p->a = t->size;
        return true;
    }
    case BZON_F16: case BZON_F32: case BZON_F64: {
        double d = 0;
        uint64_t bits;
        if (!get_double(c, f, t, v, &d) || !float_bits(c, f, t, d, &bits)) return false;
        p->a = t->size;
        return true;
    }
    case BZON_ENUM:
        if (v->kind != BZON_KIND_STRING) return wrong_kind(c, f, t, v);
        if (bzal_find_enum(c->a, t, v->u.str.p, v->u.str.len) < 0)
            return fail(c, f, BZON_E_TYPE, "\"%.*s\" is not one of the enum values",
                        (int)(v->u.str.len > 60 ? 60 : v->u.str.len), v->u.str.p);
        p->a = t->size;
        return true;
    case BZON_STRING:
    case BZON_BLOB: {
        uint64_t len = 0;
        if (!get_bytes(c, f, t, v, &len)) return false;
        if ((t->flags & BZAL_F_COMPRESS) && c->value_z) {
            const bzon_buffer *z = NULL;
            if (!compress_value(c, f, t, v, (size_t)len, &z)) return false;
            if (z->size) {   /* codec 0x01: uncompressed size (uW), then the stream */
                /* The decoder counts the same total (decode.c): never write a container
                 * that it would refuse. */
                if (len > c->max_usize - c->inflated)
                    return fail(c, f, BZON_E_LIMIT, "compressed values exceed max_uncompressed_size "
                                "(%llu bytes)", (unsigned long long)c->max_usize);
                c->inflated += len;
                note_field(c, (lin){ len, 0 });
                return add(c, f, p, 1 + (uint64_t)z->size, 1);
            }
        }
        /* With `compress`, codec tag 0x00 (stored) comes before the bytes. */
        return add(c, f, p, len, 0) && add(c, f, p, (t->flags & BZAL_F_COMPRESS) ? 1 : 0, 0);
    }
    case BZON_ARRAY: {
        if (v->kind != BZON_KIND_ARRAY) return wrong_kind(c, f, t, v);
        if (depth >= c->max_depth)
            return fail(c, f, BZON_E_LIMIT, "nesting is deeper than %u", c->max_depth);
        size_t n = v->u.arr.count;
        uint64_t fixed_n;
        bool count_fixed = array_count(t, &fixed_n);
        if (count_fixed && n != fixed_n)
            return fail(c, f, BZON_E_TYPE, "array has %zu elements, but must have %llu", n,
                        (unsigned long long)fixed_n);
        if (!t->items && n > t->count)   /* only reachable when count_fixed, kept for safety */
            return fail(c, f, BZON_E_TYPE, "array has %zu elements, but at most %u are allowed",
                        n, (unsigned)t->count);
        bool packed = (t->flags & BZAL_F_PACKED) != 0;
        lin elems = { 0, 0 };
        for (size_t i = 0; i < n; i++) {
            frame ef = { f, NULL, i, false };
            lin e;
            const bzal_node *en = bzal_node_at(c->a, element_node(c, t, i));
            if (!size_value(c, &ef, v->u.arr.items[i], en, depth + 1, packed, &e) ||
                !add(c, f, &elems, e.a, e.b))
                return false;
        }
        if (!count_fixed) {
            note_field(c, (lin){ n, 0 });
            if (!add(c, f, p, 0, 1)) return false;          /* N */
        }
        if (!packed) {
            note_field(c, elems);                           /* end[] entries, at most this */
            if (!add(c, f, p, 0, n)) return false;          /* end[0..N-1] */
        }
        return add(c, f, p, elems.a, elems.b);
    }
    case BZON_OBJECT: {
        if (v->kind != BZON_KIND_OBJECT) return wrong_kind(c, f, t, v);
        if (depth >= c->max_depth)
            return fail(c, f, BZON_E_LIMIT, "nesting is deeper than %u", c->max_depth);
        const bzal_prop *props = bzal_props(c->a, t);
        size_t matched = 0;
        for (uint32_t k = 0; k < t->count; k++) {
            const char *name = bzal_str(c->a, props[k].name);
            long at = bzv_object_find(v, name, bzal_str_len(c->a, props[k].name));
            if (at < 0) {
                if (props[k].required)
                    return fail(c, f, BZON_E_TYPE, "missing required property \"%s\"", name);
                continue;
            }
            matched++;
            frame pf = { f, name, 0, false };
            lin e;
            if (!size_value(c, &pf, v->u.obj.m[at].val, bzal_node_at(c->a, props[k].node),
                            depth + 1, true, &e) ||
                !add(c, f, p, e.a + c->id_width, e.b))
                return false;
        }
        if (matched < v->u.obj.count && !(c->flags & BZON_ENC_IGNORE_UNKNOWN)) {
            for (size_t i = 0; i < v->u.obj.count; i++) {
                const bzv_member *m = &v->u.obj.m[i];
                if (bzal_find_prop(c->a, t, m->key, m->key_len) < 0) {
                    frame mf = { f, m->key, 0, false };
                    return fail(c, &mf, BZON_E_TYPE, "unknown property \"%s\"", m->key);
                }
            }
        }
        return true;
    }
    case BZON_MAP: {
        if (v->kind != BZON_KIND_OBJECT) return wrong_kind(c, f, t, v);
        if (depth >= c->max_depth)
            return fail(c, f, BZON_E_LIMIT, "nesting is deeper than %u", c->max_depth);
        size_t n = v->u.obj.count, at;
        const bzal_node *vn = bzal_node_at(c->a, t->items);
        const bzal_node *kn = bzal_map_key(c->a, t);
        bool packed = (t->flags & BZAL_F_PACKED) != 0, typed = kn->type != BZON_STRING;
        /* Keys are checked before they are sorted: typed keys sort by what they parse to. */
        for (size_t i = 0; i < n; i++) {
            const bzv_member *m = &v->u.obj.m[i];
            frame ef = { f, m->key, m->key_len, true };
            rd_key k;
            int r = typed ? bzr_key_parse(c->a, kn, m->key, m->key_len, &k) : BZR_KEY_OK;
            if (r == BZR_KEY_RANGE)
                return fail(c, &ef, BZON_E_RANGE, "map key does not fit in %s", type_name(kn->type));
            if (r == BZR_KEY_BAD && kn->type == BZON_ENUM)
                return fail(c, &ef, BZON_E_TYPE, "map key is not one of the enum values");
            if (r == BZR_KEY_BAD)
                return fail(c, &ef, BZON_E_TYPE, "map key is not %s integer in plain decimal (like \"42\")",
                            type_name(kn->type)[0] == 'u' ? "an unsigned" : "an");
            if (!typed && !bzon_utf8_valid(m->key, m->key_len))
                return fail(c, &ef, BZON_E_TYPE, "map key is not valid UTF-8");
        }
        if (!map_order(c, f, v, typed ? kn : NULL, &at)) return false;
        lin keys = { 0, 0 }, vals = { 0, 0 };
        for (size_t i = 0; i < n; i++) {
            const bzv_member *m = &v->u.obj.m[c->ord[at + i]];   /* c->ord may move below */
            frame ef = { f, m->key, m->key_len, true };
            lin e;
            if (!add(c, f, &keys, typed ? kn->size : m->key_len, 0) ||
                !size_value(c, &ef, m->val, vn, depth + 1, false, &e) ||
                !add(c, f, &vals, e.a, e.b))
                return false;
        }
        note_field(c, (lin){ n, 0 });                       /* N */
        if (!typed) note_field(c, keys);                    /* kend[] entries, at most this */
        if (!packed) note_field(c, vals);                   /* vend[] entries */
        return add(c, f, p, keys.a, 1 + (uint64_t)n * ((typed ? 0u : 1u) + (packed ? 0u : 1u))) &&
               add(c, f, p, vals.a, vals.b);
    }
    case BZON_REF:
        break;
    }
    return fail(c, f, BZON_E_ALMANAC, "internal error: unexpected schema type %u", t->type);
}

/* Size of the value encoding E(v, n) (SPEC §6.2). `framed` is false for elements of an
 * unpacked array, which have no `len` field. */
static bool size_value(enc *c, const frame *f, const bzon_value *v, const bzal_node *n,
                       unsigned depth, bool framed, lin *out) {
    bool nullable = bzal_is_nullable(n);
    if (v->kind == BZON_KIND_NULL) {
        const bzal_node *t = bzal_resolve(c->a, n);
        if (!nullable) return fail(c, f, BZON_E_TYPE, "expected %s, got null", type_name(t->type));
        *out = (lin){ 1, 0 };
        return true;
    }
    lin p;
    if (!size_payload(c, f, v, bzal_resolve(c->a, n), depth, &p)) return false;
    if (bzal_is_fixed(n)) {
        *out = p;   /* == n->size */
        return true;
    }
    *out = p;
    if (framed) {
        note_field(c, p);
        if (!add(c, f, out, 0, 1)) return false;   /* len */
    }
    return add(c, f, out, nullable ? 1 : 0, 0);
}

/* ------------------------------------------------------------------------ */
/* Pass 2: write                                                             */
/* ------------------------------------------------------------------------ */

static void put(enc *c, uint64_t v, unsigned n) {
    bzon_put_le(c->out + c->pos, v, n);
    c->pos += n;
}

static void put_bytes(enc *c, const void *p, size_t n) {
    if (n) memcpy(c->out + c->pos, p, n);
    c->pos += n;
}

static void write_value(enc *c, const bzon_value *v, const bzal_node *n, bool framed);

static void write_payload(enc *c, const bzon_value *v, const bzal_node *t) {
    switch ((bzon_type)t->type) {
    case BZON_BOOL:
        put(c, v->u.b ? 1 : 0, 1);
        break;
    case BZON_U8: case BZON_S8: case BZON_U16: case BZON_S16:
    case BZON_U32: case BZON_S32: case BZON_U64: case BZON_S64: {
        intval x;
        get_int(c, NULL, t, v, &x);
        put(c, x.neg ? (uint64_t)x.i : x.u, (unsigned)t->size);
        break;
    }
    case BZON_F16: case BZON_F32: case BZON_F64: {
        double d = 0;
        uint64_t bits = 0;
        get_double(c, NULL, t, v, &d);
        float_bits(c, NULL, t, d, &bits);
        put(c, bits, (unsigned)t->size);
        break;
    }
    case BZON_ENUM:
        put(c, (uint64_t)bzal_find_enum(c->a, t, v->u.str.p, v->u.str.len), (unsigned)t->size);
        break;
    case BZON_STRING:
    case BZON_BLOB:
        if ((t->flags & BZAL_F_COMPRESS) && c->value_z) {
            const bzon_buffer *z = &c->zv[c->zi++];
            if (z->size) {
                size_t n = v->u.str.len;
                if (t->type == BZON_BLOB && v->kind == BZON_KIND_STRING)
                    bzon_base64_decoded_len(v->u.str.p, v->u.str.len, &n);
                put(c, 0x01, 1);                             /* codec: zlib */
                put(c, n, c->w);
                put_bytes(c, z->data, z->size);
                break;
            }
        }
        if (t->flags & BZAL_F_COMPRESS) put(c, 0x00, 1);   /* codec: stored */
        if (t->type == BZON_BLOB && v->kind == BZON_KIND_STRING) {
            size_t n;
            bzon_base64_decoded_len(v->u.str.p, v->u.str.len, &n);
            bzon_base64_decode(v->u.str.p, v->u.str.len, c->out + c->pos);
            c->pos += n;
        } else {
            put_bytes(c, v->u.str.p, v->u.str.len);
        }
        break;
    case BZON_ARRAY: {
        size_t n = v->u.arr.count;
        uint64_t fixed_n;
        if (!array_count(t, &fixed_n)) put(c, n, c->w);
        if (t->flags & BZAL_F_PACKED) {
            for (size_t i = 0; i < n; i++)
                write_value(c, v->u.arr.items[i], bzal_node_at(c->a, element_node(c, t, i)), true);
        } else {
            size_t table = c->pos;
            c->pos += n * c->w;
            size_t region = c->pos;
            for (size_t i = 0; i < n; i++) {
                write_value(c, v->u.arr.items[i], bzal_node_at(c->a, element_node(c, t, i)), false);
                bzon_put_le(c->out + table + i * c->w, c->pos - region, c->w);
            }
        }
        break;
    }
    case BZON_OBJECT: {
        const bzal_prop *props = bzal_props(c->a, t);
        for (uint32_t k = 0; k < t->count; k++) {
            long at = bzv_object_find(v, bzal_str(c->a, props[k].name),
                                      bzal_str_len(c->a, props[k].name));
            if (at < 0) continue;
            put(c, props[k].id, c->id_width);
            write_value(c, v->u.obj.m[at].val, bzal_node_at(c->a, props[k].node), true);
        }
        break;
    }
    case BZON_MAP: {
        size_t n = v->u.obj.count, w = c->w;
        const uint32_t *ord = n ? c->ord + c->oi : NULL;   /* nothing is queued in this pass */
        c->oi += n;
        const bzv_member *m = v->u.obj.m;
        const bzal_node *vn = bzal_node_at(c->a, t->items);
        const bzal_node *kn = bzal_map_key(c->a, t);
        bool packed = (t->flags & BZAL_F_PACKED) != 0, typed = kn->type != BZON_STRING;
        put(c, n, c->w);
        size_t ktable = c->pos, vtable = typed ? ktable : ktable + n * w;
        c->pos += n * w * ((typed ? 0u : 1u) + (packed ? 0u : 1u));
        size_t region = c->pos;
        for (size_t i = 0; i < n; i++) {
            if (typed) {   /* a packed column of numbers: no key table */
                rd_key k = { false, 0 };
                (void)bzr_key_parse(c->a, kn, m[ord[i]].key, m[ord[i]].key_len, &k);
                put(c, k.u, (unsigned)kn->size);
                continue;
            }
            put_bytes(c, m[ord[i]].key, m[ord[i]].key_len);
            bzon_put_le(c->out + ktable + i * w, c->pos - region, c->w);
        }
        region = c->pos;
        for (size_t i = 0; i < n; i++) {
            write_value(c, m[ord[i]].val, vn, false);
            if (!packed) bzon_put_le(c->out + vtable + i * w, c->pos - region, c->w);
        }
        break;
    }
    case BZON_REF:
        break;
    }
}

static void write_value(enc *c, const bzon_value *v, const bzal_node *n, bool framed) {
    if (bzal_is_nullable(n)) {
        put(c, v->kind == BZON_KIND_NULL ? 0x00 : 0x01, 1);
        if (v->kind == BZON_KIND_NULL) return;
    }
    const bzal_node *t = bzal_resolve(c->a, n);
    if (bzal_is_fixed(n) || !framed) {
        write_payload(c, v, t);
        return;
    }
    size_t len_at = c->pos;
    c->pos += c->w;
    write_payload(c, v, t);
    bzon_put_le(c->out + len_at, c->pos - len_at - c->w, c->w);
}

/* ------------------------------------------------------------------------ */
/* Entry points                                                              */
/* ------------------------------------------------------------------------ */

#define KNOWN_FLAGS (BZON_ENC_COMPRESS | BZON_ENC_IGNORE_UNKNOWN | BZON_ENC_NO_CHECKSUM | \
                     BZON_ENC_NO_VALUE_COMPRESSION)

static bzon_status limit_error(enc *c) {
    bzon_set_error(c->err, BZON_E_LIMIT, NULL, "container would exceed the format's 1 TiB size limit");
    return BZON_E_LIMIT;
}

static void put_header(enc *c, bool z, bool crc) {
    put(c, 0xB02C, 2);                              /* magic 2C B0 */
    put(c, BZON_FORMAT_VERSION, 1);
    put(c, bzon_almanac_id(c->a), 2);
    put(c, (crc ? 0x10u : 0u) | (c->id_width == 2 ? 0x08u : 0u) | ((c->w - 2) << 1) | (z ? 1u : 0u), 1);
    put(c, bzon_almanac_fingerprint(c->a), 4);
}

static bzon_status encode_all(enc *c, const bzon_value *root, bool z, bzon_buffer *out) {
    const bzal_node *root_node = bzal_node_at(c->a, bzal_header(c->a)->root);
    lin rs;
    if (!size_value(c, NULL, root, root_node, 0, true, &rs)) return c->status;

    /* Smallest W that holds every field, and with Z=1 the data section's size too. */
    unsigned w = 2;
    for (; w <= 5; w++) {
        uint64_t max = (UINT64_C(1) << (8 * w)) - 1;
        if (c->max_field[w - 2] <= max && (!z || c->id_width + rs.a + rs.b * w <= max)) break;
    }
    if (w > 5) return limit_error(c);
    c->w = w;
    uint64_t data = c->id_width + rs.a + rs.b * w;
    if (data > SIZE_MAX - BZON_HEADER_SIZE - 4) return limit_error(c);
    if (z && data > c->max_usize) {
        bzon_set_error(c->err, BZON_E_LIMIT, NULL, "uncompressed size exceeds max_uncompressed_size "
                       "(%llu bytes)", (unsigned long long)c->max_usize);
        return BZON_E_LIMIT;
    }
    bool crc = !z && !(c->flags & BZON_ENC_NO_CHECKSUM);
    size_t before = out->size;

    if (!z) {
        size_t total = BZON_HEADER_SIZE + (size_t)data + (crc ? 4 : 0);
        if (!bzon_buf_reserve(out, total)) {
            bzon_set_error(c->err, BZON_E_NOMEM, NULL, "out of memory");
            return BZON_E_NOMEM;
        }
        c->out = out->data + out->size;
        put_header(c, false, crc);
        put(c, 0, c->id_width);                      /* root identifier */
        write_value(c, root, root_node, true);
        if (crc) put(c, bzon_crc32(0, c->out + BZON_HEADER_SIZE, (size_t)data), 4);
        if (c->pos != total) goto internal;
        out->size += c->pos;
        return BZON_OK;
    }

    /* Z=1: header, uncompressed size (uW), zlib stream of the data section. */
    uint8_t *tmp = (uint8_t *)c->al->alloc(c->al->ctx, (size_t)data);
    if (!tmp || !bzon_buf_reserve(out, BZON_HEADER_SIZE + w)) {
        if (tmp) c->al->free(c->al->ctx, tmp, (size_t)data);
        bzon_set_error(c->err, BZON_E_NOMEM, NULL, "out of memory");
        return BZON_E_NOMEM;
    }
    c->out = tmp;
    put(c, 0, c->id_width);
    write_value(c, root, root_node, true);
    bool ok = c->pos == data;
    if (ok) {
        c->out = out->data + out->size;
        c->pos = 0;
        put_header(c, true, false);
        put(c, data, w);
        out->size += c->pos;
        bzon_status st = bzz_deflate(tmp, (size_t)data, c->level, 0, out);
        c->al->free(c->al->ctx, tmp, (size_t)data);
        if (st != BZON_OK) {
            out->size = before;
            bzon_set_error(c->err, st, NULL, st == BZON_E_NOMEM ? "out of memory" : "deflate failed");
        }
        return st;
    }
    c->al->free(c->al->ctx, tmp, (size_t)data);
internal:   /* the passes disagree: a bug, never valid output */
    bzon_set_error(c->err, BZON_E_FORMAT, NULL, "internal error: the size and write passes disagree");
    return BZON_E_FORMAT;
}

bzon_status bzon_encode(const bzon_almanac *a, const bzon_value *root,
                        const bzon_encode_opts *opts, bzon_buffer *out, bzon_error *err) {
    if (err) memset(err, 0, sizeof *err);
    if (!a || !root || !out) {
        bzon_set_error(err, BZON_E_ARG, NULL, "`a`, `root` or `out` is NULL");
        return BZON_E_ARG;
    }
    bzon_encode_opts o = { 0, -1, 0, 0 };
    if (opts) o = *opts;
    if ((o.flags & ~(uint32_t)KNOWN_FLAGS) || o.level < -1 || o.level > 9 ||
        o.max_depth > BZON_MAX_DEPTH_LIMIT) {
        bzon_set_error(err, BZON_E_ARG, NULL, "invalid encode options");
        return BZON_E_ARG;
    }
    bool z = (o.flags & BZON_ENC_COMPRESS) != 0;
    if (z && !bzz_have_zlib()) {
        bzon_set_error(err, BZON_E_UNSUPPORTED, NULL, "this build has no zlib: cannot compress");
        return BZON_E_UNSUPPORTED;
    }
    if (root->doc->failed) {
        bzon_set_error(err, BZON_E_NOMEM, NULL, "the document ran out of memory while it was built");
        return BZON_E_NOMEM;
    }
    const bzon_allocator *al = bzon_buf_allocator(out);
    if (!al) {
        bzon_set_error(err, BZON_E_ARG, NULL, "allocator must set alloc, realloc and free");
        return BZON_E_ARG;
    }

    enc c;
    memset(&c, 0, sizeof c);
    c.a = a;
    c.flags = o.flags;
    c.max_depth = o.max_depth ? o.max_depth : BZON_DEFAULT_MAX_DEPTH;
    c.max_usize = o.max_uncompressed_size ? o.max_uncompressed_size : BZON_DEFAULT_MAX_UNCOMPRESSED_SIZE;
    c.id_width = bzon_almanac_id_width(a);
    c.err = err;
    c.al = al;
    c.level = o.level;
    /* Compressing values inside a compressed container rarely helps (SPEC §6.3). */
    c.value_z = bzz_have_zlib() && !z && !(o.flags & BZON_ENC_NO_VALUE_COMPRESSION);
    bzon_status st = encode_all(&c, root, z, out);
    for (size_t i = 0; i < c.zn; i++) bzon_buffer_free(&c.zv[i]);
    if (c.zv) al->free(al->ctx, c.zv, c.zcap * sizeof *c.zv);
    if (c.ord) al->free(al->ctx, c.ord, c.ocap * sizeof *c.ord);
    return st;
}

bzon_status bzon_encode_json(const bzon_almanac *a, const char *json, size_t len,
                             const bzon_encode_opts *opts, bzon_buffer *out, bzon_error *err) {
    if (err) memset(err, 0, sizeof *err);
    if (!a || !out || (!json && len)) {
        bzon_set_error(err, BZON_E_ARG, NULL, "`a`, `json` or `out` is NULL");
        return BZON_E_ARG;
    }
    const bzon_allocator *al = bzon_buf_allocator(out);
    if (!al) {
        bzon_set_error(err, BZON_E_ARG, NULL, "allocator must set alloc, realloc and free");
        return BZON_E_ARG;
    }
    if (!json) json = "";

    json_doc jd;
    bzon_status st = bzj_parse(json, len, al, JSON_DEFAULT_MAX_DEPTH, &jd, err);
    if (st == BZON_OK) {
        bzon_doc *doc = bzon_doc_new(al);
        bzon_value *root = NULL;
        if (!doc) {
            bzon_set_error(err, BZON_E_NOMEM, NULL, "out of memory");
            st = BZON_E_NOMEM;
        } else {
            st = bzv_from_json(doc, jd.root, &root, err);
        }
        if (st == BZON_OK) {
            st = bzon_encode(a, root, opts, out, err);
            if ((st == BZON_E_TYPE || st == BZON_E_RANGE || st == BZON_E_LIMIT) && err) {
                /* Tree paths mirror the JSON document: find the offending value. */
                bool complete;
                const json_val *at = bzj_pointer(jd.root, err->path, &complete);
                err->offset = at ? at->offset : 0;
                bzj_error_position(err, json, len);
            }
        } else if (st != BZON_E_NOMEM) {
            bzj_error_position(err, json, len);
        }
        bzon_doc_free(doc);
    } else if (st != BZON_E_NOMEM) {
        bzj_error_position(err, json, len);
    }
    bzj_doc_free(&jd);
    return st;
}
