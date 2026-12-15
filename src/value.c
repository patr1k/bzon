/* The value tree: a schema-agnostic, JSON-like document owned by an arena. */
#include "value.h"

#include <errno.h>
#include <locale.h>
#include <math.h>
#include <stdlib.h>

/* ------------------------------------------------------------------------ */
/* Documents                                                                 */
/* ------------------------------------------------------------------------ */

bzon_doc *bzon_doc_new(const bzon_allocator *alloc) {
    const bzon_allocator *al = bzon_allocator_or_default(alloc);
    if (!al) return NULL;
    bzon_doc *d = (bzon_doc *)al->alloc(al->ctx, sizeof *d);
    if (!d) return NULL;
    d->alloc = *al;
    bzon_arena_init(&d->arena, &d->alloc);
    d->failed = false;
    return d;
}

void bzon_doc_free(bzon_doc *doc) {
    if (!doc) return;
    bzon_arena_free(&doc->arena);
    bzon_allocator al = doc->alloc;
    al.free(al.ctx, doc, sizeof *doc);
}

static void *doc_alloc(bzon_doc *d, size_t n) {
    void *p = bzon_arena_alloc(&d->arena, n);
    if (!p) d->failed = true;
    return p;
}

/* ------------------------------------------------------------------------ */
/* Constructors                                                              */
/* ------------------------------------------------------------------------ */

static bzon_value *new_value(bzon_doc *d, bzon_kind kind) {
    if (!d) return NULL;
    bzon_value *v = (bzon_value *)doc_alloc(d, sizeof *v);
    if (!v) return NULL;
    memset(v, 0, sizeof *v);
    v->doc = d;
    v->kind = kind;
    return v;
}

bzon_value *bzon_new_null(bzon_doc *d) { return new_value(d, BZON_KIND_NULL); }

bzon_value *bzon_new_bool(bzon_doc *d, bool b) {
    bzon_value *v = new_value(d, BZON_KIND_BOOL);
    if (v) v->u.b = b;
    return v;
}

bzon_value *bzon_new_int(bzon_doc *d, int64_t i) {
    bzon_value *v = new_value(d, BZON_KIND_INT);
    if (v) v->u.i = i;
    return v;
}

bzon_value *bzon_new_uint(bzon_doc *d, uint64_t u) {
    bzon_value *v = new_value(d, BZON_KIND_UINT);
    if (v) v->u.u = u;
    return v;
}

bzon_value *bzon_new_float(bzon_doc *d, double f) {
    bzon_value *v = new_value(d, BZON_KIND_FLOAT);
    if (v) v->u.f = f;
    return v;
}

static bzon_value *new_bytes(bzon_doc *d, bzon_kind kind, const void *p, size_t len) {
    if (!d || (!p && len)) return NULL;
    bzon_value *v = new_value(d, kind);
    if (!v) return NULL;
    char *copy = bzon_arena_strdup(&d->arena, (const char *)p, len);
    if (!copy) {
        d->failed = true;
        return NULL;
    }
    v->u.str.p = copy;
    v->u.str.len = len;
    return v;
}

bzon_value *bzv_new_bytes(bzon_doc *d, bzon_kind kind, size_t len, uint8_t **buf) {
    if (len == SIZE_MAX) { d->failed = true; return NULL; }
    bzon_value *v = new_value(d, kind);
    char *p = v ? (char *)doc_alloc(d, len + 1) : NULL;
    if (!p) return NULL;
    p[len] = '\0';
    v->u.str.p = p;
    v->u.str.len = len;
    *buf = (uint8_t *)p;
    return v;
}

bzon_value *bzon_new_string(bzon_doc *d, const char *s, size_t len) {
    return new_bytes(d, BZON_KIND_STRING, s, len);
}

bzon_value *bzon_new_blob(bzon_doc *d, const void *p, size_t len) {
    return new_bytes(d, BZON_KIND_BLOB, p, len);
}

bzon_value *bzon_new_array(bzon_doc *d) { return new_value(d, BZON_KIND_ARRAY); }
bzon_value *bzon_new_object(bzon_doc *d) { return new_value(d, BZON_KIND_OBJECT); }

/* ------------------------------------------------------------------------ */
/* Arrays and objects                                                        */
/* ------------------------------------------------------------------------ */

