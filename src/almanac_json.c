/*
 * JSON form of an almanac (SPEC §4) <-> compiled almanac.
 *
 * from_json turns the JSON tree into a bzon_almanac_desc (in an arena) and compiles it,
 * so every semantic rule lives in one place (almanac.c). This file only checks what the
 * C structs cannot express: keyword value types, `$ref` syntax, where `$defs` and `$id`
 * may appear, and strings that contain NUL.
 */
#include "almanac.h"
#include "json.h"

#include <stdarg.h>
#include <stdio.h>

#define SCHEMA_URL "https://patr1k.github.io/bzon/almanac/v0/schema.json"

/* Compiler schema nesting limit is 256; each level is at most two JSON levels. */
#define ALMANAC_JSON_MAX_DEPTH 600u

static const char *const k_type_names[] = {
    "bool", "u8", "s8", "u16", "s16", "u32", "s32", "u64", "s64", "f16", "f32", "f64",
    "enum", "string", "blob", "array", "object", NULL /* $ref is not a `type` */, "map"
};
#define TYPE_NAME_COUNT (sizeof k_type_names / sizeof k_type_names[0])

/* ------------------------------------------------------------------------ */
/* JSON -> description                                                       */
/* ------------------------------------------------------------------------ */

typedef struct conv {
    bzon_arena  ar;
    bzon_error *err;
    bzon_status status;
    bzon_path   path;
} conv;

BZON_PRINTF(3, 4)
static void cfail(conv *c, const json_val *at, const char *fmt, ...) {
    if (c->status != BZON_OK) return;
    c->status = BZON_E_ALMANAC;
    if (!c->err) return;
    char msg[sizeof c->err->message];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    bzon_set_error(c->err, BZON_E_ALMANAC, c->path.s, "%s", msg);
    c->err->offset = at ? at->offset : 0;
}

static void cnomem(conv *c) {
    if (c->status != BZON_OK) return;
    c->status = BZON_E_NOMEM;
    bzon_set_error(c->err, BZON_E_NOMEM, NULL, "out of memory reading almanac");
}

static void *calloc_ar(conv *c, size_t n, size_t size) {
    if (n && size > SIZE_MAX / n) { cnomem(c); return NULL; }
    void *p = bzon_arena_alloc(&c->ar, n * size);
    if (!p) { cnomem(c); return NULL; }
    memset(p, 0, n * size);
    return p;
}

/* A JSON string used as a C string must not contain NUL. */
static const char *cstring(conv *c, const json_val *v, const char *what) {
    if (v->kind != JSON_STRING) { cfail(c, v, "%s must be a string", what); return NULL; }
    if (strlen(v->u.str.s) != v->u.str.len) { cfail(c, v, "%s must not contain U+0000", what); return NULL; }
    return v->u.str.s;
}

static bool get_bool(conv *c, const json_val *v, const char *kw) {
    if (v->kind == JSON_TRUE) return true;
    if (v->kind != JSON_FALSE) cfail(c, v, "`%s` must be true or false", kw);
    return false;
}

static uint64_t get_length(conv *c, const json_val *v, const char *kw) {
    uint64_t x = 0;
    if (!bzj_to_u64(v, &x)) cfail(c, v, "`%s` must be a non-negative integer (at most 2^64-1)", kw);
    return x;
}

enum { KW_TYPE, KW_ENUM, KW_REF, KW_NULLABLE, KW_REQUIRED, KW_LENGTH, KW_MAX_LENGTH, KW_COMPRESS,
       KW_PROPERTIES, KW_ITEMS, KW_PREFIX_ITEMS, KW_VALUES, KW_KEYS, KW_DESCRIPTION, KW_DEFS, KW_ID,
       KW_COUNT };

static const char *const k_keywords[KW_COUNT] = {
    "type", "enum", "$ref", "nullable", "required", "length", "max_length", "compress",
    "properties", "items", "prefixItems", "values", "keys", "description", "$defs", "$id"
};

static bzon_schema *conv_schema(conv *c, const json_val *v, bool top, bool *required);

