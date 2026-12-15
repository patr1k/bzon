/*
 * Binary almanac files (.bzal): a 32-byte header plus the compiled block as it sits in
 * memory (docs/API.md, "Binary almanac files").
 *
 * The header is always little-endian, so any build can read it and report a byte-order
 * or layout mismatch cleanly. The block is in the byte order of the build that wrote it.
 */
#include "almanac.h"

#include <stddef.h>
#include <stdio.h>

#define BZAL_FILE_HEADER 32u
#define BZAL_MAX_BLOCK   0x7FFFFFF0u   /* same limit as the compiler */

enum { ORDER_LITTLE = 1, ORDER_BIG = 2 };

static uint8_t host_order(void) {
    const uint16_t one = 1;
    uint8_t first;
    memcpy(&first, &one, 1);
    return first ? ORDER_LITTLE : ORDER_BIG;
}

static void put_le(uint8_t *p, uint64_t v, unsigned n) {
    for (unsigned i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static uint64_t get_le(const uint8_t *p, unsigned n) {
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++) v |= (uint64_t)p[i] << (8 * i);
    return v;
}

/* ---- Field walk ------------------------------------------------------------------- */

typedef struct walk {
    const uint8_t *b;
    bzal_field_fn  fn;
    void          *ctx;
} walk;

static uint32_t rd32(const walk *w, uint32_t off) {
    uint32_t v;
    memcpy(&v, w->b + off, sizeof v);
    return v;
}

#define FIELD(w, base, type, member) \
    (w)->fn((w)->ctx, (uint32_t)((base) + offsetof(type, member)), \
            (uint32_t)sizeof(((type *)0)->member), (unsigned)sizeof(((type *)0)->member))
#define BYTES(w, base, type, member) \
    (w)->fn((w)->ctx, (uint32_t)((base) + offsetof(type, member)), \
            (uint32_t)sizeof(((type *)0)->member), 1)

static void walk_str(const walk *w, uint32_t off) {
    if (!off) return;
    w->fn(w->ctx, off - 4, 4, 4);
    w->fn(w->ctx, off, rd32(w, off - 4) + 1, 1);
}

static void walk_u32s(const walk *w, uint32_t off, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) w->fn(w->ctx, off + 4 * i, 4, 4);
}

static void walk_node(const walk *w, uint32_t off) {
    bzal_node n;
    memcpy(&n, w->b + off, sizeof n);
    BYTES(w, off, bzal_node, type);
    BYTES(w, off, bzal_node, flags);
    FIELD(w, off, bzal_node, scratch);
    FIELD(w, off, bzal_node, description);
    FIELD(w, off, bzal_node, length);
    FIELD(w, off, bzal_node, max_length);
    FIELD(w, off, bzal_node, size);
    FIELD(w, off, bzal_node, count);
    FIELD(w, off, bzal_node, list);
    FIELD(w, off, bzal_node, items);
    FIELD(w, off, bzal_node, ref_name);
    FIELD(w, off, bzal_node, hash);
    FIELD(w, off, bzal_node, hash_mask);
    walk_str(w, n.description);
    switch (n.type) {
    case BZON_OBJECT:
        for (uint32_t i = 0; i < n.count; i++) {
            uint32_t p = n.list + i * (uint32_t)sizeof(bzal_prop);
            FIELD(w, p, bzal_prop, name);
            FIELD(w, p, bzal_prop, node);
            FIELD(w, p, bzal_prop, id);
            BYTES(w, p, bzal_prop, required);
            BYTES(w, p, bzal_prop, reserved);
            walk_str(w, rd32(w, p + (uint32_t)offsetof(bzal_prop, name)));
        }
        break;
    case BZON_ARRAY:
        walk_u32s(w, n.list, n.count);
        break;
    case BZON_ENUM:
        walk_u32s(w, n.list, n.count);
        for (uint32_t i = 0; i < n.count; i++) walk_str(w, rd32(w, n.list + 4 * i));
        break;
    case BZON_REF:
        walk_str(w, n.ref_name);
        break;
    default:
        break;
    }
    if (n.hash) walk_u32s(w, n.hash, n.hash_mask + 1);
}

