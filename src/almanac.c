/*
 * Almanac compiler: bzon_almanac_desc -> one relocatable block (see almanac.h).
 *
 * Phases:
 *   1. build    Deep-copy the description into the block in SPEC §4.5 traversal order
 *               (root, then $defs), assigning key identifiers and validating each node.
 *   2. resolve  Point every $ref node at its final, non-ref target and work out
 *               effective nullability along the reference chain.
 *   3. cycles   Reject types that can never end: a cycle of required, non-nullable
 *               edges (SPEC §4.3/§4.4).
 *   4. sizes    Compute fixed sizes S, and array and map packing (SPEC §4.3, §6.5, §6.6).
 *   5. fingerprint  Hash everything that decides how bytes are interpreted (SPEC §4.8).
 */
#include "almanac.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define BZAL_MAX_DEPTH      256u           /* schema nesting depth in a description */
#define BZAL_MAX_KEYS       65535u         /* SPEC §4.5 */
#define BZAL_MAX_ENUM       65536u         /* SPEC §4.2 */
#define BZAL_MAX_BLOCK      0x7FFFFFF0u    /* keeps all offsets comfortably in uint32_t */
#define BZAL_MAX_SIZE_DEPTH 4096u          /* recursion guard for the size pass */

/* Scratch states stored in bzal_node.scratch during compilation. */
enum { SCR_WHITE = 0, SCR_GRAY, SCR_BLACK, SCR_SIZING, SCR_SIZED };

typedef struct u32vec {
    uint32_t *v;
    size_t    n, cap;
} u32vec;

typedef struct ctx {
    const bzon_allocator    *al;
    const bzon_almanac_desc *desc;
    bzon_error              *err;
    bzon_status              status;

    uint8_t *buf;                 /* the block under construction */
    size_t   size, cap;

    u32vec nodes;                 /* offsets of all nodes, in build order */
    u32vec key_props;             /* key id - 1 -> bzal_prop offset */
    u32vec key_objs;              /* key id - 1 -> declaring object node offset */
    u32vec def_nodes;             /* def index -> node offset */

    const bzon_schema *stack[BZAL_MAX_DEPTH];  /* ancestors, to catch pointer cycles */
    size_t             depth;

    bzon_path path;               /* JSON pointer of the node being built */
    bool      root_top;           /* the next build() is the root schema itself */
} ctx;

#define AT(c, T, off) ((T *)(void *)((c)->buf + (off)))

/* ------------------------------------------------------------------------ */
/* Errors and paths                                                          */
/* ------------------------------------------------------------------------ */

BZON_PRINTF(3, 4)
static void fail(ctx *c, bzon_status status, const char *fmt, ...) {
    if (c->status != BZON_OK) return;   /* keep the first error */
    c->status = status;
    if (!c->err) return;
    char msg[sizeof c->err->message];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    bzon_set_error(c->err, status, c->path.s, "%s", msg);
}

#define path_raw(c, x)     bzon_path_raw(&(c)->path, (x))
#define path_segment(c, x) bzon_path_segment(&(c)->path, (x))
#define path_index(c, x)   bzon_path_index(&(c)->path, (x))
#define path_restore(c, x) bzon_path_restore(&(c)->path, (x))

/* ------------------------------------------------------------------------ */
/* Block and vector growth                                                   */
/* ------------------------------------------------------------------------ */

/* Reserve `n` zeroed bytes aligned to `align` (a power of two). Returns the offset;
 * check c->status for failure (the header legitimately lives at offset 0). */
static uint32_t reserve(ctx *c, size_t n, size_t align) {
    if (c->status != BZON_OK) return 0;
    size_t off = (c->size + align - 1) & ~(align - 1);
    if (n > BZAL_MAX_BLOCK || off > BZAL_MAX_BLOCK - n) {
        fail(c, BZON_E_LIMIT, "almanac is too large (over %u bytes compiled)", BZAL_MAX_BLOCK);
        return 0;
    }
    size_t end = off + n;
    if (end > c->cap) {
        size_t cap = c->cap ? c->cap : 1024;
        while (cap < end) cap *= 2;
        uint8_t *p = c->buf ? (uint8_t *)c->al->realloc(c->al->ctx, c->buf, c->cap, cap)
                            : (uint8_t *)c->al->alloc(c->al->ctx, cap);
        if (!p) {
            fail(c, BZON_E_NOMEM, "out of memory compiling almanac");
            return 0;
        }
        c->buf = p;
        c->cap = cap;
    }
    memset(c->buf + c->size, 0, end - c->size);
    c->size = end;
    return (uint32_t)off;
}

static void vec_push(ctx *c, u32vec *v, uint32_t x) {
    if (c->status != BZON_OK) return;
    if (v->n == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 32;
        uint32_t *p = v->v ? (uint32_t *)c->al->realloc(c->al->ctx, v->v, v->cap * sizeof *p, cap * sizeof *p)
                           : (uint32_t *)c->al->alloc(c->al->ctx, cap * sizeof *p);
        if (!p) {
            fail(c, BZON_E_NOMEM, "out of memory compiling almanac");
            return;
        }
        v->v = p;
        v->cap = cap;
    }
    v->v[v->n++] = x;
}

static void vec_free(ctx *c, u32vec *v) {
    if (v->v) c->al->free(c->al->ctx, v->v, v->cap * sizeof *v->v);
    v->v = NULL;
    v->n = v->cap = 0;
}

/* Store a string; returns its offset (pointing at the bytes), or 0 for NULL/failure.
 * Strings must be UTF-8 so that the almanac can always be written as JSON. */
