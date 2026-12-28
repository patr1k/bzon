/*
 * Reading containers (SPEC §5-§7): the header check at open, and lazy, zero-copy
 * cursors. A cursor checks only the bytes it reads, so navigating never costs more than
 * the lookup itself; full checking is the walker's job (decode.c).
 */
#include "reader.h"
#include "compress.h"

#include <stdio.h>

static bzon_status bad(const char **why, const char *what) {
    *why = what;
    return BZON_E_FORMAT;
}

/* ------------------------------------------------------------------------ */
/* Primitives                                                                */
/* ------------------------------------------------------------------------ */

bzon_status bzr_value(const bzon_reader *r, const bzal_node *n, const uint8_t *p, const uint8_t *end,
                     bool framed, bzon_cursor *out, const uint8_t **next, const char **why) {
    const bzal_node *t = bzal_resolve(r->a, n);
    out->reader = r;
    out->schema = t;
    out->flags = 0;
    if (bzal_is_nullable(n)) {
        if (p >= end) return bad(why, "value is truncated");
        uint8_t tag = *p++;
        if (tag == 0x00) {
            if (!framed && p != end) return bad(why, "null element has trailing bytes");
            out->payload = p;
            out->size = 0;
            out->flags = CUR_NULL;
            *next = p;
            return BZON_OK;
        }
        if (tag != 0x01) return bad(why, "invalid presence tag");
    }
    size_t avail = (size_t)(end - p);
    uint64_t size;
    if (bzal_is_fixed(n)) {
        size = n->size;
    } else if (framed) {
        if (avail < r->w) return bad(why, "value is truncated");
        size = bzon_get_le(p, r->w);
        p += r->w;
        avail -= r->w;
    } else {
        size = avail;
    }
    if (size > avail) return bad(why, "value extends past its container");
    if (!framed && size != avail) return bad(why, "element size does not match its schema");
    if ((t->flags & BZAL_F_INNER_FIXED) && size != t->size)
        return bad(why, "value size does not match its schema");
    out->payload = p;
    out->size = size;
    *next = p + size;
    return BZON_OK;
}

/* Offset of element i in a packed array: the sizes of the elements before it. */
static bool packed_offset(const bzon_almanac *a, const bzal_node *t, uint64_t i, uint64_t *out) {
    const uint32_t *list = bzal_u32s(a, t->list);
    uint64_t total = 0;
    for (uint64_t k = 0; k < i && k < t->count; k++) {
        uint64_t s = bzal_node_at(a, list[k])->size;
        if (total > UINT64_MAX - s) return false;
        total += s;
    }
    if (i > t->count) {
        if (!t->items) return false;
        uint64_t s = bzal_node_at(a, t->items)->size, extra = i - t->count;
        if (s && extra > (UINT64_MAX - total) / s) return false;
        total += s * extra;
    }
    *out = total;
    return true;
}

bzon_status bzr_array_info(const bzon_cursor *c, rd_array *ai, const char **why) {
    const bzal_node *t = cur_node(c);
    unsigned w = c->reader->w;
    const uint8_t *p = c->payload;
    uint64_t size = c->size;
    if (t->flags & BZAL_F_HAS_LENGTH) {
        ai->n = t->length;
    } else if (!t->items) {
        ai->n = t->count;
    } else {
        if (size < w) return bad(why, "array is truncated");
        ai->n = bzon_get_le(p, w);
        p += w;
        size -= w;
    }
    ai->packed = (t->flags & BZAL_F_PACKED) != 0;
    if (ai->packed) {
        uint64_t expect;
        if (!packed_offset(c->reader->a, t, ai->n, &expect) || expect != size)
            return bad(why, "array size does not match its element count");
        ai->table = NULL;
        ai->region = p;
        ai->region_size = size;
        return BZON_OK;
    }
    if (ai->n > size / w) return bad(why, "offset table extends past the array");
    ai->table = p;
    ai->region = p + ai->n * w;
    ai->region_size = size - ai->n * w;
    uint64_t last = ai->n ? bzon_get_le(ai->table + (ai->n - 1) * w, w) : 0;
    if (last != ai->region_size) return bad(why, "last offset-table entry does not match the elements");
    return BZON_OK;
}

bzon_status bzr_array_elem(const bzon_cursor *c, const rd_array *ai, uint64_t i, bzon_cursor *out,
                          const char **why) {
    if (i >= ai->n) return BZON_E_RANGE;
    const bzon_reader *r = c->reader;
    const bzal_node *t = cur_node(c);
    uint32_t node = i < t->count ? bzal_u32s(r->a, t->list)[i] : t->items;
    const bzal_node *n = bzal_node_at(r->a, node);
    if (ai->packed) {
        uint64_t off = 0;
        packed_offset(r->a, t, i, &off);   /* cannot fail: i < n, which was checked */
        out->reader = r;
        out->schema = bzal_resolve(r->a, n);
        out->payload = ai->region + off;
        out->size = n->size;
        out->flags = 0;
        return BZON_OK;
    }
    unsigned w = r->w;
    uint64_t start = i ? bzon_get_le(ai->table + (i - 1) * w, w) : 0;
    uint64_t stop = bzon_get_le(ai->table + i * w, w);
    if (start > stop || stop > ai->region_size) return bad(why, "offset table is not non-decreasing");
    const uint8_t *next;
    return bzr_value(r, n, ai->region + start, ai->region + stop, false, out, &next, why);
}

/* ---- Maps (SPEC §6.6) ------------------------------------------------------ */

int bzr_key_cmp(const void *a, size_t alen, const void *b, size_t blen) {
    size_t n = alen < blen ? alen : blen;
    int d = n ? memcmp(a, b, n) : 0;
    return d ? d : (alen > blen) - (alen < blen);
}