/* Common checks for adding `v` to container `c` of kind `kind`. */
static bzon_status check_add(const bzon_value *c, bzon_kind kind, const bzon_value *v) {
    if (!c || !v) return (c && c->doc->failed) ? BZON_E_NOMEM : BZON_E_ARG;
    if (c->kind != kind) return BZON_E_TYPE;
    if (v->doc != c->doc || v == c) return BZON_E_ARG;
    return BZON_OK;
}

/* Grow a table of `count` elements of `elem` bytes to hold at least one more. */
static void *grow(bzon_doc *d, void *old, size_t count, size_t *cap, size_t elem) {
    if (count < *cap) return old;
    size_t ncap = *cap ? *cap * 2 : 4;
    if (ncap < *cap || ncap > SIZE_MAX / elem) {
        d->failed = true;
        return NULL;
    }
    void *p = doc_alloc(d, ncap * elem);
    if (!p) return NULL;
    if (count) memcpy(p, old, count * elem);
    *cap = ncap;
    return p;
}

bzon_status bzon_array_push(bzon_value *arr, bzon_value *v) {
    bzon_status st = check_add(arr, BZON_KIND_ARRAY, v);
    if (st != BZON_OK) return st;
    bzon_value **items = (bzon_value **)grow(arr->doc, arr->u.arr.items, arr->u.arr.count,
                                             &arr->u.arr.cap, sizeof *items);
    if (!items) return BZON_E_NOMEM;
    arr->u.arr.items = items;
    items[arr->u.arr.count++] = v;
    return BZON_OK;
}

static void index_insert(bzon_value *obj, size_t i) {
    uint32_t h = obj->u.obj.m[i].hash & obj->u.obj.index_mask;
    while (obj->u.obj.index[h]) h = (h + 1) & obj->u.obj.index_mask;
    obj->u.obj.index[h] = (uint32_t)(i + 1);
}

/* Keep the index at most half full; (re)build it when it is missing or too small. */
static bool index_reserve(bzon_value *obj, size_t count) {
    if (count < BZV_INDEX_MIN) return true;
    if (obj->u.obj.index && count * 2 <= (size_t)obj->u.obj.index_mask + 1) return true;
    size_t size = 16;
    while (size < count * 2) size *= 2;
    uint32_t *index = (uint32_t *)doc_alloc(obj->doc, size * sizeof *index);
    if (!index) return false;
    memset(index, 0, size * sizeof *index);
    obj->u.obj.index = index;
    obj->u.obj.index_mask = (uint32_t)(size - 1);
    for (size_t i = 0; i + 1 < count; i++) index_insert(obj, i);   /* all but the new one */
    return true;
}

static long find_hashed(const bzon_value *obj, const char *key, size_t len, uint32_t hash) {
    const bzv_member *m = obj->u.obj.m;
    if (!obj->u.obj.index) {
        for (size_t i = 0; i < obj->u.obj.count; i++)
            if (m[i].key_len == len && memcmp(m[i].key, key, len) == 0) return (long)i;
        return -1;
    }
    for (uint32_t h = hash & obj->u.obj.index_mask;; h = (h + 1) & obj->u.obj.index_mask) {
        uint32_t e = obj->u.obj.index[h];
        if (!e) return -1;
        const bzv_member *x = &m[e - 1];
        if (x->hash == hash && x->key_len == len && memcmp(x->key, key, len) == 0)
            return (long)(e - 1);
    }
}

long bzv_object_find(const bzon_value *obj, const char *key, size_t len) {
    if (!obj || obj->kind != BZON_KIND_OBJECT || !obj->u.obj.count) return -1;
    /* Small objects have no index and are scanned without the hash. */
    return find_hashed(obj, key, len, obj->u.obj.index ? bzon_fnv1a32(key, len) : 0);
}