/* Convert child `v` at path suffix `key` (+ optional index or name segment). */
static const bzon_schema *conv_child(conv *c, const json_val *v, const char *key, const char *seg,
                                     size_t index, bool use_index, bool *required) {
    size_t saved = c->path.len;
    bzon_path_raw(&c->path, key);
    if (seg) bzon_path_segment(&c->path, seg);
    if (use_index) bzon_path_index(&c->path, index);
    const bzon_schema *s = conv_schema(c, v, false, required);
    if (c->status == BZON_OK) bzon_path_restore(&c->path, saved);
    return s;
}

static void conv_properties(conv *c, bzon_schema *s, const json_val *v) {
    if (v->kind != JSON_OBJECT) {
        bzon_path_raw(&c->path, "/properties");
        cfail(c, v, "`properties` must be an object");
        return;
    }
    size_t n = v->u.obj.count;
    bzon_property *props = (bzon_property *)calloc_ar(c, n, sizeof *props);
    if (!props) return;
    for (size_t i = 0; i < n && c->status == BZON_OK; i++) {
        const json_member *m = &v->u.obj.members[i];
        props[i].name = m->key;
        if (strlen(m->key) != m->key_len) {
            bzon_path_raw(&c->path, "/properties");
            bzon_path_segment(&c->path, m->key);
            cfail(c, m->val, "property names must not contain U+0000");
            return;
        }
        bool req = false;
        props[i].schema = conv_child(c, m->val, "/properties", m->key, 0, false, &req);
        props[i].required = req;
    }
    s->properties = props;
    s->property_count = n;
}

static void conv_prefix_items(conv *c, bzon_schema *s, const json_val *v) {
    if (v->kind != JSON_ARRAY) {
        bzon_path_raw(&c->path, "/prefixItems");
        cfail(c, v, "`prefixItems` must be an array of schemas");
        return;
    }
    size_t n = v->u.arr.count;
    const bzon_schema **items = (const bzon_schema **)calloc_ar(c, n, sizeof *items);
    if (!items) return;
    for (size_t i = 0; i < n && c->status == BZON_OK; i++)
        items[i] = conv_child(c, v->u.arr.items[i], "/prefixItems", NULL, i, true, NULL);
    s->prefix_items = items;
    s->prefix_count = n;
}

static void conv_enum(conv *c, bzon_schema *s, const json_val *v) {
    if (v->kind != JSON_ARRAY) {
        bzon_path_raw(&c->path, "/enum");
        cfail(c, v, "`enum` must be an array of strings");
        return;
    }
    size_t n = v->u.arr.count;
    const char **vals = (const char **)calloc_ar(c, n, sizeof *vals);
    if (!vals) return;
    for (size_t i = 0; i < n && c->status == BZON_OK; i++) {
        size_t saved = c->path.len;
        bzon_path_raw(&c->path, "/enum");
        bzon_path_index(&c->path, i);
        vals[i] = cstring(c, v->u.arr.items[i], "enum values");
        if (c->status == BZON_OK) bzon_path_restore(&c->path, saved);
    }
    s->enum_values = vals;
    s->enum_count = n;
}

/* "#/$defs/<name>", with <name> a JSON pointer segment (~0 and ~1 escapes). */
static const char *conv_ref(conv *c, const json_val *v) {
    const char *r = cstring(c, v, "`$ref`");
    if (!r) return NULL;
    static const char prefix[] = "#/$defs/";
    size_t plen = sizeof prefix - 1, len = strlen(r);
    if (len <= plen || memcmp(r, prefix, plen) != 0) {
        cfail(c, v, "`$ref` must have the form \"#/$defs/<name>\"");
        return NULL;
    }
    char *name = (char *)calloc_ar(c, len - plen + 1, 1);
    if (!name) return NULL;
    size_t n = 0;
    for (const char *p = r + plen; *p; p++) {
        char ch = *p;
        if (ch == '/') {
            cfail(c, v, "`$ref` must have the form \"#/$defs/<name>\" (write '/' in a name as ~1)");
            return NULL;
        }
        if (ch == '~') {
            if (p[1] == '0') ch = '~';
            else if (p[1] == '1') ch = '/';
            else { cfail(c, v, "`$ref` has an invalid '~' escape (use ~0 or ~1)"); return NULL; }
            p++;
        }
        name[n++] = ch;
    }
    name[n] = '\0';
    return name;
}