bzon_status bzr_map_info(const bzon_cursor *c, rd_map *mi, const char **why) {
    const bzon_reader *r = c->reader;
    const bzal_node *t = cur_node(c);
    unsigned w = r->w;
    if (c->size < w) return bad(why, "map is truncated");
    const uint8_t *p = c->payload + w;
    uint64_t rest = c->size - w;
    mi->n = bzon_get_le(c->payload, w);
    mi->packed = (t->flags & BZAL_F_PACKED) != 0;
    mi->knode = bzal_map_key(r->a, t);
    mi->ksize = mi->knode->type == BZON_STRING ? 0 : (unsigned)mi->knode->size;
    mi->ksigned = mi->knode->type == BZON_S8 || mi->knode->type == BZON_S16 || mi->knode->type == BZON_S32 ||
                  mi->knode->type == BZON_S64;
    if (mi->ksize) {
        /* Typed keys are a packed column, with no key table. */
        unsigned per = (mi->packed ? 0u : w) + mi->ksize;
        if (mi->n > rest / per) return bad(why, "keys extend past the map");
        mi->ktable = NULL;
        mi->vtable = mi->packed ? NULL : p;
        mi->keys = mi->packed ? p : p + mi->n * w;
        mi->keys_size = mi->n * mi->ksize;
        rest -= mi->n * (per - mi->ksize);   /* the keys are counted with the values below */
    } else {
        unsigned tables = mi->packed ? 1u : 2u;
        if (mi->n > rest / (tables * w)) return bad(why, "offset tables extend past the map");
        mi->ktable = p;
        mi->vtable = mi->packed ? NULL : p + mi->n * w;
        mi->keys = p + mi->n * w * tables;
        rest -= mi->n * w * tables;
        mi->keys_size = mi->n ? bzon_get_le(mi->ktable + (mi->n - 1) * w, w) : 0;
        if (mi->keys_size > rest) return bad(why, "keys extend past the map");
    }
    mi->values = mi->keys + mi->keys_size;
    mi->values_size = rest - mi->keys_size;
    if (mi->packed) {
        uint64_t s = bzal_node_at(r->a, t->items)->size;
        /* n * s == values_size, without overflow */
        if (s ? (mi->values_size % s != 0 || mi->values_size / s != mi->n) : mi->values_size != 0)
            return bad(why, "map size does not match its entry count");
    } else {
        uint64_t last = mi->n ? bzon_get_le(mi->vtable + (mi->n - 1) * w, w) : 0;
        if (last != mi->values_size) return bad(why, "last value-table entry does not match the values");
    }
    return BZON_OK;
}

bzon_status bzr_map_key(const bzon_cursor *c, const rd_map *mi, uint64_t i, const uint8_t **key,
                       uint64_t *len, const char **why) {
    if (i >= mi->n) return BZON_E_RANGE;
    if (mi->ksize) {
        *key = mi->keys + i * mi->ksize;
        *len = mi->ksize;
        return BZON_OK;
    }
    unsigned w = c->reader->w;
    uint64_t start = i ? bzon_get_le(mi->ktable + (i - 1) * w, w) : 0;
    uint64_t stop = bzon_get_le(mi->ktable + i * w, w);
    if (start > stop || stop > mi->keys_size) return bad(why, "key table is not non-decreasing");
    *key = mi->keys + start;
    *len = stop - start;
    return BZON_OK;
}

bzon_status bzr_map_value(const bzon_cursor *c, const rd_map *mi, uint64_t i, bzon_cursor *out,
                         const char **why) {
    if (i >= mi->n) return BZON_E_RANGE;
    const bzon_reader *r = c->reader;
    const bzal_node *n = bzal_node_at(r->a, cur_node(c)->items);
    if (mi->packed) {
        out->reader = r;
        out->schema = bzal_resolve(r->a, n);
        out->payload = mi->values + i * n->size;
        out->size = n->size;
        out->flags = 0;
        return BZON_OK;
    }
    unsigned w = r->w;
    uint64_t start = i ? bzon_get_le(mi->vtable + (i - 1) * w, w) : 0;
    uint64_t stop = bzon_get_le(mi->vtable + i * w, w);
    if (start > stop || stop > mi->values_size) return bad(why, "value table is not non-decreasing");
    const uint8_t *next;
    return bzr_value(r, n, mi->values + start, mi->values + stop, false, out, &next, why);
}

bzon_status bzr_map_find(const bzon_cursor *c, const rd_map *mi, const void *key, size_t len,
                        uint64_t *index, const char **why) {
    uint64_t lo = 0, hi = mi->n;
    while (lo < hi) {
        uint64_t mid = lo + (hi - lo) / 2, klen;
        const uint8_t *k;
        bzon_status st = bzr_map_key(c, mi, mid, &k, &klen, why);
        if (st != BZON_OK) return st;
        int d = bzr_key_cmp(k, (size_t)klen, key, len);
        if (d == 0) {
            *index = mid;
            return BZON_OK;
        }
        if (d < 0) lo = mid + 1;
        else hi = mid;
    }
    return BZON_E_NOT_FOUND;
}

rd_key bzr_map_tkey(const rd_map *mi, uint64_t i) {
    rd_key k = { false, bzon_get_le(mi->keys + i * mi->ksize, mi->ksize) };
    if (mi->ksigned && (k.u >> (8 * mi->ksize - 1)) & 1) {
        k.neg = true;
        if (mi->ksize < 8) k.u |= ~UINT64_C(0) << (8 * mi->ksize);   /* sign-extend */
    }
    return k;
}

bzon_status bzr_map_find_tkey(const rd_map *mi, rd_key key, uint64_t *index) {
    uint64_t lo = 0, hi = mi->n;
    while (lo < hi) {
        uint64_t mid = lo + (hi - lo) / 2;
        int d = bzr_tkey_cmp(bzr_map_tkey(mi, mid), key);
        if (d == 0) {
            *index = mid;
            return BZON_OK;
        }
        if (d < 0) lo = mid + 1;
        else hi = mid;
    }
    return BZON_E_NOT_FOUND;
}