static uint32_t put_str(ctx *c, const char *s) {
    if (!s || c->status != BZON_OK) return 0;
    size_t n = strlen(s);
    if (n > BZAL_MAX_BLOCK) {
        fail(c, BZON_E_LIMIT, "string is too long");
        return 0;
    }
    if (!bzon_utf8_valid(s, n)) {
        fail(c, BZON_E_ALMANAC, "string is not valid UTF-8");
        return 0;
    }
    uint32_t off = reserve(c, sizeof(uint32_t) + n + 1, 4);
    if (c->status != BZON_OK) return 0;
    uint32_t n32 = (uint32_t)n;
    memcpy(c->buf + off, &n32, sizeof n32);
    memcpy(c->buf + off + sizeof n32, s, n);
    return off + (uint32_t)sizeof n32;
}

static uint32_t str_len(ctx *c, uint32_t off) {
    uint32_t n;
    memcpy(&n, c->buf + off - sizeof n, sizeof n);
    return n;
}

/* ------------------------------------------------------------------------ */
/* Name hash tables (object properties and enum values)                      */
/* ------------------------------------------------------------------------ */

/* Entry i's name is the uint32_t string offset at list + i * stride. Returns false and
 * reports an error, at the later duplicate, if two names are equal. */
static bool build_hash(ctx *c, uint32_t node_off, size_t stride, bool is_enum) {
    uint32_t count = AT(c, bzal_node, node_off)->count;
    if (count == 0) return true;

    uint32_t size = 2;
    while (size < 2u * count) size *= 2;
    uint32_t table = reserve(c, (size_t)size * sizeof(uint32_t), 4);
    if (c->status != BZON_OK) return false;

    bzal_node *n = AT(c, bzal_node, node_off);
    n->hash = table;
    n->hash_mask = size - 1;
    uint32_t list = n->list;

    for (uint32_t i = 0; i < count; i++) {
        uint32_t name;
        memcpy(&name, c->buf + list + (size_t)i * stride, sizeof name);
        uint32_t len = str_len(c, name);
        uint32_t h = bzon_fnv1a32(c->buf + name, len) & (size - 1);
        uint32_t *t = AT(c, uint32_t, table);
        while (t[h] != 0) {
            uint32_t other;
            memcpy(&other, c->buf + list + (size_t)(t[h] - 1) * stride, sizeof other);
            if (str_len(c, other) == len && memcmp(c->buf + other, c->buf + name, len) == 0) {
                const char *str = (const char *)(c->buf + name);
                if (is_enum) {
                    path_raw(c, "/enum");
                    path_index(c, i);
                } else {
                    path_raw(c, "/properties");
                    path_segment(c, str);
                }
                fail(c, BZON_E_ALMANAC, "duplicate %s \"%s\"", is_enum ? "enum value" : "property name", str);
                return false;
            }
            h = (h + 1) & (size - 1);
        }
        t[h] = i + 1;
    }
    return true;
}

static long find_name(const bzon_almanac *a, const bzal_node *n, size_t stride,
                      const char *name, size_t len) {
    if (!n->hash || !name) return -1;
    const uint32_t *t = bzal_u32s(a, n->hash);
    uint32_t h = bzon_fnv1a32(name, len) & n->hash_mask;
    for (;;) {
        uint32_t e = t[h];
        if (e == 0) return -1;
        uint32_t s;
        memcpy(&s, a->block + n->list + (size_t)(e - 1) * stride, sizeof s);
        if (bzal_str_len(a, s) == len && memcmp(a->block + s, name, len) == 0) return (long)(e - 1);
        h = (h + 1) & n->hash_mask;
    }
}

long bzal_find_prop(const bzon_almanac *a, const bzal_node *obj, const char *name, size_t len) {
    obj = bzal_resolve(a, obj);
    if (obj->type != BZON_OBJECT) return -1;
    return find_name(a, obj, sizeof(bzal_prop), name, len);
}

long bzal_find_enum(const bzon_almanac *a, const bzal_node *en, const char *name, size_t len) {
    en = bzal_resolve(a, en);
    if (en->type != BZON_ENUM) return -1;
    return find_name(a, en, sizeof(uint32_t), name, len);
}

const bzal_node *bzal_find_def(const bzon_almanac *a, const char *name, size_t len) {
    const bzal_block *h = bzal_header(a);
    const bzal_def *d = bzal_defs(a);
    for (uint32_t i = 0; i < h->def_count; i++) {
        if (bzal_str_len(a, d[i].name) == len && memcmp(a->block + d[i].name, name, len) == 0)
            return bzal_node_at(a, d[i].node);
    }
    return NULL;
}

/* ------------------------------------------------------------------------ */
/* Phase 1: build                                                            */
/* ------------------------------------------------------------------------ */

static const char *type_name(bzon_type t) {
    static const char *const names[] = {
        "bool", "u8", "s8", "u16", "s16", "u32", "s32", "u64", "s64", "f16", "f32", "f64",
        "enum", "string", "blob", "array", "object", "$ref", "map"
    };
    return (unsigned)t < sizeof names / sizeof names[0] ? names[t] : "?";
}

static uint64_t scalar_size(bzon_type t) {
    switch (t) {
    case BZON_BOOL: case BZON_U8: case BZON_S8:                 return 1;
    case BZON_U16: case BZON_S16: case BZON_F16:                return 2;
    case BZON_U32: case BZON_S32: case BZON_F32:                return 4;
    case BZON_U64: case BZON_S64: case BZON_F64:                return 8;
    default:                                                    return 0;
    }
}

static bool desc_has_def(const ctx *c, const char *name) {
    for (size_t i = 0; i < c->desc->def_count; i++)
        if (strcmp(c->desc->defs[i].name, name) == 0) return true;
    return false;
}

/* Reject fields that don't belong to the node's type, so mistakes in hand-written
 * C descriptions surface early instead of being silently ignored. */