void bzal_block_fields(const uint8_t *block, bzal_field_fn fn, void *ctx) {
    walk w = { block, fn, ctx };
    bzal_block h;
    memcpy(&h, block, sizeof h);
    FIELD(&w, 0, bzal_block, size);
    FIELD(&w, 0, bzal_block, layout_version);
    FIELD(&w, 0, bzal_block, almanac_id);
    FIELD(&w, 0, bzal_block, root);
    FIELD(&w, 0, bzal_block, description);
    FIELD(&w, 0, bzal_block, id_string);
    FIELD(&w, 0, bzal_block, def_count);
    FIELD(&w, 0, bzal_block, defs);
    FIELD(&w, 0, bzal_block, key_count);
    FIELD(&w, 0, bzal_block, keys);
    FIELD(&w, 0, bzal_block, node_count);
    FIELD(&w, 0, bzal_block, nodes);
    FIELD(&w, 0, bzal_block, fingerprint);
    BYTES(&w, 0, bzal_block, id_width);
    BYTES(&w, 0, bzal_block, reserved);
    walk_str(&w, h.description);
    walk_str(&w, h.id_string);
    for (uint32_t i = 0; i < h.def_count; i++) {
        uint32_t d = h.defs + i * (uint32_t)sizeof(bzal_def);
        FIELD(&w, d, bzal_def, name);
        FIELD(&w, d, bzal_def, node);
        walk_str(&w, rd32(&w, d));
    }
    for (uint32_t i = 0; i <= h.key_count; i++) {
        uint32_t k = h.keys + i * (uint32_t)sizeof(bzal_key);
        FIELD(&w, k, bzal_key, object);
        FIELD(&w, k, bzal_key, prop);
    }
    walk_u32s(&w, h.nodes, h.node_count);
    for (uint32_t i = 0; i < h.node_count; i++) walk_node(&w, rd32(&w, h.nodes + 4 * i));
}

/* Reverse every integer field of `b` (a copy of the host-order block `src`). */
typedef struct swap_ctx {
    uint8_t *b;
} swap_ctx;

static void swap_field(void *ctx, uint32_t off, uint32_t len, unsigned width) {
    (void)len;
    uint8_t *p = ((swap_ctx *)ctx)->b + off;
    for (unsigned i = 0; i < width / 2; i++) {
        uint8_t t = p[i];
        p[i] = p[width - 1 - i];
        p[width - 1 - i] = t;
    }
}

bzon_status bzal_save(const bzon_almanac *a, bool big_endian, bzon_buffer *out) {
    if (!a || !out || !bzon_buf_allocator(out)) return BZON_E_ARG;
    uint8_t order = big_endian ? ORDER_BIG : ORDER_LITTLE;
    uint8_t h[BZAL_FILE_HEADER] = { 'B', 'Z', 'A', 'L' };
    put_le(h + 4, BZON_ALMANAC_LAYOUT_VERSION, 2);
    h[6] = order;
    put_le(h + 8, bzal_header(a)->almanac_id, 2);
    put_le(h + 16, a->block_size, 8);

    size_t start = out->size;
    if (a->block_size > SIZE_MAX - sizeof h || !bzon_buf_reserve(out, sizeof h + a->block_size))
        return BZON_E_NOMEM;
    bzon_buf_append(out, h, sizeof h);           /* cannot fail after the reserve */
    bzon_buf_append(out, a->block, a->block_size);
    uint8_t *block = out->data + start + sizeof h;
    if (order != host_order()) {
        swap_ctx sc = { block };
        bzal_block_fields(a->block, swap_field, &sc);   /* walk the original, swap the copy */
    }
    put_le(out->data + start + 12, bzon_crc32(0, block, a->block_size), 4);
    return BZON_OK;
}

bzon_status bzon_almanac_save(const bzon_almanac *a, bzon_buffer *out) {
    return bzal_save(a, host_order() == ORDER_BIG, out);
}

/* The block must be exactly what the compiler produces from its own description. */
static bzon_status verify_block(const uint8_t *block, size_t size, const bzon_allocator *al,
                                bzon_error *err) {
    bzon_almanac_desc *d = NULL;
    bzon_status st = bzal_block_to_desc(block, size, al, &d, err);
    if (st != BZON_OK) return st;

    bzon_almanac *again = NULL;
    bzon_error cerr;
    st = bzon_almanac_compile(d, al, &again, &cerr);
    bzon_almanac_desc_free(d, al);
    if (st == BZON_E_NOMEM) {
        bzon_set_error(err, st, NULL, "out of memory checking almanac");
        return st;
    }
    if (st != BZON_OK) {
        bzon_set_error(err, BZON_E_FORMAT, NULL, "corrupt almanac block: it describes an invalid almanac (%s)",
                       cerr.message);
        return BZON_E_FORMAT;
    }
    bool same = again->block_size == size && memcmp(again->block, block, size) == 0;
    bzon_almanac_free(again);
    if (!same) {
        bzon_set_error(err, BZON_E_FORMAT, NULL,
                       "corrupt almanac block: it differs from what the compiler produces for it");
        return BZON_E_FORMAT;
    }
    return BZON_OK;
}