bool bzr_key_fits(const bzal_node *knode, rd_key k) {
    if (knode->type == BZON_ENUM) return !k.neg && k.u < knode->count;
    unsigned bits = 8 * (unsigned)knode->size;
    bool is_signed = knode->type == BZON_S8 || knode->type == BZON_S16 || knode->type == BZON_S32 ||
                     knode->type == BZON_S64;
    if (!is_signed) return !k.neg && (bits == 64 || k.u >> bits == 0);
    if (k.neg) return bits == 64 || k.u >= ~UINT64_C(0) << (bits - 1);
    return k.u >> (bits - 1) == 0;
}

int bzr_key_parse(const bzon_almanac *a, const bzal_node *knode, const char *s, size_t len, rd_key *out) {
    if (knode->type == BZON_ENUM) {
        long i = bzal_find_enum(a, knode, s, len);
        if (i < 0) return BZR_KEY_BAD;
        out->neg = false;
        out->u = (uint64_t)i;
        return BZR_KEY_OK;
    }
    /* Canonical decimal only, so that no two texts name the same key: "0", or an
     * optional '-' and digits that do not start with '0'. */
    bool neg = len && s[0] == '-';
    size_t i = neg ? 1 : 0;
    if (i == len || (s[i] == '0' && (neg || len - i > 1))) return BZR_KEY_BAD;
    uint64_t u = 0;
    bool over = false;
    for (; i < len; i++) {
        unsigned d = (unsigned)(s[i] - '0');
        if (d > 9) return BZR_KEY_BAD;
        if (u > (UINT64_MAX - d) / 10) over = true;
        else u = u * 10 + d;
    }
    if (over || (neg && u > (uint64_t)INT64_MAX + 1)) return BZR_KEY_RANGE;
    out->neg = neg;
    out->u = neg ? (uint64_t)0 - u : u;
    return bzr_key_fits(knode, *out) ? BZR_KEY_OK : BZR_KEY_RANGE;
}

bzon_status bzr_obj_next(const bzon_cursor *c, uint64_t *pos, uint32_t *prev, const bzal_prop **prop,
                        bzon_cursor *val, bool *done, const char **why) {
    const bzon_reader *r = c->reader;
    const bzal_node *t = cur_node(c);
    *done = *pos >= c->size;
    if (*done) return BZON_OK;
    if (c->size - *pos < r->iw) return bad(why, "key block is truncated");
    uint64_t id = bzon_get_le(c->payload + *pos, r->iw);
    if (id == 0 || id > bzal_header(r->a)->key_count) return bad(why, "unknown key identifier");
    const bzal_key *k = &bzal_keys(r->a)[id];
    if (k->object != (uint32_t)((const uint8_t *)t - r->a->block))
        return bad(why, "key identifier belongs to another object");
    if (id <= *prev) return bad(why, "key blocks are out of order or repeated");
    const bzal_prop *pr = (const bzal_prop *)(const void *)(r->a->block + k->prop);
    const uint8_t *next;
    bzon_status st = bzr_value(r, bzal_node_at(r->a, pr->node), c->payload + *pos + r->iw,
                              c->payload + c->size, true, val, &next, why);
    if (st != BZON_OK) return st;
    *pos = (uint64_t)(next - c->payload);
    *prev = (uint32_t)id;
    *prop = pr;
    return BZON_OK;
}

bzon_status bzr_bytes(const bzon_cursor *c, bzon_type type, const uint8_t **data, uint64_t *len,
                     uint64_t *usize, bool *compressed, const char **why) {
    const bzal_node *t = cur_node(c);
    if ((c->flags & CUR_NULL) || t->type != type) return BZON_E_TYPE;
    *compressed = false;
    if (!(t->flags & BZAL_F_COMPRESS)) {
        *data = c->payload;
        *len = *usize = c->size;
        return BZON_OK;
    }
    if (c->size < 1) return bad(why, "missing codec tag");
    uint8_t tag = c->payload[0];
    if (tag == 0x00) {
        *data = c->payload + 1;
        *len = *usize = c->size - 1;
    } else if (tag == 0x01) {
        unsigned w = c->reader->w;
        if (c->size < 1 + (uint64_t)w) return bad(why, "compressed value is truncated");
        *usize = bzon_get_le(c->payload + 1, w);
        *data = c->payload + 1 + w;
        *len = c->size - 1 - w;
        *compressed = true;
    } else {
        return bad(why, "reserved codec tag");
    }
    if ((t->flags & BZAL_F_HAS_LENGTH) && *usize != t->length)
        return bad(why, "value size does not match its schema");
    return BZON_OK;
}

bzon_status bzr_inflate(const bzon_reader *r, const uint8_t *src, uint64_t len, uint8_t *dst,
                       uint64_t usize, const char **why) {
    if (usize > r->max_usize) return BZON_E_LIMIT;
    return bzz_inflate(src, (size_t)len, dst, (size_t)usize, &r->alloc, why);
}

uint32_t bzr_required_count(const bzon_almanac *a, const bzal_node *t) {
    const bzal_prop *p = bzal_props(a, t);
    uint32_t n = 0;
    for (uint32_t k = 0; k < t->count; k++) n += p[k].required ? 1u : 0u;
    return n;
}

/* ------------------------------------------------------------------------ */
/* Opening                                                                   */
/* ------------------------------------------------------------------------ */

static bzon_status open_fail(bzon_error *err, bzon_status st, uint64_t offset, const char *msg) {
    bzon_set_error(err, st, NULL, "%s", msg);
    if (err) err->offset = offset;
    return st;
}