static bzon_schema *conv_schema(conv *c, const json_val *v, bool top, bool *required) {
    if (c->status != BZON_OK) return NULL;
    if (v->kind != JSON_OBJECT) {
        cfail(c, v, v->kind == JSON_FALSE || v->kind == JSON_TRUE
                    ? "a schema must be an object here (only `items` accepts false)"
                    : "a schema must be an object");
        return NULL;
    }
    const json_val *kw[KW_COUNT] = { 0 };
    for (size_t i = 0; i < v->u.obj.count; i++) {
        const json_member *m = &v->u.obj.members[i];
        for (int k = 0; k < KW_COUNT; k++) {
            if (strcmp(m->key, k_keywords[k]) != 0 || strlen(k_keywords[k]) != m->key_len) continue;
            if (kw[k]) {
                bzon_path_segment(&c->path, m->key);
                cfail(c, m->val, "duplicate keyword `%s`", m->key);
                return NULL;
            }
            kw[k] = m->val;
        }
        /* Anything else is ignored (SPEC §4.2), e.g. JSON Schema validation keywords. */
    }
    if (!top) {
        static const int top_only[] = { KW_DEFS, KW_ID };
        for (size_t i = 0; i < 2; i++) {
            if (kw[top_only[i]]) {
                bzon_path_segment(&c->path, k_keywords[top_only[i]]);
                cfail(c, kw[top_only[i]], "`%s` is only allowed at the top level of the almanac",
                      k_keywords[top_only[i]]);
                return NULL;
            }
        }
    }

    bzon_schema *s = (bzon_schema *)calloc_ar(c, 1, sizeof *s);
    if (!s) return NULL;

    /* Which kind of node is this? */
    if (kw[KW_REF]) {
        if (kw[KW_TYPE] || kw[KW_ENUM]) {
            const char *k = kw[KW_TYPE] ? "type" : "enum";
            bzon_path_segment(&c->path, k);
            cfail(c, kw[KW_TYPE] ? kw[KW_TYPE] : kw[KW_ENUM],
                  "`%s` cannot be combined with `$ref`: the node takes the referenced schema", k);
            return NULL;
        }
        s->type = BZON_REF;
        size_t saved = c->path.len;
        bzon_path_raw(&c->path, "/$ref");
        s->ref = conv_ref(c, kw[KW_REF]);
        if (c->status != BZON_OK) return NULL;
        bzon_path_restore(&c->path, saved);
    } else if (kw[KW_TYPE]) {
        size_t saved = c->path.len;
        bzon_path_raw(&c->path, "/type");
        const char *t = cstring(c, kw[KW_TYPE], "`type`");
        if (!t) return NULL;
        size_t i = 0;
        while (i < TYPE_NAME_COUNT && (!k_type_names[i] || strcmp(t, k_type_names[i]) != 0)) i++;
        if (i == TYPE_NAME_COUNT) { cfail(c, kw[KW_TYPE], "unknown type \"%s\"", t); return NULL; }
        s->type = (bzon_type)i;
        if (kw[KW_ENUM] && s->type != BZON_ENUM) {
            cfail(c, kw[KW_TYPE], "`enum` makes this node an enum, so `type` must be \"enum\" or be omitted");
            return NULL;
        }
        bzon_path_restore(&c->path, saved);
    } else if (kw[KW_ENUM]) {
        s->type = BZON_ENUM;
    } else {
        cfail(c, v, "schema needs `type`, `enum` or `$ref`");
        return NULL;
    }

    if (kw[KW_ENUM]) conv_enum(c, s, kw[KW_ENUM]);

    /* Simple keywords. Each is reported at its own path. */
    for (int k = KW_NULLABLE; k <= KW_DESCRIPTION && c->status == BZON_OK; k++) {
        const json_val *x = kw[k];
        if (!x || k == KW_PROPERTIES || k == KW_ITEMS || k == KW_PREFIX_ITEMS || k == KW_VALUES ||
            k == KW_KEYS)
            continue;
        size_t saved = c->path.len;
        bzon_path_segment(&c->path, k_keywords[k]);
        switch (k) {
        case KW_NULLABLE:   s->nullable = get_bool(c, x, "nullable"); break;
        case KW_REQUIRED: {
            bool r = get_bool(c, x, "required");     /* meaningful only on properties */
            if (required) *required = r;
            break;
        }
        case KW_LENGTH:     s->length = get_length(c, x, "length"); s->has_length = true; break;
        case KW_MAX_LENGTH: s->max_length = get_length(c, x, "max_length"); break;
        case KW_COMPRESS:   s->compress = get_bool(c, x, "compress"); break;
        case KW_DESCRIPTION: {
            const char *d = cstring(c, x, "`description`");
            if (!top) s->description = d;            /* top level: the almanac's (caller) */
            break;
        }
        default: break;
        }
        if (c->status == BZON_OK) bzon_path_restore(&c->path, saved);
    }
    if (c->status != BZON_OK) return NULL;

    if (kw[KW_PROPERTIES]) conv_properties(c, s, kw[KW_PROPERTIES]);
    if (kw[KW_PREFIX_ITEMS] && c->status == BZON_OK) conv_prefix_items(c, s, kw[KW_PREFIX_ITEMS]);
    if (kw[KW_ITEMS] && c->status == BZON_OK) {
        const json_val *it = kw[KW_ITEMS];
        if (it->kind == JSON_FALSE) {
            s->items = NULL;                          /* explicit `items: false` */
        } else if (it->kind == JSON_TRUE) {
            bzon_path_raw(&c->path, "/items");
            cfail(c, it, "`items: true` is not supported; give a schema, or false");
        } else {
            s->items = conv_child(c, it, "/items", NULL, 0, false, NULL);
        }
    }
    /* On other nodes `values` and `keys` are unknown keywords, ignored like any other:
     * almanacs written before maps existed may carry them. */
    if (kw[KW_VALUES] && s->type == BZON_MAP && c->status == BZON_OK)
        s->values = conv_child(c, kw[KW_VALUES], "/values", NULL, 0, false, NULL);
    if (kw[KW_KEYS] && s->type == BZON_MAP && c->status == BZON_OK)
        s->keys = conv_child(c, kw[KW_KEYS], "/keys", NULL, 0, false, NULL);
    return c->status == BZON_OK ? s : NULL;
}