static void check_fields(ctx *c, const bzon_schema *s) {
    bzon_type t = s->type;
    bool sized = t == BZON_STRING || t == BZON_BLOB || t == BZON_ARRAY;
    if (s->has_length && t == BZON_MAP)
        fail(c, BZON_E_ALMANAC, "`length` does not apply to map (only `max_length`, as a hint)");
    else if ((s->has_length || s->max_length) && !sized && t != BZON_MAP)
        fail(c, BZON_E_ALMANAC, "`length`/`max_length` apply only to string, blob and array, not %s",
             type_name(t));
    else if ((s->values || s->keys) && t != BZON_MAP)
        fail(c, BZON_E_ALMANAC, "`%s` applies only to map, not %s", s->values ? "values" : "keys", type_name(t));
    else if (s->compress && t != BZON_STRING && t != BZON_BLOB)
        fail(c, BZON_E_ALMANAC, "`compress` applies only to string and blob, not %s", type_name(t));
    else if ((s->properties || s->property_count) && t != BZON_OBJECT)
        fail(c, BZON_E_ALMANAC, "`properties` apply only to object, not %s", type_name(t));
    else if ((s->prefix_items || s->prefix_count || s->items) && t != BZON_ARRAY)
        fail(c, BZON_E_ALMANAC, "`items`/`prefixItems` apply only to array, not %s", type_name(t));
    else if ((s->enum_values || s->enum_count) && t != BZON_ENUM)
        fail(c, BZON_E_ALMANAC, "enum values apply only to enum, not %s", type_name(t));
    else if (s->ref && t != BZON_REF)
        fail(c, BZON_E_ALMANAC, "`ref` applies only to $ref nodes, not %s", type_name(t));
    else if (s->has_length && s->max_length && s->max_length < s->length)
        fail(c, BZON_E_ALMANAC, "`max_length` (%llu) is less than `length` (%llu)",
             (unsigned long long)s->max_length, (unsigned long long)s->length);
}

static uint32_t build(ctx *c, const bzon_schema *s);

static void build_object(ctx *c, uint32_t off, const bzon_schema *s) {
    if (s->property_count && !s->properties) {
        fail(c, BZON_E_ALMANAC, "object has property_count %zu but no properties", s->property_count);
        return;
    }
    if (s->property_count > BZAL_MAX_KEYS) {
        fail(c, BZON_E_ALMANAC, "too many key identifiers (limit %u)", BZAL_MAX_KEYS);
        return;
    }
    uint32_t count = (uint32_t)s->property_count;
    uint32_t list = reserve(c, (size_t)count * sizeof(bzal_prop), 4);
    if (c->status != BZON_OK) return;
    AT(c, bzal_node, off)->count = count;
    AT(c, bzal_node, off)->list = list;

    for (uint32_t i = 0; i < count && c->status == BZON_OK; i++) {
        const bzon_property *p = &s->properties[i];
        size_t saved = c->path.len;
        if (!p->name) {
            path_raw(c, "/properties");
            fail(c, BZON_E_ALMANAC, "property %u has no name", i);
            return;
        }
        path_raw(c, "/properties");
        path_segment(c, p->name);

        size_t id = c->key_props.n + 1;           /* SPEC §4.5: id assigned, then visit */
        if (id > BZAL_MAX_KEYS) {
            fail(c, BZON_E_ALMANAC, "too many key identifiers (limit %u)", BZAL_MAX_KEYS);
            return;
        }
        uint32_t name = put_str(c, p->name);
        uint32_t prop = list + i * (uint32_t)sizeof(bzal_prop);
        vec_push(c, &c->key_props, prop);
        vec_push(c, &c->key_objs, off);
        if (c->status != BZON_OK) return;
        AT(c, bzal_prop, prop)->name = name;
        AT(c, bzal_prop, prop)->id = (uint16_t)id;
        AT(c, bzal_prop, prop)->required = p->required ? 1 : 0;

        uint32_t child = build(c, p->schema);
        if (c->status != BZON_OK) return;
        AT(c, bzal_prop, prop)->node = child;
        path_restore(c, saved);
    }
    build_hash(c, off, sizeof(bzal_prop), false);
}

static void build_array(ctx *c, uint32_t off, const bzon_schema *s) {
    if (s->prefix_count && !s->prefix_items) {
        fail(c, BZON_E_ALMANAC, "array has prefix_count %zu but no prefix_items", s->prefix_count);
        return;
    }
    if (!s->prefix_count && !s->items) {
        fail(c, BZON_E_ALMANAC, "array needs `items` or `prefixItems`");
        return;
    }
    if (s->prefix_count > UINT32_MAX / sizeof(uint32_t)) {
        fail(c, BZON_E_LIMIT, "too many prefix items");
        return;
    }
    if (s->has_length && s->length < s->prefix_count) {
        fail(c, BZON_E_ALMANAC, "`length` (%llu) is less than the number of prefixItems (%zu)",
             (unsigned long long)s->length, s->prefix_count);
        return;
    }
    if (s->has_length && !s->items && s->length != s->prefix_count) {
        fail(c, BZON_E_ALMANAC, "with `items: false`, `length` (%llu) must equal the number of prefixItems (%zu)",
             (unsigned long long)s->length, s->prefix_count);
        return;
    }
    uint32_t count = (uint32_t)s->prefix_count;
    uint32_t list = reserve(c, (size_t)count * sizeof(uint32_t), 4);
    if (c->status != BZON_OK) return;
    AT(c, bzal_node, off)->count = count;
    AT(c, bzal_node, off)->list = list;

    for (uint32_t i = 0; i < count; i++) {
        size_t saved = c->path.len;
        path_raw(c, "/prefixItems");
        path_index(c, i);
        uint32_t child = build(c, s->prefix_items[i]);
        if (c->status != BZON_OK) return;
        AT(c, uint32_t, list)[i] = child;
        path_restore(c, saved);
    }
    if (s->items) {
        size_t saved = c->path.len;
        path_raw(c, "/items");
        uint32_t child = build(c, s->items);
        if (c->status != BZON_OK) return;
        AT(c, bzal_node, off)->items = child;
        path_restore(c, saved);
    }
}