static bzon_status open_fail2(uint8_t *owned, size_t owned_size, const bzon_allocator *al,
                              bzon_error *err, bzon_status st, uint64_t offset, const char *msg) {
    if (owned) al->free(al->ctx, owned, owned_size);
    return open_fail(err, st, offset, msg);
}

bzon_status bzon_reader_open(const bzon_almanac *a, const void *data, size_t size,
                             const bzon_decode_opts *opts, const bzon_allocator *alloc,
                             bzon_reader **out, bzon_error *err) {
    if (err) memset(err, 0, sizeof *err);
    if (!out) return open_fail(err, BZON_E_ARG, 0, "`out` is NULL");
    *out = NULL;
    const bzon_allocator *al = bzon_allocator_or_default(alloc);
    if (!a || (!data && size) || !al) return open_fail(err, BZON_E_ARG, 0, "invalid argument");
    bzon_decode_opts o;
    memset(&o, 0, sizeof o);
    if (opts) o = *opts;
    if (o.max_depth > BZON_MAX_DEPTH_LIMIT) return open_fail(err, BZON_E_ARG, 0, "max_depth is too large");
    if (!o.max_depth) o.max_depth = BZON_DEFAULT_MAX_DEPTH;
    if (o.validate_utf8) o.validate = true;
    if (o.validate) o.verify_checksum = true;
    if (!o.max_uncompressed_size) o.max_uncompressed_size = BZON_DEFAULT_MAX_UNCOMPRESSED_SIZE;

    const uint8_t *b = (const uint8_t *)data;
    if (size < BZON_HEADER_SIZE) return open_fail(err, BZON_E_FORMAT, 0, "container is shorter than its header");
    if (b[0] != 0x2C || b[1] != 0xB0) return open_fail(err, BZON_E_FORMAT, 0, "not a BZON container (bad magic)");
    if (b[2] != BZON_FORMAT_VERSION) {
        bzon_set_error(err, BZON_E_VERSION, NULL, "unknown format version %u", b[2]);
        if (err) err->offset = 2;
        return BZON_E_VERSION;
    }
    uint8_t flags = b[5];
    if (flags & 0xE0) return open_fail(err, BZON_E_VERSION, 5, "reserved flag bits are set");
    bool z = flags & 0x01, crc = (flags & 0x10) != 0;
    unsigned w = 2u + ((flags >> 1) & 3u), iw = (flags & 0x08) ? 2u : 1u;
    if (z && crc) return open_fail(err, BZON_E_FORMAT, 5, "checksum flag set on a compressed container");
    uint16_t id = (uint16_t)bzon_get_le(b + 3, 2);
    if (id != bzon_almanac_id(a)) {
        bzon_set_error(err, BZON_E_ALMANAC_MISMATCH, NULL,
                       "container is for almanac ID 0x%04x, not 0x%04x", id, bzon_almanac_id(a));
        if (err) err->offset = 3;
        return BZON_E_ALMANAC_MISMATCH;
    }
    uint32_t fp = (uint32_t)bzon_get_le(b + BZON_HEADER_FINGERPRINT, 4);
    if (fp != bzon_almanac_fingerprint(a)) {
        bzon_set_error(err, BZON_E_ALMANAC_MISMATCH, NULL,
                       "almanac 0x%04x has changed since the container was written "
                       "(fingerprint 0x%08x, not 0x%08x)", id, fp, bzon_almanac_fingerprint(a));
        if (err) err->offset = BZON_HEADER_FINGERPRINT;
        return BZON_E_ALMANAC_MISMATCH;
    }
    if (iw != bzon_almanac_id_width(a))
        return open_fail(err, BZON_E_ALMANAC_MISMATCH, 5, "identifier width does not match the almanac");
    if (z && !bzz_have_zlib())
        return open_fail(err, BZON_E_UNSUPPORTED, 5, "compressed container, but this build has no zlib");

    size_t dsize = size - BZON_HEADER_SIZE;
    uint8_t *owned = NULL;
    size_t owned_size = 0;
    if (z) {
        /* Inflate the data section behind a copy of the header, so that offsets in
         * error messages read as if the container had been stored. */
        if (dsize < w) return open_fail(err, BZON_E_FORMAT, BZON_HEADER_SIZE, "uncompressed size is truncated");
        uint64_t usize = bzon_get_le(b + BZON_HEADER_SIZE, w);
        if (usize > o.max_uncompressed_size || usize > SIZE_MAX - BZON_HEADER_SIZE)
            return open_fail(err, BZON_E_LIMIT, BZON_HEADER_SIZE, "uncompressed size exceeds max_uncompressed_size");
        owned_size = BZON_HEADER_SIZE + (size_t)usize;
        owned = (uint8_t *)al->alloc(al->ctx, owned_size);
        if (!owned) return open_fail(err, BZON_E_NOMEM, 0, "out of memory");
        memcpy(owned, b, BZON_HEADER_SIZE);
        const char *zwhy = "";
        bzon_status zs = bzz_inflate(b + BZON_HEADER_SIZE + w, dsize - w, owned + BZON_HEADER_SIZE, (size_t)usize,
                                    al, &zwhy);
        if (zs != BZON_OK) {
            al->free(al->ctx, owned, owned_size);
            return open_fail(err, zs, BZON_HEADER_SIZE + w,
                             zs == BZON_E_ZLIB ? "zlib stream is corrupt" :
                             zs == BZON_E_FORMAT ? zwhy : "out of memory");
        }
        b = owned;
        dsize = (size_t)usize;
    }
    if (crc) {
        if (dsize < 4) return open_fail(err, BZON_E_FORMAT, BZON_HEADER_SIZE, "checksum trailer is missing");
        dsize -= 4;
        if (o.verify_checksum &&
            bzon_crc32(0, b + BZON_HEADER_SIZE, dsize) != (uint32_t)bzon_get_le(b + BZON_HEADER_SIZE + dsize, 4))
            return open_fail(err, BZON_E_CHECKSUM, BZON_HEADER_SIZE + dsize, "CRC-32 does not match");
    }

    bzon_reader tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.a = a;
    tmp.alloc = *al;
    tmp.base = b;
    tmp.data = b + BZON_HEADER_SIZE;
    tmp.data_size = dsize;
    tmp.w = w;
    tmp.iw = iw;
    tmp.max_depth = o.max_depth;
    tmp.owned = owned;
    tmp.owned_size = owned_size;
    tmp.max_usize = o.max_uncompressed_size;
    tmp.validate_utf8 = o.validate_utf8;

    if (dsize < iw) return open_fail2(owned, owned_size, al, err, BZON_E_FORMAT, BZON_HEADER_SIZE, "data section is truncated");
    if (bzon_get_le(tmp.data, iw) != 0)
        return open_fail2(owned, owned_size, al, err, BZON_E_FORMAT, BZON_HEADER_SIZE, "root identifier is not 0");
    const char *why = "malformed root value";
    const uint8_t *next;
    bzon_status st = bzr_value(&tmp, bzal_node_at(a, bzal_header(a)->root), tmp.data + iw,
                              tmp.data + dsize, true, &tmp.root, &next, &why);
    if (st != BZON_OK) return open_fail2(owned, owned_size, al, err, st, BZON_HEADER_SIZE + iw, why);
    if (next != tmp.data + dsize)
        return open_fail2(owned, owned_size, al, err, BZON_E_FORMAT, (uint64_t)(next - b), "trailing bytes after the root value");

    bzon_reader *r = (bzon_reader *)al->alloc(al->ctx, sizeof *r);
    if (!r) return open_fail2(owned, owned_size, al, err, BZON_E_NOMEM, 0, "out of memory");
    *r = tmp;
    r->root.reader = r;
    if (o.validate) {
        st = bzr_validate(r->root, err);
        if (st != BZON_OK) {
            bzon_reader_close(r);
            return st;
        }
    }
    *out = r;
    return BZON_OK;
}