bzon_status bzv_object_set(bzon_value *obj, const char *key, size_t len, bzon_value *v) {
    bzon_status st = check_add(obj, BZON_KIND_OBJECT, v);
    if (st != BZON_OK) return st;
    if (!key) return BZON_E_ARG;
    uint32_t hash = bzon_fnv1a32(key, len);
    long at = obj->u.obj.count ? find_hashed(obj, key, len, hash) : -1;
    if (at >= 0) {
        obj->u.obj.m[at].val = v;
        return BZON_OK;
    }
    if (obj->u.obj.count >= UINT32_MAX - 1) return BZON_E_LIMIT;
    bzon_doc *d = obj->doc;
    bzv_member *m = (bzv_member *)grow(d, obj->u.obj.m, obj->u.obj.count, &obj->u.obj.cap,
                                       sizeof *m);
    if (!m) return BZON_E_NOMEM;
    obj->u.obj.m = m;
    char *copy = bzon_arena_strdup(&d->arena, key, len);
    if (!copy) {
        d->failed = true;
        return BZON_E_NOMEM;
    }
    size_t i = obj->u.obj.count;
    m[i].key = copy;
    m[i].key_len = len;
    m[i].hash = hash;
    m[i].val = v;
    if (!index_reserve(obj, i + 1)) return BZON_E_NOMEM;   /* the member is not added */
    obj->u.obj.count = i + 1;
    if (obj->u.obj.index) index_insert(obj, i);
    return BZON_OK;
}

bzon_status bzon_object_set(bzon_value *obj, const char *key, bzon_value *v) {
    return bzv_object_set(obj, key, key ? strlen(key) : 0, v);
}

/* ------------------------------------------------------------------------ */
/* Reading                                                                   */
/* ------------------------------------------------------------------------ */

bzon_kind bzon_value_kind(const bzon_value *v) { return v ? v->kind : BZON_KIND_NULL; }

bzon_value *bzon_object_get(const bzon_value *obj, const char *key) {
    if (!key) return NULL;
    long i = bzv_object_find(obj, key, strlen(key));
    return i >= 0 ? obj->u.obj.m[i].val : NULL;
}

bzon_value *bzon_array_get(const bzon_value *arr, size_t i) {
    if (!arr || arr->kind != BZON_KIND_ARRAY || i >= arr->u.arr.count) return NULL;
    return arr->u.arr.items[i];
}

size_t bzon_value_count(const bzon_value *v) {
    if (!v) return 0;
    if (v->kind == BZON_KIND_ARRAY) return v->u.arr.count;
    if (v->kind == BZON_KIND_OBJECT) return v->u.obj.count;
    return 0;
}

bool bzon_object_entry(const bzon_value *obj, size_t i, const char **key, bzon_value **val) {
    if (!obj || obj->kind != BZON_KIND_OBJECT || i >= obj->u.obj.count) return false;
    if (key) *key = obj->u.obj.m[i].key;
    if (val) *val = obj->u.obj.m[i].val;
    return true;
}

bool bzon_value_bool(const bzon_value *v) {
    return v && v->kind == BZON_KIND_BOOL && v->u.b;
}

int64_t bzon_value_int(const bzon_value *v) {
    if (!v) return 0;
    if (v->kind == BZON_KIND_INT) return v->u.i;
    if (v->kind == BZON_KIND_UINT && v->u.u <= (uint64_t)INT64_MAX) return (int64_t)v->u.u;
    return 0;
}

uint64_t bzon_value_uint(const bzon_value *v) {
    if (!v) return 0;
    if (v->kind == BZON_KIND_UINT) return v->u.u;
    if (v->kind == BZON_KIND_INT && v->u.i >= 0) return (uint64_t)v->u.i;
    return 0;
}

double bzon_value_float(const bzon_value *v) {
    if (!v) return 0.0;
    if (v->kind == BZON_KIND_FLOAT) return v->u.f;
    if (v->kind == BZON_KIND_INT) return (double)v->u.i;
    if (v->kind == BZON_KIND_UINT) return (double)v->u.u;
    return 0.0;
}

const char *bzon_value_string(const bzon_value *v, size_t *len) {
    if (!v || v->kind != BZON_KIND_STRING) {
        if (len) *len = 0;
        return NULL;
    }
    if (len) *len = v->u.str.len;
    return v->u.str.p;
}

const void *bzon_value_blob(const bzon_value *v, size_t *len) {
    if (!v || v->kind != BZON_KIND_BLOB) {
        if (len) *len = 0;
        return NULL;
    }
    if (len) *len = v->u.str.len;
    return v->u.str.p;
}