static void conv_almanac(conv *c, const json_val *root, bzon_almanac_desc *d) {
    if (root->kind != JSON_OBJECT) { cfail(c, root, "an almanac must be a JSON object"); return; }

    const json_member *id = bzj_find(root, "$id");
    if (!id) { cfail(c, root, "almanac needs an `$id` (an integer 0-65535 or a string)"); return; }
    bzon_path_raw(&c->path, "/$id");
    uint64_t n;
    if (id->val->kind == JSON_STRING) {
        d->id_string = cstring(c, id->val, "`$id`");
    } else if (bzj_to_u64(id->val, &n) && n <= 0xFFFF) {
        d->id = (uint16_t)n;
    } else {
        cfail(c, id->val, "`$id` must be an integer 0-65535 or a string");
    }
    if (c->status != BZON_OK) return;
    bzon_path_restore(&c->path, 0);

    const json_member *desc = bzj_find(root, "description");
    if (desc) {
        bzon_path_raw(&c->path, "/description");
        d->description = cstring(c, desc->val, "`description`");
        if (c->status != BZON_OK) return;
        bzon_path_restore(&c->path, 0);
    }

    const json_member *defs = bzj_find(root, "$defs");
    if (defs) {
        const json_val *dv = defs->val;
        if (dv->kind != JSON_OBJECT) {
            bzon_path_raw(&c->path, "/$defs");
            cfail(c, dv, "`$defs` must be an object mapping names to schemas");
            return;
        }
        bzon_def *list = (bzon_def *)calloc_ar(c, dv->u.obj.count, sizeof *list);
        if (!list) return;
        for (size_t i = 0; i < dv->u.obj.count && c->status == BZON_OK; i++) {
            const json_member *m = &dv->u.obj.members[i];
            if (strlen(m->key) != m->key_len) {
                bzon_path_raw(&c->path, "/$defs");
                bzon_path_segment(&c->path, m->key);
                cfail(c, m->val, "`$defs` names must not contain U+0000");
                return;
            }
            list[i].name = m->key;
            list[i].schema = conv_child(c, m->val, "/$defs", m->key, 0, false, NULL);
        }
        d->defs = list;
        d->def_count = dv->u.obj.count;
    }
    if (c->status == BZON_OK) d->root = conv_schema(c, root, true, NULL);
}