void bzon_reader_close(bzon_reader *r) {
    if (!r) return;
    if (r->owned) r->alloc.free(r->alloc.ctx, r->owned, r->owned_size);
    r->alloc.free(r->alloc.ctx, r, sizeof *r);
}

/* ------------------------------------------------------------------------ */
/* Cursors                                                                   */
/* ------------------------------------------------------------------------ */

static bool valid(const bzon_cursor *c) { return c->reader && c->schema; }

/* Common checks: a valid, non-null cursor of the given type. */
static bzon_status want(const bzon_cursor *c, bzon_type type) {
    if (!valid(c)) return BZON_E_ARG;
    if ((c->flags & CUR_NULL) || cur_node(c)->type != type) return BZON_E_TYPE;
    return BZON_OK;
}

bzon_cursor bzon_root(const bzon_reader *r) {
    if (r) return r->root;
    bzon_cursor none;
    memset(&none, 0, sizeof none);
    return none;
}

bzon_type bzon_cursor_type(bzon_cursor c) {
    return valid(&c) ? (bzon_type)cur_node(&c)->type : BZON_BOOL;
}

bool bzon_cursor_is_null(bzon_cursor c) { return valid(&c) && (c.flags & CUR_NULL); }

static bzon_status key_by_id(const bzon_cursor *obj, uint32_t id, bzon_cursor *out) {
    const bzon_reader *r = obj->reader;
    const bzal_node *t = cur_node(obj);
    if (id == 0 || id > bzal_header(r->a)->key_count ||
        bzal_keys(r->a)[id].object != (uint32_t)((const uint8_t *)t - r->a->block))
        return BZON_E_NOT_FOUND;
    uint64_t pos = 0;
    uint32_t prev = 0;
    for (;;) {
        const bzal_prop *prop;
        bzon_cursor v;
        bool done;
        const char *why;
        bzon_status st = bzr_obj_next(obj, &pos, &prev, &prop, &v, &done, &why);
        if (st != BZON_OK) return st;
        if (done || prev > id) return BZON_E_NOT_FOUND;
        if (prev == id) {
            *out = v;
            return BZON_OK;
        }
    }
}

static bzon_status key_by_name(const bzon_cursor *obj, const char *key, size_t len, bzon_cursor *out) {
    const bzon_almanac *a = obj->reader->a;
    long i = bzal_find_prop(a, cur_node(obj), key, len);
    if (i < 0) return BZON_E_NOT_FOUND;
    return key_by_id(obj, bzal_props(a, cur_node(obj))[i].id, out);
}

/* Look up a key given as text: the key itself for string keys, else the text form of a
 * typed key. Text that is no key of the map's type is simply not found. */
static bzon_status map_get(const bzon_cursor *map, const char *key, size_t len, bzon_cursor *out) {
    rd_map mi;
    uint64_t i = 0;
    const char *why;
    bzon_status st = bzr_map_info(map, &mi, &why);
    if (st == BZON_OK && mi.ksize) {
        rd_key k;
        st = bzr_key_parse(map->reader->a, mi.knode, key, len, &k) == BZR_KEY_OK ? bzr_map_find_tkey(&mi, k, &i)
                                                                               : BZON_E_NOT_FOUND;
    } else if (st == BZON_OK) {
        st = bzr_map_find(map, &mi, key, len, &i, &why);
    }
    bzon_cursor v;   /* `out` may be `map` itself */
    if (st == BZON_OK) st = bzr_map_value(map, &mi, i, &v, &why);
    if (st == BZON_OK) *out = v;
    return st;
}