static bool key_type_ok(bzon_type t) {
    return t == BZON_STRING || t == BZON_ENUM || (t >= BZON_U8 && t <= BZON_S64);
}

/* A map key is a string, an integer or an enum, by itself or through `$ref`, and never
 * nullable (SPEC §6.6). The path is at the keys schema. */
static void check_key_schema(ctx *c, const bzon_schema *k) {
    const char *first = NULL;
    for (size_t hops = 0; k; hops++) {
        if (k->nullable) {
            fail(c, BZON_E_ALMANAC, "map keys cannot be nullable");
            return;
        }
        if (k->type != BZON_REF) break;
        if (!first) first = k->ref;
        const bzon_schema *next = NULL;
        for (size_t i = 0; k->ref && i < c->desc->def_count; i++)
            if (strcmp(c->desc->defs[i].name, k->ref) == 0) next = c->desc->defs[i].schema;
        if (!next || hops > c->desc->def_count) return;   /* reported when the node is built or resolved */
        k = next;
    }
    if (!k) return;
    if (!key_type_ok(k->type)) {
        if (first)
            fail(c, BZON_E_ALMANAC, "map keys must be strings, integers or an enum, but \"%s\" is %s", first,
                 type_name(k->type));
        else
            fail(c, BZON_E_ALMANAC, "map keys must be strings, integers or an enum, not %s", type_name(k->type));
    } else if (k->has_length || k->max_length || k->compress) {
        fail(c, BZON_E_ALMANAC, "`length`, `max_length` and `compress` do not apply to map keys");
    }
}

/* The key schema goes in `list` (a string node if the description gives none) and the
 * values schema in `items`. */
static void build_map(ctx *c, uint32_t off, const bzon_schema *s) {
    static const bzon_schema string_key = { .type = BZON_STRING };
    if (!s->values) {
        fail(c, BZON_E_ALMANAC, "map needs `values`");
        return;
    }
    size_t saved = c->path.len;
    path_raw(c, "/keys");
    if (s->keys) check_key_schema(c, s->keys);
    uint32_t key = build(c, s->keys ? s->keys : &string_key);
    if (c->status != BZON_OK) return;
    AT(c, bzal_node, off)->list = key;
    path_restore(c, saved);
    path_raw(c, "/values");
    uint32_t child = build(c, s->values);
    if (c->status != BZON_OK) return;
    AT(c, bzal_node, off)->items = child;
    path_restore(c, saved);
}

static void build_enum(ctx *c, uint32_t off, const bzon_schema *s) {
    if (s->enum_count == 0 || !s->enum_values) {
        fail(c, BZON_E_ALMANAC, "enum needs at least one value");
        return;
    }
    if (s->enum_count > BZAL_MAX_ENUM) {
        fail(c, BZON_E_ALMANAC, "enum has %zu values (limit %u)", s->enum_count, BZAL_MAX_ENUM);
        return;
    }
    uint32_t count = (uint32_t)s->enum_count;
    uint32_t list = reserve(c, (size_t)count * sizeof(uint32_t), 4);
    if (c->status != BZON_OK) return;
    for (uint32_t i = 0; i < count; i++) {
        if (!s->enum_values[i]) {
            fail(c, BZON_E_ALMANAC, "enum value %u is NULL", i);
            return;
        }
        uint32_t str = put_str(c, s->enum_values[i]);
        if (c->status != BZON_OK) return;
        AT(c, uint32_t, list)[i] = str;
    }
    bzal_node *n = AT(c, bzal_node, off);
    n->count = count;
    n->list = list;
    n->size = count <= 256 ? 1 : 2;
    n->flags |= BZAL_F_INNER_FIXED;
    build_hash(c, off, sizeof(uint32_t), true);
}

static uint32_t build(ctx *c, const bzon_schema *s) {
    if (c->status != BZON_OK) return 0;
    if (!s) {
        fail(c, BZON_E_ALMANAC, "schema is NULL");
        return 0;
    }
    for (size_t i = 0; i < c->depth; i++) {
        if (c->stack[i] == s) {
            fail(c, BZON_E_ALMANAC, "schema contains itself through pointers; use a $ref for recursion");
            return 0;
        }
    }
    if (c->depth == BZAL_MAX_DEPTH) {
        fail(c, BZON_E_LIMIT, "schema nesting exceeds %u levels", BZAL_MAX_DEPTH);
        return 0;
    }
    if ((unsigned)s->type > (unsigned)BZON_MAP) {
        fail(c, BZON_E_ALMANAC, "unknown type %d", (int)s->type);
        return 0;
    }
    check_fields(c, s);
    if (c->status != BZON_OK) return 0;

    /* The root schema's description is the almanac's (stored in the block header). */
    bool is_root = c->root_top;
    c->root_top = false;
    c->stack[c->depth++] = s;

    uint32_t off = reserve(c, sizeof(bzal_node), 8);
    vec_push(c, &c->nodes, off);
    uint32_t description = is_root ? 0 : put_str(c, s->description);
    if (c->status != BZON_OK) return 0;

    bzal_node *n = AT(c, bzal_node, off);
    n->type = (uint8_t)s->type;
    n->flags = (uint8_t)((s->nullable ? BZAL_F_NULLABLE : 0) |
                         (s->has_length ? BZAL_F_HAS_LENGTH : 0) |
                         (s->compress ? BZAL_F_COMPRESS : 0));
    n->description = description;
    n->length = s->has_length ? s->length : 0;
    n->max_length = s->max_length;

    switch (s->type) {
    case BZON_OBJECT:
        build_object(c, off, s);
        break;
    case BZON_ARRAY:
        build_array(c, off, s);
        break;
    case BZON_ENUM:
        build_enum(c, off, s);
        break;
    case BZON_MAP:
        build_map(c, off, s);
        break;
    case BZON_STRING:
    case BZON_BLOB:
        if (s->has_length && !s->compress) {
            n->size = s->length;
            n->flags |= BZAL_F_INNER_FIXED;
        }
        break;
    case BZON_REF:
        if (!s->ref) {
            fail(c, BZON_E_ALMANAC, "$ref node has no target name");
        } else if (!desc_has_def(c, s->ref)) {
            fail(c, BZON_E_ALMANAC, "$ref \"#/$defs/%s\" does not match any entry in $defs", s->ref);
        } else {
            uint32_t name = put_str(c, s->ref);
            if (c->status == BZON_OK) AT(c, bzal_node, off)->ref_name = name;
        }
        break;
    default:   /* scalars */
        n->size = scalar_size(s->type);
        n->flags |= BZAL_F_INNER_FIXED;
        break;
    }

    c->depth--;
    return off;
}