bzon_status bzon_almanac_from_json(const char *json, size_t len, const bzon_allocator *alloc,
                                   bzon_almanac **out, bzon_error *err) {
    if (err) memset(err, 0, sizeof *err);
    if (!out) {
        bzon_set_error(err, BZON_E_ARG, NULL, "`out` is NULL");
        return BZON_E_ARG;
    }
    *out = NULL;
    if (!json && len) {
        bzon_set_error(err, BZON_E_ARG, NULL, "`json` is NULL");
        return BZON_E_ARG;
    }
    const bzon_allocator *al = bzon_allocator_or_default(alloc);
    if (!al) {
        bzon_set_error(err, BZON_E_ARG, NULL, "allocator must set alloc, realloc and free");
        return BZON_E_ARG;
    }

    json_doc doc;
    bzon_status st = bzj_parse(json ? json : "", len, al, ALMANAC_JSON_MAX_DEPTH, &doc, err);
    if (st != BZON_OK) return st;

    conv c;
    memset(&c, 0, sizeof c);
    bzon_arena_init(&c.ar, al);
    c.err = err;

    bzon_almanac_desc d;
    memset(&d, 0, sizeof d);
    conv_almanac(&c, doc.root, &d);
    st = c.status;
    if (st == BZON_OK) {
        st = bzon_almanac_compile(&d, al, out, err);
        if (st != BZON_OK && err && st != BZON_E_NOMEM) {
            /* Compiler paths mirror the JSON structure: find the offending value. */
            bool complete;
            const json_val *at = bzj_pointer(doc.root, err->path, &complete);
            err->offset = at ? at->offset : 0;
        }
    }
    if (st != BZON_OK && st != BZON_E_NOMEM) bzj_error_position(err, json, len);
    bzon_arena_free(&c.ar);
    bzj_doc_free(&doc);
    return st;
}

/* ------------------------------------------------------------------------ */
/* Compiled almanac -> JSON                                                  */
/* ------------------------------------------------------------------------ */

static void put_str_val(json_writer *w, const bzon_almanac *a, uint32_t off) {
    bzj_string(w, bzal_str(a, off), bzal_str_len(a, off));
}

static void put_key(json_writer *w, const char *k) {
    bzj_key(w, k, strlen(k));
}

/* "$ref" value: "#/$defs/" + name escaped as a JSON pointer segment. */
static void put_ref(json_writer *w, const bzon_almanac *a, uint32_t name) {
    bzon_buffer tmp = { 0 };
    tmp.alloc = w->buf->alloc;
    bool ok = bzon_buf_puts(&tmp, "#/$defs/");
    const char *s = bzal_str(a, name);
    uint32_t n = bzal_str_len(a, name);
    for (uint32_t i = 0; i < n && ok; i++) {
        if (s[i] == '~') ok = bzon_buf_puts(&tmp, "~0");
        else if (s[i] == '/') ok = bzon_buf_puts(&tmp, "~1");
        else ok = bzon_buf_putc(&tmp, s[i]);
    }
    if (ok) bzj_string(w, (const char *)tmp.data, tmp.size);
    else w->ok = false;
    bzon_buffer_free(&tmp);
}