static bzon_status map_get_tkey(const bzon_cursor *map, rd_key k, bzon_cursor *out) {
    bzon_status st = want(map, BZON_MAP);
    if (st == BZON_OK && !out) st = BZON_E_ARG;
    if (st != BZON_OK) return st;
    rd_map mi;
    uint64_t i = 0;
    const char *why;
    st = bzr_map_info(map, &mi, &why);
    if (st == BZON_OK && !mi.ksize) st = BZON_E_TYPE;
    if (st == BZON_OK) st = bzr_map_find_tkey(&mi, k, &i);
    bzon_cursor v;
    if (st == BZON_OK) st = bzr_map_value(map, &mi, i, &v, &why);
    if (st == BZON_OK) *out = v;
    return st;
}

bzon_status bzon_cursor_map_get_int(bzon_cursor map, int64_t key, bzon_cursor *out) {
    rd_key k = { key < 0, (uint64_t)key };
    return map_get_tkey(&map, k, out);
}

bzon_status bzon_cursor_map_get_uint(bzon_cursor map, uint64_t key, bzon_cursor *out) {
    rd_key k = { false, key };
    return map_get_tkey(&map, k, out);
}

bzon_status bzon_cursor_map_entry_at(bzon_cursor map, uint64_t index, bzon_cursor *key, bzon_cursor *value) {
    bzon_status st = want(&map, BZON_MAP);
    if (st != BZON_OK) return st;
    rd_map mi;
    const char *why;
    const uint8_t *k;
    uint64_t klen;
    bzon_cursor v;
    st = bzr_map_info(&map, &mi, &why);
    if (st == BZON_OK) st = bzr_map_key(&map, &mi, index, &k, &klen, &why);
    if (st == BZON_OK && value) st = bzr_map_value(&map, &mi, index, &v, &why);
    if (st != BZON_OK) return st;
    if (key) {
        key->reader = map.reader;
        key->schema = mi.knode;
        key->payload = k;
        key->size = klen;
        key->flags = 0;
    }
    if (value) *value = v;
    return BZON_OK;
}

bzon_status bzon_cursor_key(bzon_cursor obj, const char *key, bzon_cursor *out) {
    bool map = valid(&obj) && cur_node(&obj)->type == BZON_MAP;
    bzon_status st = want(&obj, map ? BZON_MAP : BZON_OBJECT);
    if (st == BZON_OK && (!key || !out)) st = BZON_E_ARG;
    if (st != BZON_OK) return st;
    return map ? map_get(&obj, key, strlen(key), out) : key_by_name(&obj, key, strlen(key), out);
}

bzon_status bzon_cursor_map_get(bzon_cursor map, const char *key, size_t key_len, bzon_cursor *out) {
    bzon_status st = want(&map, BZON_MAP);
    if (st == BZON_OK && ((!key && key_len) || !out)) st = BZON_E_ARG;
    return st == BZON_OK ? map_get(&map, key, key_len, out) : st;
}

bzon_status bzon_cursor_map_entry(bzon_cursor map, uint64_t index, const char **key, size_t *key_len,
                                  bzon_cursor *value) {
    bzon_status st = want(&map, BZON_MAP);
    if (st != BZON_OK) return st;
    rd_map mi;
    const char *why;
    const uint8_t *k;
    uint64_t klen;
    bzon_cursor v;
    st = bzr_map_info(&map, &mi, &why);
    if (st == BZON_OK && mi.ksize) st = BZON_E_TYPE;   /* typed keys: bzon_cursor_map_entry_at */
    if (st == BZON_OK) st = bzr_map_key(&map, &mi, index, &k, &klen, &why);
    if (st == BZON_OK && value) st = bzr_map_value(&map, &mi, index, &v, &why);
    if (st != BZON_OK) return st;
    if (key) *key = (const char *)k;
    if (key_len) *key_len = (size_t)klen;   /* within the buffer, so it fits */
    if (value) *value = v;
    return BZON_OK;
}

bzon_status bzon_cursor_key_id(bzon_cursor obj, uint16_t key_id, bzon_cursor *out) {
    bzon_status st = want(&obj, BZON_OBJECT);
    if (st == BZON_OK && !out) st = BZON_E_ARG;
    return st == BZON_OK ? key_by_id(&obj, key_id, out) : st;
}

bzon_status bzon_cursor_index(bzon_cursor arr, uint64_t index, bzon_cursor *out) {
    bzon_status st = want(&arr, BZON_ARRAY);
    if (st == BZON_OK && !out) st = BZON_E_ARG;
    if (st != BZON_OK) return st;
    rd_array ai;
    const char *why;
    st = bzr_array_info(&arr, &ai, &why);
    return st == BZON_OK ? bzr_array_elem(&arr, &ai, index, out, &why) : st;
}

uint64_t bzon_cursor_count(bzon_cursor arr) {
    rd_array ai;
    const char *why;
    if (want(&arr, BZON_MAP) == BZON_OK) {
        rd_map mi;
        return bzr_map_info(&arr, &mi, &why) == BZON_OK ? mi.n : 0;
    }
    if (want(&arr, BZON_ARRAY) != BZON_OK || bzr_array_info(&arr, &ai, &why) != BZON_OK) return 0;
    return ai.n;
}