bzon_status bzon_almanac_load(const void *data, size_t size, uint32_t flags,
                              const bzon_allocator *alloc, bzon_almanac **out, bzon_error *err) {
    if (err) memset(err, 0, sizeof *err);
    if (!out) {
        bzon_set_error(err, BZON_E_ARG, NULL, "`out` is NULL");
        return BZON_E_ARG;
    }
    *out = NULL;
    const bzon_allocator *al = bzon_allocator_or_default(alloc);
    if (!al || (!data && size) || (flags & ~(uint32_t)(BZON_ALM_LOAD_IN_PLACE | BZON_ALM_LOAD_TRUSTED))) {
        bzon_set_error(err, BZON_E_ARG, NULL, !al ? "allocator must set alloc, realloc and free"
                                                  : !data ? "`data` is NULL" : "unknown flags");
        return BZON_E_ARG;
    }

    const uint8_t *p = (const uint8_t *)data;
    if (size < BZAL_FILE_HEADER || memcmp(p, "BZAL", 4) != 0) {
        bzon_set_error(err, BZON_E_FORMAT, NULL, "not a binary almanac (.bzal) file");
        return BZON_E_FORMAT;
    }
    if (p[7] != 0 || get_le(p + 10, 2) != 0 || get_le(p + 24, 8) != 0) {
        bzon_set_error(err, BZON_E_FORMAT, NULL, "reserved .bzal header fields are not zero");
        return BZON_E_FORMAT;
    }
    unsigned layout = (unsigned)get_le(p + 4, 2);
    if (layout != BZON_ALMANAC_LAYOUT_VERSION) {
        bzon_set_error(err, BZON_E_UNSUPPORTED, NULL,
                       ".bzal layout version %u, but this library uses %u: rebuild it from the JSON almanac",
                       layout, BZON_ALMANAC_LAYOUT_VERSION);
        return BZON_E_UNSUPPORTED;
    }
    if (p[6] != host_order()) {
        if (p[6] != ORDER_LITTLE && p[6] != ORDER_BIG) {
            bzon_set_error(err, BZON_E_FORMAT, NULL, "invalid byte order %u in .bzal header", p[6]);
            return BZON_E_FORMAT;
        }
        bzon_set_error(err, BZON_E_UNSUPPORTED, NULL,
                       ".bzal file was written for a different byte order: rebuild it from the JSON almanac");
        return BZON_E_UNSUPPORTED;
    }
    uint64_t block_size = get_le(p + 16, 8);
    if (block_size != size - BZAL_FILE_HEADER || block_size < sizeof(bzal_block) || block_size > BZAL_MAX_BLOCK) {
        bzon_set_error(err, BZON_E_FORMAT, NULL, ".bzal block size %llu does not match the file (%zu bytes)",
                       (unsigned long long)block_size, size);
        return BZON_E_FORMAT;
    }
    const uint8_t *block = p + BZAL_FILE_HEADER;
    size_t bsize = (size_t)block_size;
    if ((flags & BZON_ALM_LOAD_IN_PLACE) && ((uintptr_t)block % 8) != 0) {
        bzon_set_error(err, BZON_E_ARG, NULL, "in-place loading needs 8-byte aligned data");
        return BZON_E_ARG;
    }

    /* Cheap header consistency, checked even for trusted data. */
    bzal_block h;
    memcpy(&h, block, sizeof h);
    if (h.size != bsize || h.layout_version != BZON_ALMANAC_LAYOUT_VERSION || h.almanac_id != get_le(p + 8, 2)) {
        bzon_set_error(err, BZON_E_FORMAT, NULL, "corrupt almanac block: header does not match the file header");
        return BZON_E_FORMAT;
    }

    if (!(flags & BZON_ALM_LOAD_TRUSTED)) {
        uint32_t want = (uint32_t)get_le(p + 12, 4), got = bzon_crc32(0, block, bsize);
        if (want != got) {
            bzon_set_error(err, BZON_E_CHECKSUM, NULL, ".bzal CRC-32 mismatch (stored %08x, computed %08x)",
                           want, got);
            return BZON_E_CHECKSUM;
        }
        bzon_status st = verify_block(block, bsize, al, err);
        if (st != BZON_OK) return st;
    }

    bzon_almanac *a = (bzon_almanac *)al->alloc(al->ctx, sizeof *a);
    if (!a) {
        bzon_set_error(err, BZON_E_NOMEM, NULL, "out of memory loading almanac");
        return BZON_E_NOMEM;
    }
    a->alloc = *al;
    a->block_size = bsize;
    if (flags & BZON_ALM_LOAD_IN_PLACE) {
        a->block = block;
        a->block_capacity = 0;
        a->owns_block = false;
    } else {
        uint8_t *copy = (uint8_t *)al->alloc(al->ctx, bsize);
        if (!copy || ((uintptr_t)copy % 8) != 0) {
            if (copy) al->free(al->ctx, copy, bsize);
            al->free(al->ctx, a, sizeof *a);
            bzon_set_error(err, copy ? BZON_E_ARG : BZON_E_NOMEM, NULL,
                           copy ? "allocator returned memory that is not 8-byte aligned"
                                : "out of memory loading almanac");
            return copy ? BZON_E_ARG : BZON_E_NOMEM;
        }
        memcpy(copy, block, bsize);
        a->block = copy;
        a->block_capacity = bsize;
        a->owns_block = true;
    }
    *out = a;
    return BZON_OK;
}
