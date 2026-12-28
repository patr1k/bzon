/*
 * Compiled block -> bzon_almanac_desc.
 *
 * Every read is bounds-checked, so this also works on untrusted blocks: loading a
 * .bzal file rebuilds the description with this code, compiles it again and requires
 * the result to be byte-identical (almanac_bin.c). That way the structural check only
 * has to make this walk safe; every semantic rule is enforced by the compiler itself.
 */
#include "almanac.h"

#include <stdarg.h>
#include <stdio.h>

#define MAX_DEPTH 300u   /* the compiler allows 256 nested schemas */

typedef struct desc_holder {
    bzon_almanac_desc desc;       /* first member: this is the pointer users hold */
    bzon_allocator    al;
    bzon_arena        arena;      /* owns the holder and everything the desc points to */
} desc_holder;

typedef struct rd {
    const uint8_t *b;
    size_t         size;
    bzon_arena    *ar;
    bzon_error    *err;
    bzon_status    status;
    uint8_t       *seen;          /* one bit per 8-byte slot: node already visited */
} rd;

BZON_PRINTF(2, 3)
static void bad(rd *r, const char *fmt, ...) {
    if (r->status != BZON_OK) return;
    r->status = BZON_E_FORMAT;
    if (!r->err) return;
    char msg[sizeof r->err->message];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    bzon_set_error(r->err, BZON_E_FORMAT, NULL, "corrupt almanac block: %s", msg);
}

static void nomem(rd *r) {
    if (r->status != BZON_OK) return;
    r->status = BZON_E_NOMEM;
    bzon_set_error(r->err, BZON_E_NOMEM, NULL, "out of memory");
}

static void *zalloc(rd *r, size_t n, size_t size) {
    if (n && size > SIZE_MAX / n) { nomem(r); return NULL; }
    void *p = bzon_arena_alloc(r->ar, n * size);
    if (!p) { nomem(r); return NULL; }
    memset(p, 0, n * size);
    return p;
}

/* `count` entries of `size` bytes at `off`, aligned to `align`, inside the block. */
static bool range_ok(const rd *r, uint32_t off, uint64_t count, size_t size, uint32_t align) {
    if (off % align != 0 || off < sizeof(bzal_block) || off > r->size) return false;
    return count <= (r->size - off) / size;
}

static uint32_t rd_u32(const rd *r, size_t off) {
    uint32_t v;
    memcpy(&v, r->b + off, sizeof v);
    return v;
}

/* Copy of the string at `off` (0 = NULL). Sets an error if out of bounds. */
static const char *rd_str(rd *r, uint32_t off, const char *what) {
    if (r->status != BZON_OK || off == 0) return NULL;
    if (off % 4 != 0 || off < sizeof(bzal_block) + 4 || off >= r->size) {
        bad(r, "%s string offset %u is out of bounds", what, off);
        return NULL;
    }
    uint32_t len = rd_u32(r, off - 4);
    if (len >= r->size - off || r->b[off + len] != 0) {
        bad(r, "%s string at %u is not terminated inside the block", what, off);
        return NULL;
    }
    char *s = bzon_arena_strdup(r->ar, (const char *)r->b + off, len);
    if (!s) nomem(r);
    return s;
}

static const bzon_schema *rd_node(rd *r, uint32_t off, unsigned depth) {
    if (r->status != BZON_OK) return NULL;
    if (depth > MAX_DEPTH) { bad(r, "schema nesting is too deep"); return NULL; }
    if (!range_ok(r, off, 1, sizeof(bzal_node), 8)) { bad(r, "node offset %u is out of bounds", off); return NULL; }
    size_t slot = off / 8;
    if (r->seen[slot / 8] & (1u << (slot % 8))) { bad(r, "node %u is referenced twice", off); return NULL; }
    r->seen[slot / 8] = (uint8_t)(r->seen[slot / 8] | (1u << (slot % 8)));

    bzal_node n;
    memcpy(&n, r->b + off, sizeof n);
    if (n.type > BZON_MAP) { bad(r, "node %u has unknown type %u", off, n.type); return NULL; }

    bzon_schema *s = (bzon_schema *)zalloc(r, 1, sizeof *s);
    if (!s) return NULL;
    s->type = (bzon_type)n.type;
    s->nullable = (n.flags & BZAL_F_NULLABLE) != 0;
    s->has_length = (n.flags & BZAL_F_HAS_LENGTH) != 0;
    s->length = n.length;
    s->max_length = n.max_length;
    s->compress = (n.flags & BZAL_F_COMPRESS) != 0;
    s->description = rd_str(r, n.description, "description");

    switch (n.type) {
    case BZON_OBJECT: {
        if (!range_ok(r, n.list, n.count, sizeof(bzal_prop), 4)) {
            bad(r, "property list of node %u is out of bounds", off);
            return NULL;
        }
        bzon_property *props = (bzon_property *)zalloc(r, n.count, sizeof *props);
        if (!props) return NULL;
        for (uint32_t i = 0; i < n.count && r->status == BZON_OK; i++) {
            bzal_prop p;
            memcpy(&p, r->b + n.list + (size_t)i * sizeof p, sizeof p);
            props[i].name = rd_str(r, p.name, "property name");
            if (!props[i].name && r->status == BZON_OK) bad(r, "property without a name in node %u", off);
            props[i].required = p.required != 0;
            props[i].schema = rd_node(r, p.node, depth + 1);
        }
        s->properties = props;
        s->property_count = n.count;
        break;
    }
    case BZON_ARRAY: {
        if (!range_ok(r, n.list, n.count, sizeof(uint32_t), 4)) {
            bad(r, "prefixItems list of node %u is out of bounds", off);
            return NULL;
        }
        const bzon_schema **items = (const bzon_schema **)zalloc(r, n.count, sizeof *items);
        if (!items) return NULL;
        for (uint32_t i = 0; i < n.count && r->status == BZON_OK; i++)
            items[i] = rd_node(r, rd_u32(r, n.list + (size_t)i * 4), depth + 1);
        s->prefix_items = items;
        s->prefix_count = n.count;
        if (n.items) s->items = rd_node(r, n.items, depth + 1);
        break;
    }
    case BZON_ENUM: {
        if (!range_ok(r, n.list, n.count, sizeof(uint32_t), 4)) {
            bad(r, "enum list of node %u is out of bounds", off);
            return NULL;
        }
        const char **vals = (const char **)zalloc(r, n.count, sizeof *vals);
        if (!vals) return NULL;
        for (uint32_t i = 0; i < n.count && r->status == BZON_OK; i++) {
            vals[i] = rd_str(r, rd_u32(r, n.list + (size_t)i * 4), "enum value");
            if (!vals[i] && r->status == BZON_OK) bad(r, "missing enum value in node %u", off);
        }
        s->enum_values = vals;
        s->enum_count = n.count;
        break;
    }
    case BZON_REF:
        s->ref = rd_str(r, n.ref_name, "$ref name");
        if (!s->ref && r->status == BZON_OK) bad(r, "$ref node %u has no target name", off);
        break;
    case BZON_MAP: {
        /* A plain string key node is what compiling `keys == NULL` builds. */
        const bzon_schema *k = rd_node(r, n.list, depth + 1);
        if (k && (k->type != BZON_STRING || k->description)) s->keys = k;
        s->values = rd_node(r, n.items, depth + 1);
        break;
    }
    default:
        break;
    }
    return r->status == BZON_OK ? s : NULL;
}