bzon_status bzon_cursor_path(bzon_cursor c, const char *pointer, bzon_cursor *out) {
    if (!valid(&c) || !pointer || !out) return BZON_E_ARG;
    if (*pointer && *pointer != '/') return BZON_E_ARG;
    char stack[256];
    while (*pointer) {
        const char *seg = pointer + 1, *stop = seg;
        bool escaped = false;
        while (*stop && *stop != '/') escaped |= *stop++ == '~';
        size_t len = (size_t)(stop - seg);
        pointer = stop;
        if (c.flags & CUR_NULL) return BZON_E_TYPE;
        bzon_status st;
        bzon_type type = (bzon_type)cur_node(&c)->type;
        if (type == BZON_OBJECT || type == BZON_MAP) {
            bzon_status (*get)(const bzon_cursor *, const char *, size_t, bzon_cursor *) =
                type == BZON_MAP ? map_get : key_by_name;
            const char *key = seg;
            char *buf = stack;
            if (escaped) {
                if (len > sizeof stack) {
                    buf = (char *)c.reader->alloc.alloc(c.reader->alloc.ctx, len);
                    if (!buf) return BZON_E_NOMEM;
                }
                size_t n = 0;
                bool ok = true;
                for (size_t i = 0; i < len; i++) {
                    if (seg[i] != '~') { buf[n++] = seg[i]; continue; }
                    if (i + 1 < len && (seg[i + 1] == '0' || seg[i + 1] == '1'))
                        buf[n++] = seg[++i] == '0' ? '~' : '/';
                    else ok = false;
                }
                st = ok ? get(&c, buf, n, &c) : BZON_E_ARG;
                if (buf != stack) c.reader->alloc.free(c.reader->alloc.ctx, buf, len);
            } else {
                st = get(&c, key, len, &c);
            }
        } else if (type == BZON_ARRAY) {
            uint64_t i = 0;
            bool ok = len > 0 && !(len > 1 && seg[0] == '0');
            for (size_t k = 0; ok && k < len; k++) {
                unsigned d = (unsigned)(seg[k] - '0');
                if (d > 9 || i > (UINT64_MAX - d) / 10) ok = false;
                else i = i * 10 + d;
            }
            st = ok ? bzon_cursor_index(c, i, &c) : BZON_E_RANGE;
        } else {
            st = BZON_E_TYPE;
        }
        if (st != BZON_OK) return st;
    }
    *out = c;
    return BZON_OK;
}

/* ---- Scalars ------------------------------------------------------------ */

static bool is_int_type(unsigned t) { return t >= BZON_U8 && t <= BZON_S64; }
static bool is_signed_type(unsigned t) {
    return t == BZON_S8 || t == BZON_S16 || t == BZON_S32 || t == BZON_S64;
}

/* Raw integer: *neg and *i for negative values, otherwise *u. */
static bzon_status read_int(const bzon_cursor *c, bool *neg, int64_t *i, uint64_t *u) {
    if (!valid(c)) return BZON_E_ARG;
    const bzal_node *t = cur_node(c);
    if ((c->flags & CUR_NULL) || !is_int_type(t->type)) return BZON_E_TYPE;
    unsigned bytes = (unsigned)t->size;
    uint64_t raw = bzon_get_le(c->payload, bytes);
    *neg = false;
    if (is_signed_type(t->type) && bytes < 8 && (raw >> (8 * bytes - 1)) & 1)
        raw |= ~UINT64_C(0) << (8 * bytes);   /* sign-extend */
    if (is_signed_type(t->type) && (raw >> 63)) {
        *neg = true;
        *i = (int64_t)raw;   /* two's complement: implementation-defined, but universal */
        return BZON_OK;
    }
    *u = raw;
    return BZON_OK;
}

bzon_status bzon_cursor_bool(bzon_cursor c, bool *out) {
    bzon_status st = want(&c, BZON_BOOL);
    if (st != BZON_OK) return st;
    if (c.payload[0] > 1) return BZON_E_FORMAT;
    if (out) *out = c.payload[0] == 1;
    return BZON_OK;
}

bzon_status bzon_cursor_int(bzon_cursor c, int64_t *out) {
    bool neg;
    int64_t i = 0;
    uint64_t u = 0;
    bzon_status st = read_int(&c, &neg, &i, &u);
    if (st != BZON_OK) return st;
    if (!neg && u > (uint64_t)INT64_MAX) return BZON_E_RANGE;
    if (out) *out = neg ? i : (int64_t)u;
    return BZON_OK;
}

bzon_status bzon_cursor_uint(bzon_cursor c, uint64_t *out) {
    bool neg;
    int64_t i = 0;
    uint64_t u = 0;
    bzon_status st = read_int(&c, &neg, &i, &u);
    if (st != BZON_OK) return st;
    if (neg) return BZON_E_RANGE;
    if (out) *out = u;
    return BZON_OK;
}

bzon_status bzon_cursor_double(bzon_cursor c, double *out) {
    if (!valid(&c)) return BZON_E_ARG;
    const bzal_node *t = cur_node(&c);
    if (c.flags & CUR_NULL) return BZON_E_TYPE;
    double d;
    if (t->type == BZON_F64) {
        uint64_t b = bzon_get_le(c.payload, 8);
        memcpy(&d, &b, sizeof d);
    } else if (t->type == BZON_F32) {
        uint32_t b = (uint32_t)bzon_get_le(c.payload, 4);
        float f;
        memcpy(&f, &b, sizeof f);
        d = f;
    } else if (t->type == BZON_F16) {
        d = bzon_f16_to_f64((uint16_t)bzon_get_le(c.payload, 2));
    } else if (is_int_type(t->type)) {
        bool neg;
        int64_t i = 0;
        uint64_t u = 0;
        read_int(&c, &neg, &i, &u);
        d = neg ? (double)i : (double)u;
    } else {
        return BZON_E_TYPE;
    }
    if (out) *out = d;
    return BZON_OK;
}

bzon_status bzon_cursor_enum(bzon_cursor c, uint32_t *index, const char **name) {
    bzon_status st = want(&c, BZON_ENUM);
    if (st != BZON_OK) return st;
    const bzal_node *t = cur_node(&c);
    uint32_t i = (uint32_t)bzon_get_le(c.payload, (unsigned)t->size);
    if (i >= t->count) return BZON_E_FORMAT;
    if (index) *index = i;
    if (name) *name = bzal_str(c.reader->a, bzal_u32s(c.reader->a, t->list)[i]);
    return BZON_OK;
}