/* ------------------------------------------------------------------------ */
/* Phase 2: resolve references                                               */
/* ------------------------------------------------------------------------ */

static uint32_t def_node_by_name(ctx *c, uint32_t name) {
    const char *s = (const char *)(c->buf + name);
    for (size_t i = 0; i < c->desc->def_count; i++)
        if (strcmp(c->desc->defs[i].name, s) == 0) return c->def_nodes.v[i];
    return 0;   /* unreachable: names were checked during build */
}

static void resolve_refs(ctx *c) {
    for (size_t i = 0; i < c->nodes.n && c->status == BZON_OK; i++) {
        bzal_node *n = AT(c, bzal_node, c->nodes.v[i]);
        bool nullable = (n->flags & BZAL_F_NULLABLE) != 0;
        if (n->type == BZON_REF) {
            uint32_t target = def_node_by_name(c, n->ref_name);
            size_t hops = 0;
            while (AT(c, bzal_node, target)->type == BZON_REF) {
                if (++hops > c->desc->def_count) {
                    path_restore(c, 0);
                    path_raw(c, "/$defs");
                    path_segment(c, (const char *)(c->buf + n->ref_name));
                    fail(c, BZON_E_ALMANAC, "$ref chain starting at \"%s\" loops without reaching a type",
                         (const char *)(c->buf + n->ref_name));
                    return;
                }
                nullable |= (AT(c, bzal_node, target)->flags & BZAL_F_NULLABLE) != 0;
                target = def_node_by_name(c, AT(c, bzal_node, target)->ref_name);
            }
            nullable |= (AT(c, bzal_node, target)->flags & BZAL_F_NULLABLE) != 0;
            n = AT(c, bzal_node, c->nodes.v[i]);
            n->items = target;
        }
        if (nullable) n->flags |= BZAL_F_EFF_NULLABLE;
    }
}

/* ------------------------------------------------------------------------ */
/* Phase 3: reject infinite types                                            */
/* ------------------------------------------------------------------------ */

/* Known exact element count of an array, or false if variable. */
static bool array_count(const bzal_node *n, uint64_t *out) {
    if (n->flags & BZAL_F_HAS_LENGTH) { *out = n->length; return true; }
    if (!n->items) { *out = n->count; return true; }
    return false;
}

/* The `*edge`-th "mandatory" child of a node: one that every value of the node must
 * contain (required, non-nullable). Returns 0 when there are no more. */
static uint32_t next_mandatory(ctx *c, uint32_t off, uint32_t *edge) {
    const bzal_node *n = AT(c, bzal_node, off);
    switch (n->type) {
    case BZON_REF:
        if (*edge == 0) {
            *edge = 1;
            if (!(n->flags & BZAL_F_EFF_NULLABLE)) return n->items;
        }
        return 0;
    case BZON_OBJECT:
        while (*edge < n->count) {
            const bzal_prop *p = AT(c, bzal_prop, n->list + *edge * (uint32_t)sizeof(bzal_prop));
            (*edge)++;
            if (p->required && !(AT(c, bzal_node, p->node)->flags & BZAL_F_NULLABLE)) return p->node;
        }
        return 0;
    case BZON_ARRAY: {
        uint64_t count;
        if (!array_count(n, &count)) return 0;
        uint64_t prefix = count < n->count ? count : n->count;
        while (*edge < prefix) {
            uint32_t child = AT(c, uint32_t, n->list)[*edge];
            (*edge)++;
            if (!(AT(c, bzal_node, child)->flags & BZAL_F_NULLABLE)) return child;
        }
        if (*edge == n->count) {
            (*edge)++;
            if (count > n->count && n->items && !(AT(c, bzal_node, n->items)->flags & BZAL_F_NULLABLE))
                return n->items;
        }
        return 0;
    }
    default:
        return 0;
    }
}