/* Write the keywords of node `off` into the currently open JSON object. */
static void put_node_body(json_writer *w, const bzon_almanac *a, uint32_t off, int required) {
    const bzal_node *n = bzal_node_at(a, off);
    if (n->description) { put_key(w, "description"); put_str_val(w, a, n->description); }
    if (n->type == BZON_REF) {
        put_key(w, "$ref");
        put_ref(w, a, n->ref_name);
    } else if (n->type == BZON_ENUM) {
        put_key(w, "enum");
        bzj_begin_array(w);
        const uint32_t *vals = bzal_u32s(a, n->list);
        for (uint32_t i = 0; i < n->count; i++) put_str_val(w, a, vals[i]);
        bzj_end_array(w);
    } else {
        put_key(w, "type");
        bzj_string(w, k_type_names[n->type], strlen(k_type_names[n->type]));
    }
    if (n->flags & BZAL_F_HAS_LENGTH) { put_key(w, "length"); bzj_u64(w, n->length); }
    if (n->max_length) { put_key(w, "max_length"); bzj_u64(w, n->max_length); }
    if (n->flags & BZAL_F_COMPRESS) { put_key(w, "compress"); bzj_bool(w, true); }
    if (n->flags & BZAL_F_NULLABLE) { put_key(w, "nullable"); bzj_bool(w, true); }
    if (required) { put_key(w, "required"); bzj_bool(w, true); }

    if (n->type == BZON_OBJECT) {
        put_key(w, "properties");
        bzj_begin_object(w);
        const bzal_prop *props = bzal_props(a, n);
        for (uint32_t i = 0; i < n->count; i++) {
            bzj_key(w, bzal_str(a, props[i].name), bzal_str_len(a, props[i].name));
            bzj_begin_object(w);
            put_node_body(w, a, props[i].node, props[i].required);
            bzj_end_object(w);
        }
        bzj_end_object(w);
    } else if (n->type == BZON_ARRAY) {
        if (n->count) {
            put_key(w, "prefixItems");
            bzj_begin_array(w);
            const uint32_t *items = bzal_u32s(a, n->list);
            for (uint32_t i = 0; i < n->count; i++) {
                bzj_begin_object(w);
                put_node_body(w, a, items[i], 0);
                bzj_end_object(w);
            }
            bzj_end_array(w);
        }
        put_key(w, "items");
        if (n->items) {
            bzj_begin_object(w);
            put_node_body(w, a, n->items, 0);
            bzj_end_object(w);
        } else {
            bzj_bool(w, false);
        }
    } else if (n->type == BZON_MAP) {
        const bzal_node *k = bzal_node_at(a, n->list);
        if (k->type != BZON_STRING || k->description) {
            put_key(w, "keys");
            bzj_begin_object(w);
            put_node_body(w, a, n->list, 0);
            bzj_end_object(w);
        }
        put_key(w, "values");
        bzj_begin_object(w);
        put_node_body(w, a, n->items, 0);
        bzj_end_object(w);
    }
}

bzon_status bzon_almanac_to_json(const bzon_almanac *a, bool pretty, bzon_buffer *out) {
    if (!a || !out || !bzon_buf_allocator(out)) return BZON_E_ARG;
    const bzal_block *h = bzal_header(a);
    size_t start = out->size;
    json_writer w;
    bzj_writer_init(&w, out, pretty);

    bzj_begin_object(&w);
    put_key(&w, "$schema");
    bzj_string(&w, SCHEMA_URL, sizeof SCHEMA_URL - 1);
    put_key(&w, "$id");
    if (h->id_string) put_str_val(&w, a, h->id_string);
    else bzj_u64(&w, h->almanac_id);
    if (h->description) { put_key(&w, "description"); put_str_val(&w, a, h->description); }
    if (h->def_count) {
        put_key(&w, "$defs");
        bzj_begin_object(&w);
        const bzal_def *defs = bzal_defs(a);
        for (uint32_t i = 0; i < h->def_count; i++) {
            bzj_key(&w, bzal_str(a, defs[i].name), bzal_str_len(a, defs[i].name));
            bzj_begin_object(&w);
            put_node_body(&w, a, defs[i].node, 0);
            bzj_end_object(&w);
        }
        bzj_end_object(&w);
    }
    put_node_body(&w, a, h->root, 0);   /* root node description is always 0 (see compile) */
    bzj_end_object(&w);
    bzj_finish(&w);

    if (!w.ok) {
        out->size = start;
        return BZON_E_NOMEM;
    }
    return BZON_OK;
}