/* ---- Strings and blobs ---------------------------------------------------- */

static bzon_status bytes_of(const bzon_cursor *c, bzon_type type, const void **data, size_t *len) {
    if (!valid(c)) return BZON_E_ARG;
    const uint8_t *p;
    uint64_t n, usize;
    bool compressed;
    const char *why;
    bzon_status st = bzr_bytes(c, type, &p, &n, &usize, &compressed, &why);
    if (st != BZON_OK) return st;
    if (compressed) return BZON_E_COMPRESSED;
    if (data) *data = p;
    if (len) *len = (size_t)n;   /* n is within the buffer, so it fits */
    return BZON_OK;
}

bzon_status bzon_cursor_string(bzon_cursor c, const char **data, size_t *len) {
    return bytes_of(&c, BZON_STRING, (const void **)data, len);
}

bzon_status bzon_cursor_blob(bzon_cursor c, const void **data, size_t *len) {
    return bytes_of(&c, BZON_BLOB, data, len);
}

/* The bytes of a string or blob, whichever it is. */
static bzon_status any_bytes(const bzon_cursor *c, const uint8_t **p, uint64_t *n, uint64_t *usize,
                             bool *compressed) {
    if (!valid(c)) return BZON_E_ARG;
    const char *why;
    bzon_type type = (bzon_type)cur_node(c)->type;
    if (type != BZON_STRING && type != BZON_BLOB) return BZON_E_TYPE;
    return bzr_bytes(c, type, p, n, usize, compressed, &why);
}

bool bzon_cursor_is_compressed(bzon_cursor c) {
    const uint8_t *p;
    uint64_t n, usize;
    bool compressed;
    return any_bytes(&c, &p, &n, &usize, &compressed) == BZON_OK && compressed;
}

bzon_status bzon_cursor_data_size(bzon_cursor c, uint64_t *size) {
    const uint8_t *p;
    uint64_t n, usize;
    bool compressed;
    bzon_status st = any_bytes(&c, &p, &n, &usize, &compressed);
    if (st == BZON_OK && size) *size = usize;
    return st;
}

bzon_status bzon_cursor_data_copy(bzon_cursor c, void *dst, size_t dst_size) {
    const uint8_t *p;
    uint64_t n, usize;
    bool compressed;
    bzon_status st = any_bytes(&c, &p, &n, &usize, &compressed);
    if (st != BZON_OK) return st;
    if (dst_size < usize || (!dst && usize)) return BZON_E_ARG;
    const char *why;
    if (compressed) return bzr_inflate(c.reader, p, n, (uint8_t *)dst, usize, &why);
    if (n) memcpy(dst, p, (size_t)n);
    return BZON_OK;
}

bzon_status bzon_cursor_data_alloc(bzon_cursor c, void **out, size_t *len) {
    if (!out) return BZON_E_ARG;
    *out = NULL;
    if (len) *len = 0;
    const uint8_t *p;
    uint64_t n, usize;
    bool compressed;
    bzon_status st = any_bytes(&c, &p, &n, &usize, &compressed);
    if (st != BZON_OK) return st;
    if (usize > c.reader->max_usize || usize > SIZE_MAX) return BZON_E_LIMIT;
    if (usize) {
        const bzon_allocator *al = &c.reader->alloc;
        void *m = al->alloc(al->ctx, (size_t)usize);
        if (!m) return BZON_E_NOMEM;
        const char *why;
        st = compressed ? bzr_inflate(c.reader, p, n, (uint8_t *)m, usize, &why) : BZON_OK;
        if (st != BZON_OK) {
            al->free(al->ctx, m, (size_t)usize);
            return st;
        }
        if (!compressed) memcpy(m, p, (size_t)n);
        *out = m;
    }
    if (len) *len = (size_t)usize;
    return BZON_OK;
}

void bzon_free(const bzon_reader *r, void *p, size_t len) {
    if (r && p) r->alloc.free(r->alloc.ctx, p, len);
}

/* ---- Iteration ------------------------------------------------------------ */

bzon_iter bzon_iter_begin(bzon_cursor c) {
    bzon_iter it;
    memset(&it, 0, sizeof it);
    it.parent = c;
    if (!valid(&c)) it.status = BZON_E_ARG;
    else if ((c.flags & CUR_NULL) ||
             (cur_node(&c)->type != BZON_ARRAY && cur_node(&c)->type != BZON_OBJECT))
        it.status = BZON_E_TYPE;
    return it;
}

bool bzon_iter_next(bzon_iter *it, const char **key, bzon_cursor *value) {
    if (!it || it->status != BZON_OK) return false;
    const bzon_cursor *c = &it->parent;
    const char *why;
    bzon_cursor v;
    if (cur_node(c)->type == BZON_ARRAY) {
        rd_array ai;
        bzon_status st = bzr_array_info(c, &ai, &why);
        if (st == BZON_OK && it->index >= ai.n) return false;
        if (st == BZON_OK) st = bzr_array_elem(c, &ai, it->index, &v, &why);
        if (st != BZON_OK) { it->status = st; return false; }
        it->index++;
        if (key) *key = NULL;
    } else {
        const bzal_prop *prop;
        bool done;
        uint32_t prev = (uint32_t)it->index;
        bzon_status st = bzr_obj_next(c, &it->pos, &prev, &prop, &v, &done, &why);
        if (st != BZON_OK) { it->status = st; return false; }
        if (done) return false;
        it->index = prev;
        if (key) *key = bzal_str(c->reader->a, prop->name);
    }
    if (value) *value = v;
    return true;
}

bzon_status bzon_iter_status(const bzon_iter *it) { return it ? it->status : BZON_E_ARG; }