static void check_cycles(ctx *c) {
    u32vec stack = { 0 };   /* pairs: node offset, next edge index */
    for (size_t i = 0; i < c->nodes.n && c->status == BZON_OK; i++) {
        uint32_t start = c->nodes.v[i];
        if (AT(c, bzal_node, start)->scratch != SCR_WHITE) continue;
        AT(c, bzal_node, start)->scratch = SCR_GRAY;
        vec_push(c, &stack, start);
        vec_push(c, &stack, 0);
        while (stack.n && c->status == BZON_OK) {
            uint32_t node = stack.v[stack.n - 2];
            uint32_t edge = stack.v[stack.n - 1];
            uint32_t child = next_mandatory(c, node, &edge);
            stack.v[stack.n - 1] = edge;
            if (!child) {
                AT(c, bzal_node, node)->scratch = SCR_BLACK;
                stack.n -= 2;
                continue;
            }
            uint16_t color = AT(c, bzal_node, child)->scratch;
            if (color == SCR_GRAY) {
                /* Pointer cycles are rejected while building, so the cycle must pass
                 * through a $ref. Name it. */
                const char *name = "?";
                for (size_t k = stack.n; k >= 2; k -= 2) {
                    const bzal_node *r = AT(c, bzal_node, stack.v[k - 2]);
                    if (r->type == BZON_REF) { name = (const char *)(c->buf + r->ref_name); break; }
                }
                path_restore(c, 0);
                path_raw(c, "/$defs");
                path_segment(c, name);
                fail(c, BZON_E_ALMANAC,
                     "\"%s\" contains itself through required, non-nullable fields, so a value "
                     "could never end; make one link optional, nullable or a variable-length array", name);
            } else if (color == SCR_WHITE) {
                AT(c, bzal_node, child)->scratch = SCR_GRAY;
                vec_push(c, &stack, child);
                vec_push(c, &stack, 0);
            }
        }
    }
    vec_free(c, &stack);
}

/* ------------------------------------------------------------------------ */
/* Phase 4: fixed sizes and packing                                          */
/* ------------------------------------------------------------------------ */

static void compute_inner(ctx *c, uint32_t off, unsigned depth);

/* SPEC §4.3 fixed-size: constant size and not nullable. Only recurses for non-nullable
 * children, i.e. along mandatory edges, which phase 3 proved acyclic. */
static bool child_fixed(ctx *c, uint32_t off, unsigned depth) {
    if (AT(c, bzal_node, off)->flags & BZAL_F_EFF_NULLABLE) return false;
    compute_inner(c, off, depth + 1);
    return (AT(c, bzal_node, off)->flags & BZAL_F_INNER_FIXED) != 0;
}

static void compute_inner(ctx *c, uint32_t off, unsigned depth) {
    if (c->status != BZON_OK) return;
    bzal_node *n = AT(c, bzal_node, off);
    if (n->scratch == SCR_SIZED) return;
    if (n->scratch == SCR_SIZING) {
        fail(c, BZON_E_ALMANAC, "internal error: cycle in fixed-size computation");
        return;
    }
    if (depth > BZAL_MAX_SIZE_DEPTH) {
        fail(c, BZON_E_LIMIT, "schema nesting exceeds %u levels", BZAL_MAX_SIZE_DEPTH);
        return;
    }
    n->scratch = SCR_SIZING;

    if (n->type == BZON_REF) {
        uint32_t target = n->items;
        compute_inner(c, target, depth + 1);
        const bzal_node *t = AT(c, bzal_node, target);
        n = AT(c, bzal_node, off);
        if (t->flags & BZAL_F_INNER_FIXED) {
            n->flags |= BZAL_F_INNER_FIXED;
            n->size = t->size;
        }
    } else if (n->type == BZON_ARRAY) {
        uint64_t count;
        if (array_count(n, &count)) {
            uint32_t prefix = n->count, list = n->list, items = n->items;
            uint64_t total = 0;
            bool fixed = true;
            for (uint32_t i = 0; i < prefix && fixed; i++) {
                uint32_t child = AT(c, uint32_t, list)[i];
                fixed = child_fixed(c, child, depth);
                if (fixed) total += AT(c, bzal_node, child)->size;   /* sum of ≤ 2^32 u64s... */
                if (fixed && total < AT(c, bzal_node, child)->size) {
                    fail(c, BZON_E_ALMANAC, "fixed size of array overflows");
                    return;
                }
            }
            if (fixed && count > prefix) {
                fixed = child_fixed(c, items, depth);
                if (fixed) {
                    uint64_t each = AT(c, bzal_node, items)->size, extra = count - prefix;
                    if (each && extra > (UINT64_MAX - total) / each) {
                        fail(c, BZON_E_ALMANAC, "fixed size of array overflows");
                        return;
                    }
                    total += each * extra;
                }
            }
            if (c->status != BZON_OK) return;
            n = AT(c, bzal_node, off);
            if (fixed) {
                n->flags |= BZAL_F_INNER_FIXED;
                n->size = total;
            }
        }
    }
    /* Scalars, enums and fixed-length strings/blobs were set while building. */
    AT(c, bzal_node, off)->scratch = SCR_SIZED;
}

static void compute_sizes(ctx *c) {
    for (size_t i = 0; i < c->nodes.n; i++) compute_inner(c, c->nodes.v[i], 0);
    for (size_t i = 0; i < c->nodes.n && c->status == BZON_OK; i++) {
        uint32_t off = c->nodes.v[i];
        const bzal_node *n = AT(c, bzal_node, off);
        if (n->type == BZON_MAP) {   /* fixed-size values need no offset table (SPEC §6.6) */
            if (child_fixed(c, n->items, 0)) AT(c, bzal_node, off)->flags |= BZAL_F_PACKED;
            continue;
        }
        if (n->type != BZON_ARRAY) continue;
        bool packed = true;
        for (uint32_t k = 0; k < n->count && packed; k++)
            packed = child_fixed(c, AT(c, uint32_t, n->list)[k], 0);
        if (packed && n->items) packed = child_fixed(c, n->items, 0);
        if (packed) AT(c, bzal_node, off)->flags |= BZAL_F_PACKED;
    }
}

/* ------------------------------------------------------------------------ */
/* Phase 5: fingerprint                                                      */
/* ------------------------------------------------------------------------ */

/* The CRC-32 of a canonical byte string (SPEC §4.8), fed piece by piece. The type codes
 * and flag bits are part of the container format: they are the values of bzon_type and
 * of the first three BZAL_F_* flags, so neither may be renumbered. */