bzon_status bzal_block_to_desc(const uint8_t *block, size_t size, const bzon_allocator *al,
                               bzon_almanac_desc **out, bzon_error *err) {
    *out = NULL;
    rd r;
    memset(&r, 0, sizeof r);
    r.b = block;
    r.size = size;
    r.err = err;

    bzal_block h;
    if (size < sizeof h) {
        bad(&r, "block is smaller than its header");
        return r.status;
    }
    memcpy(&h, block, sizeof h);
    if (h.size != size) {
        bad(&r, "block header says %u bytes, but the block has %zu", h.size, size);
        return r.status;
    }

    bzon_arena ar;
    bzon_arena_init(&ar, al);
    r.ar = &ar;
    desc_holder *holder = (desc_holder *)zalloc(&r, 1, sizeof *holder);
    size_t seen_size = size / 64 + 1;
    r.seen = holder ? (uint8_t *)al->alloc(al->ctx, seen_size) : NULL;
    if (holder && !r.seen) nomem(&r);
    if (r.seen) memset(r.seen, 0, seen_size);

    bzon_almanac_desc *d = holder ? &holder->desc : NULL;
    if (d) {
        d->id = h.almanac_id;
        d->id_string = rd_str(&r, h.id_string, "$id");
        d->description = rd_str(&r, h.description, "description");
        d->root = rd_node(&r, h.root, 0);
        if (r.status == BZON_OK && !range_ok(&r, h.defs, h.def_count, sizeof(bzal_def), 4))
            bad(&r, "$defs table is out of bounds");
        if (r.status == BZON_OK && h.def_count) {
            bzon_def *defs = (bzon_def *)zalloc(&r, h.def_count, sizeof *defs);
            for (uint32_t i = 0; defs && i < h.def_count && r.status == BZON_OK; i++) {
                bzal_def e;
                memcpy(&e, block + h.defs + (size_t)i * sizeof e, sizeof e);
                defs[i].name = rd_str(&r, e.name, "$defs name");
                if (!defs[i].name && r.status == BZON_OK) bad(&r, "$defs entry %u has no name", i);
                defs[i].schema = rd_node(&r, e.node, 0);
            }
            d->defs = defs;
            d->def_count = h.def_count;
        }
    }
    if (r.seen) al->free(al->ctx, r.seen, seen_size);
    if (r.status != BZON_OK) {
        bzon_arena_free(&ar);
        return r.status;
    }
    holder->al = *al;
    holder->arena = ar;
    holder->arena.al = &holder->al;
    *out = d;
    return BZON_OK;
}

bzon_status bzon_almanac_to_desc(const bzon_almanac *a, const bzon_allocator *alloc,
                                 bzon_almanac_desc **out) {
    if (!out) return BZON_E_ARG;
    *out = NULL;
    const bzon_allocator *al = bzon_allocator_or_default(alloc);
    if (!a || !al) return BZON_E_ARG;
    return bzal_block_to_desc(a->block, a->block_size, al, out, NULL);
}

void bzon_almanac_desc_free(bzon_almanac_desc *desc, const bzon_allocator *alloc) {
    (void)alloc;   /* the holder keeps its own copy of the allocator */
    if (!desc) return;
    desc_holder *holder = (desc_holder *)(void *)desc;
    bzon_allocator al = holder->al;      /* copy out: the holder lives in the arena */
    bzon_arena ar = holder->arena;
    ar.al = &al;
    bzon_arena_free(&ar);
}