/* ------------------------------------------------------------------------ */
/* JSON -> value tree                                                        */
/* ------------------------------------------------------------------------ */

/* strtod() follows the C locale's decimal point, which may not be '.', so rewrite the
 * JSON number with the current one first. */
static bool parse_double(bzon_doc *d, const char *s, size_t len, double *out, bool *nomem) {
    const char *dp = localeconv()->decimal_point;
    size_t dpl = (dp && *dp) ? strlen(dp) : 1;
    if (!dp || !*dp) dp = ".";
    char stack[128], *buf = stack;
    if (len > (SIZE_MAX - 1) / dpl) { *nomem = true; return false; }
    size_t need = len * dpl + 1;
    if (need > sizeof stack) {
        buf = (char *)d->alloc.alloc(d->alloc.ctx, need);
        if (!buf) { *nomem = true; return false; }
    }
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '.') { memcpy(buf + n, dp, dpl); n += dpl; }
        else buf[n++] = s[i];
    }
    buf[n] = '\0';
    char *end;
    errno = 0;
    double v = strtod(buf, &end);
    bool ok = end == buf + n && !(errno == ERANGE && (v == HUGE_VAL || v == -HUGE_VAL));
    if (buf != stack) d->alloc.free(d->alloc.ctx, buf, need);
    *out = v;
    return ok;
}

static bzon_status conv(bzon_doc *d, const json_val *j, bzon_value **out, bzon_error *err) {
    bzon_value *v = NULL;
    switch (j->kind) {
    case JSON_NULL:  v = bzon_new_null(d); break;
    case JSON_FALSE: v = bzon_new_bool(d, false); break;
    case JSON_TRUE:  v = bzon_new_bool(d, true); break;
    case JSON_STRING: v = bzon_new_string(d, j->u.str.s, j->u.str.len); break;
    case JSON_NUMBER: {
        int64_t i;
        uint64_t u;
        if (json_to_s64(j, &i)) v = bzon_new_int(d, i);
        else if (json_to_u64(j, &u)) v = bzon_new_uint(d, u);
        else {
            double f;
            bool nomem = false;
            if (!parse_double(d, j->u.str.s, j->u.str.len, &f, &nomem)) {
                if (nomem) { d->failed = true; break; }
                bzon_set_error(err, BZON_E_RANGE, NULL, "number %.*s is out of range",
                               (int)(j->u.str.len > 40 ? 40 : j->u.str.len), j->u.str.s);
                if (err) err->offset = j->offset;
                return BZON_E_RANGE;
            }
            v = bzon_new_float(d, f);
        }
        break;
    }
    case JSON_ARRAY:
        v = bzon_new_array(d);
        for (size_t i = 0; v && i < j->u.arr.count; i++) {
            bzon_value *e;
            bzon_status st = conv(d, j->u.arr.items[i], &e, err);
            if (st != BZON_OK) return st;
            st = bzon_array_push(v, e);
            if (st != BZON_OK) { v = NULL; break; }
        }
        break;
    case JSON_OBJECT:
        v = bzon_new_object(d);
        for (size_t i = 0; v && i < j->u.obj.count; i++) {
            const json_member *m = &j->u.obj.members[i];
            bzon_value *e;
            bzon_status st = conv(d, m->val, &e, err);
            if (st != BZON_OK) return st;
            /* A repeated key replaces the earlier value, keeping its position. */
            st = bzv_object_set(v, m->key, m->key_len, e);
            if (st == BZON_E_LIMIT) {
                bzon_set_error(err, st, NULL, "object has too many members");
                if (err) err->offset = j->offset;
                return st;
            }
            if (st != BZON_OK) { v = NULL; break; }
        }
        break;
    }
    if (!v) {
        d->failed = true;
        bzon_set_error(err, BZON_E_NOMEM, NULL, "out of memory");
        return BZON_E_NOMEM;
    }
    *out = v;
    return BZON_OK;
}

bzon_status bzv_from_json(bzon_doc *doc, const json_val *v, bzon_value **out, bzon_error *err) {
    return conv(doc, v, out, err);
}