_Static_assert(BZON_BOOL == 0 && BZON_U8 == 1 && BZON_S8 == 2 && BZON_U16 == 3 && BZON_S16 == 4 &&
               BZON_U32 == 5 && BZON_S32 == 6 && BZON_U64 == 7 && BZON_S64 == 8 && BZON_F16 == 9 &&
               BZON_F32 == 10 && BZON_F64 == 11 && BZON_ENUM == 12 && BZON_STRING == 13 &&
               BZON_BLOB == 14 && BZON_ARRAY == 15 && BZON_OBJECT == 16 && BZON_REF == 17 &&
               BZON_MAP == 18,
               "SPEC 4.8 type codes");
_Static_assert(BZAL_F_NULLABLE == 1 && BZAL_F_HAS_LENGTH == 2 && BZAL_F_COMPRESS == 4,
               "SPEC 4.8 flag bits");

static uint32_t fp_int(uint32_t crc, uint64_t v, unsigned n) {
    uint8_t b[8];
    bzon_put_le(b, v, n);
    return bzon_crc32(crc, b, n);
}

static uint32_t fp_str(ctx *c, uint32_t crc, uint32_t off) {
    uint32_t n = str_len(c, off);
    return bzon_crc32(fp_int(crc, n, 4), c->buf + off, n);
}

static uint32_t fp_node(ctx *c, uint32_t crc, uint32_t off) {
    const bzal_node *n = AT(c, bzal_node, off);   /* the block no longer moves */
    uint8_t flags = n->flags & (BZAL_F_NULLABLE | BZAL_F_HAS_LENGTH | BZAL_F_COMPRESS);
    crc = fp_int(crc, n->type, 1);
    crc = fp_int(crc, flags, 1);
    if (flags & BZAL_F_HAS_LENGTH) crc = fp_int(crc, n->length, 8);
    switch (n->type) {
    case BZON_OBJECT: {
        const bzal_prop *p = AT(c, bzal_prop, n->list);
        crc = fp_int(crc, n->count, 4);
        for (uint32_t i = 0; i < n->count; i++) crc = fp_node(c, fp_str(c, crc, p[i].name), p[i].node);
        break;
    }
    case BZON_ARRAY: {
        const uint32_t *items = AT(c, uint32_t, n->list);
        crc = fp_int(crc, n->count, 4);
        for (uint32_t i = 0; i < n->count; i++) crc = fp_node(c, crc, items[i]);
        crc = fp_int(crc, n->items ? 1 : 0, 1);
        if (n->items) crc = fp_node(c, crc, n->items);
        break;
    }
    case BZON_ENUM: {
        const uint32_t *vals = AT(c, uint32_t, n->list);
        crc = fp_int(crc, n->count, 4);
        for (uint32_t i = 0; i < n->count; i++) crc = fp_str(c, crc, vals[i]);
        break;
    }
    case BZON_REF: {
        /* By position, so renaming a definition changes nothing. */
        const char *name = (const char *)(c->buf + n->ref_name);
        uint32_t i = 0;
        while (strcmp(c->desc->defs[i].name, name) != 0) i++;   /* checked during build */
        crc = fp_int(crc, i, 4);
        break;
    }
    case BZON_MAP: {
        /* The key type as it resolves: a `$ref` there is only a way to write it. */
        const bzal_node *k = AT(c, bzal_node, n->list);
        if (k->type == BZON_REF) k = AT(c, bzal_node, k->items);
        crc = fp_int(crc, k->type, 1);
        if (k->type == BZON_ENUM) {
            const uint32_t *vals = AT(c, uint32_t, k->list);
            crc = fp_int(crc, k->count, 4);
            for (uint32_t i = 0; i < k->count; i++) crc = fp_str(c, crc, vals[i]);
        }
        crc = fp_node(c, crc, n->items);
        break;
    }
    default:
        break;
    }
    return crc;
}

static uint32_t fingerprint(ctx *c, uint32_t root) {
    uint32_t crc = fp_node(c, 0, root);
    crc = fp_int(crc, c->def_nodes.n, 4);
    for (size_t i = 0; i < c->def_nodes.n; i++) crc = fp_node(c, crc, c->def_nodes.v[i]);
    return crc;
}

/* ------------------------------------------------------------------------ */
/* Public entry points                                                       */
/* ------------------------------------------------------------------------ */

static void ctx_free_temps(ctx *c) {
    vec_free(c, &c->nodes);
    vec_free(c, &c->key_props);
    vec_free(c, &c->key_objs);
    vec_free(c, &c->def_nodes);
}

static void check_defs(ctx *c) {
    const bzon_almanac_desc *d = c->desc;
    if (d->def_count && !d->defs) {
        fail(c, BZON_E_ALMANAC, "def_count is %zu but defs is NULL", d->def_count);
        return;
    }
    for (size_t i = 0; i < d->def_count; i++) {
        path_restore(c, 0);
        path_raw(c, "/$defs");
        if (!d->defs[i].name) {
            fail(c, BZON_E_ALMANAC, "$defs entry %zu has no name", i);
            return;
        }
        path_segment(c, d->defs[i].name);
        for (size_t k = 0; k < i; k++) {
            if (strcmp(d->defs[k].name, d->defs[i].name) == 0) {
                fail(c, BZON_E_ALMANAC, "duplicate $defs name \"%s\"", d->defs[i].name);
                return;
            }
        }
    }
    path_restore(c, 0);
}

bzon_status bzon_almanac_compile(const bzon_almanac_desc *desc, const bzon_allocator *alloc,
                                 bzon_almanac **out, bzon_error *err) {
    if (err) memset(err, 0, sizeof *err);
    if (!out) {
        bzon_set_error(err, BZON_E_ARG, NULL, "`out` is NULL");
        return BZON_E_ARG;
    }
    *out = NULL;
    if (!desc || !desc->root) {
        bzon_set_error(err, BZON_E_ARG, NULL, desc ? "almanac has no root schema" : "`desc` is NULL");
        return BZON_E_ARG;
    }
    const bzon_allocator *al = bzon_allocator_or_default(alloc);
    if (!al) {
        bzon_set_error(err, BZON_E_ARG, NULL, "allocator must set alloc, realloc and free");
        return BZON_E_ARG;
    }

    ctx c;
    memset(&c, 0, sizeof c);
    c.al = al;
    c.desc = desc;
    c.err = err;

    check_defs(&c);

    /* The almanac description and the root schema's description are the same thing
     * (in JSON both are the top-level "description"), so only one may be given. */
    const char *alm_desc = desc->description ? desc->description : desc->root->description;
    if (desc->description && desc->root->description &&
        strcmp(desc->description, desc->root->description) != 0) {
        path_raw(&c, "/description");
        fail(&c, BZON_E_ALMANAC, "the almanac and its root schema have different descriptions; "
                                 "set only one");
        path_restore(&c, 0);
    }

    /* Header, then the root tree, then each $defs tree (SPEC §4.5 order). */
    reserve(&c, sizeof(bzal_block), 8);
    if (c.status == BZON_OK && alm_desc) path_raw(&c, "/description");
    uint32_t description = put_str(&c, alm_desc);
    path_restore(&c, 0);
    if (c.status == BZON_OK && desc->id_string) path_raw(&c, "/$id");
    uint32_t id_string = put_str(&c, desc->id_string);
    path_restore(&c, 0);
    c.root_top = true;
    uint32_t root = build(&c, desc->root);

    uint32_t defs = reserve(&c, desc->def_count * sizeof(bzal_def), 4);
    for (size_t i = 0; i < desc->def_count && c.status == BZON_OK; i++) {
        path_restore(&c, 0);
        path_raw(&c, "/$defs");
        path_segment(&c, desc->defs[i].name);
        uint32_t name = put_str(&c, desc->defs[i].name);
        uint32_t node = build(&c, desc->defs[i].schema);
        vec_push(&c, &c.def_nodes, node);
        if (c.status != BZON_OK) break;
        AT(&c, bzal_def, defs + i * sizeof(bzal_def))->name = name;
        AT(&c, bzal_def, defs + i * sizeof(bzal_def))->node = node;
    }
    path_restore(&c, 0);

    /* Key identifier table and node list. */
    uint32_t key_count = (uint32_t)c.key_props.n;
    uint32_t keys = reserve(&c, ((size_t)key_count + 1) * sizeof(bzal_key), 4);
    for (uint32_t i = 0; i < key_count && c.status == BZON_OK; i++) {
        bzal_key *k = AT(&c, bzal_key, keys + (i + 1) * sizeof(bzal_key));
        k->object = c.key_objs.v[i];
        k->prop = c.key_props.v[i];
    }
    uint32_t node_count = (uint32_t)c.nodes.n;
    uint32_t nodes = reserve(&c, (size_t)node_count * sizeof(uint32_t), 4);
    if (c.status == BZON_OK && node_count)
        memcpy(c.buf + nodes, c.nodes.v, (size_t)node_count * sizeof(uint32_t));

    if (c.status == BZON_OK) resolve_refs(&c);
    if (c.status == BZON_OK) check_cycles(&c);
    if (c.status == BZON_OK) compute_sizes(&c);

    if (c.status == BZON_OK) {
        for (size_t i = 0; i < c.nodes.n; i++) AT(&c, bzal_node, c.nodes.v[i])->scratch = 0;

        bzal_block *h = AT(&c, bzal_block, 0);
        h->size = (uint32_t)c.size;
        h->layout_version = BZON_ALMANAC_LAYOUT_VERSION;
        h->almanac_id = desc->id_string
            ? bzon_almanac_id_from_string(desc->id_string, strlen(desc->id_string))
            : desc->id;
        h->root = root;
        h->description = description;
        h->id_string = id_string;
        h->def_count = (uint32_t)desc->def_count;
        h->defs = defs;
        h->key_count = key_count;
        h->keys = keys;
        h->node_count = node_count;
        h->nodes = nodes;
        h->fingerprint = fingerprint(&c, root);
        h->id_width = key_count <= 255 ? 1 : 2;

        /* Trim the block to its exact size; keep the larger buffer if that fails. */
        if (c.cap > c.size) {
            uint8_t *p = (uint8_t *)al->realloc(al->ctx, c.buf, c.cap, c.size);
            if (p) { c.buf = p; c.cap = c.size; }
        }
    }

    bzon_almanac *a = NULL;
    if (c.status == BZON_OK) {
        a = (bzon_almanac *)al->alloc(al->ctx, sizeof *a);
        if (!a) fail(&c, BZON_E_NOMEM, "out of memory compiling almanac");
    }
    ctx_free_temps(&c);
    if (c.status != BZON_OK) {
        if (c.buf) al->free(al->ctx, c.buf, c.cap);
        return c.status;
    }
    a->block = c.buf;
    a->block_size = c.size;
    a->block_capacity = c.cap;
    a->alloc = *al;
    a->owns_block = true;
    *out = a;
    return BZON_OK;
}

void bzon_almanac_free(bzon_almanac *a) {
    if (!a) return;
    bzon_allocator al = a->alloc;
    if (a->owns_block) al.free(al.ctx, (void *)(uintptr_t)a->block, a->block_capacity);
    al.free(al.ctx, a, sizeof *a);
}

uint16_t bzon_almanac_id(const bzon_almanac *a) {
    return bzal_header(a)->almanac_id;
}

uint32_t bzon_almanac_fingerprint(const bzon_almanac *a) {
    return bzal_header(a)->fingerprint;
}

unsigned bzon_almanac_id_width(const bzon_almanac *a) {
    return bzal_header(a)->id_width;
}

unsigned bzon_almanac_key_count(const bzon_almanac *a) {
    return bzal_header(a)->key_count;
}