bzon_status bzon_json_parse(const char *json, size_t len, bzon_doc *doc, bzon_value **out,
                            bzon_error *err) {
    if (err) memset(err, 0, sizeof *err);
    if (out) *out = NULL;
    if (!doc || !out || (!json && len)) {
        bzon_set_error(err, BZON_E_ARG, NULL, "`doc`, `out` or `json` is NULL");
        return BZON_E_ARG;
    }
    json_doc jd;
    bzon_status st = json_parse(json ? json : "", len, &doc->alloc, JSON_DEFAULT_MAX_DEPTH,
                                &jd, err);
    if (st == BZON_E_NOMEM) doc->failed = true;
    if (st == BZON_OK) st = bzv_from_json(doc, jd.root, out, err);
    if (st != BZON_OK && st != BZON_E_NOMEM) json_error_position(err, json ? json : "", len);
    json_doc_free(&jd);
    return st;
}

/* ------------------------------------------------------------------------ */
/* Value tree -> JSON                                                        */
/* ------------------------------------------------------------------------ */

static bzon_status write_fail(bzon_error *err, const bzon_frame *f, bzon_status st, const char *msg) {
    if (err) {
        bzon_path p = { { 0 }, 0 };
        bzon_frame_path(f, &p);
        bzon_set_error(err, st, p.s, "%s", msg);
    }
    return st;
}

static bzon_status write_tree(json_writer *w, const bzon_frame *f, const bzon_value *v,
                              unsigned depth, bzon_error *err) {
    switch (v->kind) {
    case BZON_KIND_NULL:  json_null(w); break;
    case BZON_KIND_BOOL:  json_bool(w, v->u.b); break;
    case BZON_KIND_INT:   json_s64(w, v->u.i); break;
    case BZON_KIND_UINT:  json_u64(w, v->u.u); break;
    case BZON_KIND_FLOAT: {
        double d = v->u.f;
        if (d != d || d - d != 0)
            return write_fail(err, f, BZON_E_RANGE, d != d ? "NaN has no JSON form" : "infinity has no JSON form");
        char text[32];
        json_number(w, text, bzon_format_float(d, v->float_bits ? v->float_bits : 64u, text));
        break;
    }
    case BZON_KIND_STRING: json_string(w, v->u.str.p, v->u.str.len); break;
    case BZON_KIND_BLOB:   json_base64(w, v->u.str.p, v->u.str.len); break;
    case BZON_KIND_ARRAY:
    case BZON_KIND_OBJECT:
        if (depth >= BZON_MAX_DEPTH_LIMIT)
            return write_fail(err, f, BZON_E_LIMIT, "nesting is too deep");
        if (v->kind == BZON_KIND_ARRAY) {
            json_begin_array(w);
            for (size_t i = 0; i < v->u.arr.count; i++) {
                bzon_frame ef = { f, NULL, i };
                bzon_status st = write_tree(w, &ef, v->u.arr.items[i], depth + 1, err);
                if (st != BZON_OK) return st;
            }
            json_end_array(w);
        } else {
            json_begin_object(w);
            for (size_t i = 0; i < v->u.obj.count; i++) {
                const bzv_member *m = &v->u.obj.m[i];
                bzon_frame mf = { f, m->key, 0 };
                json_key(w, m->key, m->key_len);
                bzon_status st = write_tree(w, &mf, m->val, depth + 1, err);
                if (st != BZON_OK) return st;
            }
            json_end_object(w);
        }
        break;
    }
    return BZON_OK;
}

bzon_status bzon_json_write(const bzon_value *v, uint32_t flags, bzon_buffer *out, bzon_error *err) {
    if (err) memset(err, 0, sizeof *err);
    if (!v || !out || (flags & ~(uint32_t)BZON_JSON_PRETTY)) {
        bzon_set_error(err, BZON_E_ARG, NULL, "invalid argument");
        return BZON_E_ARG;
    }
    size_t before = out->size;
    json_writer w;
    json_writer_init(&w, out, (flags & BZON_JSON_PRETTY) != 0);
    bzon_status st = write_tree(&w, NULL, v, 0, err);
    json_finish(&w);
    if (st == BZON_OK && !w.ok) st = write_fail(err, NULL, BZON_E_NOMEM, "out of memory");
    if (st != BZON_OK) out->size = before;
    return st;
}
