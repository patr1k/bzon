/*
 * Full decoding: one walker that checks every byte of a subtree (SPEC §10) and either
 * just checks it, builds a value tree, or writes JSON text as it goes.
 */
#include "json.h"
#include "reader.h"
#include "value.h"

#include <stdarg.h>
#include <stdio.h>

typedef enum walk_mode { WALK_CHECK, WALK_TREE, WALK_JSON } walk_mode;

typedef struct walker {
    const bzon_reader *r;
    walk_mode          mode;
    bzon_doc          *doc;      /* WALK_TREE */
    json_writer       *jw;       /* WALK_JSON */
    bzon_error        *err;
    bzon_status        status;
    bool               utf8;     /* check that strings are UTF-8 */
    uint64_t           inflated; /* bytes inflated so far, against max_uncompressed_size */
} walker;

BZON_PRINTF(5, 6)
static bool wfail(walker *k, const bzon_frame *f, const bzon_cursor *c, bzon_status st,
                  const char *fmt, ...) {
    if (k->status != BZON_OK) return false;
    k->status = st;
    if (k->err) {
        bzon_path p = { { 0 }, 0 };
        bzon_frame_path(f, &p);
        k->err->status = st;
        k->err->offset = c && c->payload ? (uint64_t)(c->payload - k->r->base) : 0;
        memcpy(k->err->path, p.s, sizeof k->err->path);
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(k->err->message, sizeof k->err->message, fmt, ap);
        va_end(ap);
    }
    return false;
}

/* `why` is a pointer so that a call can be check(..., get(..., &why), &why): arguments are
 * evaluated in any order, and *why is only read here, after get() has set it. */
static bool check(walker *k, const bzon_frame *f, const bzon_cursor *c, bzon_status st,
                  const char *const *why) {
    if (st == BZON_OK) return true;
    if (st == BZON_E_FORMAT) return wfail(k, f, c, st, "malformed container: %s", *why);
    return wfail(k, f, c, st, "%s", bzon_status_str(st));
}

/* Store a new tree value, or report that the doc ran out of memory. */
static bool made(walker *k, bzon_value *v, bzon_value **out) {
    if (!v) {
        k->status = BZON_E_NOMEM;
        if (k->err) bzon_set_error(k->err, BZON_E_NOMEM, NULL, "out of memory");
        return false;
    }
    *out = v;
    return true;
}

/* Whether key `id` is present in an object (only used to explain a missing key). */
static bool has_key(const bzon_cursor *obj, uint32_t id) {
    uint64_t pos = 0;
    uint32_t prev = 0;
    for (;;) {
        const bzal_prop *prop;
        bzon_cursor v;
        bool done;
        const char *why;
        if (bzr_obj_next(obj, &pos, &prev, &prop, &v, &done, &why) != BZON_OK || done) return false;
        if (prev == id) return true;
    }
}

static bool walk(walker *k, const bzon_frame *f, bzon_cursor c, unsigned depth, bzon_value **out);

static bool walk_array(walker *k, const bzon_frame *f, const bzon_cursor *c, unsigned depth,
                       bzon_value **out) {
    const char *why = "";
    rd_array ai;
    if (!check(k, f, c, bzr_array_info(c, &ai, &why), &why)) return false;
    bzon_value *arr = NULL;
    if (k->mode == WALK_TREE && !made(k, bzon_new_array(k->doc), &arr)) return false;
    if (k->mode == WALK_JSON) bzj_begin_array(k->jw);
    for (uint64_t i = 0; i < ai.n; i++) {
        bzon_frame ef = { f, NULL, (size_t)i, false };
        bzon_cursor e;
        bzon_value *v = NULL;
        if (!check(k, &ef, c, bzr_array_elem(c, &ai, i, &e, &why), &why) ||
            !walk(k, &ef, e, depth + 1, &v))
            return false;
        if (arr && bzon_array_push(arr, v) != BZON_OK) return made(k, NULL, out);
    }
    if (k->mode == WALK_JSON) bzj_end_array(k->jw);
    *out = arr;
    return true;
}

static bool walk_object(walker *k, const bzon_frame *f, const bzon_cursor *c, unsigned depth,
                        bzon_value **out) {
    const bzon_almanac *a = k->r->a;
    bzon_value *obj = NULL;
    if (k->mode == WALK_TREE && !made(k, bzon_new_object(k->doc), &obj)) return false;
    if (k->mode == WALK_JSON) bzj_begin_object(k->jw);
    uint64_t pos = 0;
    uint32_t prev = 0, required = 0;
    for (;;) {
        const bzal_prop *prop;
        bzon_cursor v;
        bool done;
        const char *why = "";
        uint64_t at = pos;
        bzon_status st = bzr_obj_next(c, &pos, &prev, &prop, &v, &done, &why);
        if (st != BZON_OK) {
            bzon_cursor here = *c;
            here.payload = c->payload + at;   /* point the error at the key block */
            return check(k, f, &here, st, &why);
        }
        if (done) break;
        const char *name = bzal_str(a, prop->name);
        bzon_frame pf = { f, name, 0, false };
        if (k->mode == WALK_JSON) bzj_key(k->jw, name, bzal_str_len(a, prop->name));
        bzon_value *val = NULL;
        if (!walk(k, &pf, v, depth + 1, &val)) return false;
        if (obj && bzon_object_set(obj, name, val) != BZON_OK) return made(k, NULL, out);
        required += prop->required ? 1u : 0u;
    }
    const bzal_node *t = cur_node(c);
    if (required != bzr_required_count(a, t)) {
        const bzal_prop *props = bzal_props(a, t);
        for (uint32_t i = 0; i < t->count; i++)
            if (props[i].required && !has_key(c, props[i].id))
                return wfail(k, f, c, BZON_E_FORMAT, "malformed container: missing required property \"%s\"",
                             bzal_str(a, props[i].name));
    }
    if (k->mode == WALK_JSON) bzj_end_object(k->jw);
    *out = obj;
    return true;
}

/* A map: beyond the layout, keys must be strictly ascending (SPEC §6.6). */
static bool walk_map(walker *k, const bzon_frame *f, const bzon_cursor *c, unsigned depth,
                     bzon_value **out) {
    const char *why = "";
    rd_map mi;
    if (!check(k, f, c, bzr_map_info(c, &mi, &why), &why)) return false;
    bzon_value *obj = NULL;
    if (k->mode == WALK_TREE && !made(k, bzon_new_object(k->doc), &obj)) return false;
    if (k->mode == WALK_JSON) bzj_begin_object(k->jw);
    const uint8_t *prev = NULL;
    uint64_t prev_len = 0;
    rd_key tprev = { false, 0 };
    char num[24];
    for (uint64_t i = 0; i < mi.n; i++) {
        const uint8_t *key, *stored;
        uint64_t len;
        if (!check(k, f, c, bzr_map_key(c, &mi, i, &stored, &len, &why), &why)) return false;
        key = stored;
        bzon_cursor at = *c;
        at.payload = stored;   /* point errors about a key at the key */
        if (mi.ksize) {
            /* A typed key is named, in paths and in JSON, by its text form. */
            rd_key tk = bzr_map_tkey(&mi, i);
            int d = i ? bzr_tkey_cmp(tprev, tk) : -1;
            tprev = tk;
            if (mi.knode->type == BZON_ENUM && tk.u >= mi.knode->count) {
                bzon_frame bf = { f, NULL, (size_t)i, false };
                return wfail(k, &bf, &at, BZON_E_FORMAT, "malformed container: map key %llu is not a value of its enum",
                             (unsigned long long)tk.u);
            }
            if (mi.knode->type == BZON_ENUM) {
                uint32_t name = bzal_u32s(k->r->a, mi.knode->list)[tk.u];
                key = (const uint8_t *)bzal_str(k->r->a, name);
                len = bzal_str_len(k->r->a, name);
            } else {
                key = (const uint8_t *)num;
                len = (uint64_t)(tk.neg ? snprintf(num, sizeof num, "%lld", (long long)(int64_t)tk.u)
                                        : snprintf(num, sizeof num, "%llu", (unsigned long long)tk.u));
            }
            if (d >= 0) {
                bzon_frame bf = { f, (const char *)key, (size_t)len, true };
                return wfail(k, &bf, &at, BZON_E_FORMAT, "malformed container: map keys are %s",
                             d == 0 ? "repeated" : "out of order");
            }
        }
        bzon_frame ef = { f, (const char *)key, (size_t)len, true };
        if (!mi.ksize && i && bzr_key_cmp(prev, (size_t)prev_len, key, (size_t)len) >= 0)
            return wfail(k, &ef, &at, BZON_E_FORMAT, "malformed container: map keys are %s",
                         prev_len == len && memcmp(prev, key, (size_t)len) == 0 ? "repeated" : "out of order");
        if (!mi.ksize && k->utf8 && !bzon_utf8_valid(key, (size_t)len))
            return wfail(k, &ef, &at, BZON_E_FORMAT, "malformed container: map key is not valid UTF-8");
        prev = key;
        prev_len = len;
        bzon_cursor e;
        bzon_value *v = NULL;
        if (k->mode == WALK_JSON) bzj_key(k->jw, (const char *)key, (size_t)len);
        if (!check(k, &ef, c, bzr_map_value(c, &mi, i, &e, &why), &why) ||
            !walk(k, &ef, e, depth + 1, &v))
            return false;
        if (obj && bzv_object_set(obj, (const char *)key, (size_t)len, v) != BZON_OK)
            return made(k, NULL, out);
    }
    if (k->mode == WALK_JSON) bzj_end_object(k->jw);
    *out = obj;
    return true;
}

/* A string or blob, inflating it if it is stored compressed (SPEC §6.3). */
static bool walk_bytes(walker *k, const bzon_frame *f, const bzon_cursor *c, bzon_value **out) {
    const bzal_node *t = cur_node(c);
    bool is_string = t->type == BZON_STRING;
    bzon_kind kind = is_string ? BZON_KIND_STRING : BZON_KIND_BLOB;
    const uint8_t *p;
    uint64_t n, usize;
    bool compressed;
    const char *why = "";
    if (!check(k, f, c, bzr_bytes(c, (bzon_type)t->type, &p, &n, &usize, &compressed, &why), &why))
        return false;

    uint8_t *tmp = NULL;          /* inflated bytes when not building a tree */
    bzon_value *v = NULL;
    if (compressed) {
        if (usize > k->r->max_usize - k->inflated || usize > SIZE_MAX - 1)
            return wfail(k, f, c, BZON_E_LIMIT, "compressed values exceed max_uncompressed_size");
        k->inflated += usize;
        uint8_t *dst;
        if (k->mode == WALK_TREE) {
            v = bzv_new_bytes(k->doc, kind, (size_t)usize, &dst);
            if (!made(k, v, out)) return false;
        } else {
            const bzon_allocator *al = &k->r->alloc;
            dst = tmp = (uint8_t *)al->alloc(al->ctx, (size_t)usize + 1);
            if (!tmp) return made(k, NULL, out);
        }
        bzon_status st = bzr_inflate(k->r, p, n, dst, usize, &why);
        if (st != BZON_OK) {
            if (tmp) k->r->alloc.free(k->r->alloc.ctx, tmp, (size_t)usize + 1);
            if (st == BZON_E_ZLIB) return wfail(k, f, c, st, "zlib stream of a value is corrupt");
            return check(k, f, c, st, &why);
        }
        p = dst;
        n = usize;
    }
    bool ok = true;
    if (is_string && k->utf8 && !bzon_utf8_valid(p, (size_t)n)) {
        ok = wfail(k, f, c, BZON_E_FORMAT, "malformed container: string is not valid UTF-8");
    } else if (k->mode == WALK_JSON) {
        if (is_string) bzj_string(k->jw, (const char *)p, (size_t)n);
        else bzj_base64(k->jw, p, (size_t)n);
    } else if (k->mode == WALK_TREE && !v) {
        ok = made(k, is_string ? bzon_new_string(k->doc, (const char *)p, (size_t)n)
                               : bzon_new_blob(k->doc, p, (size_t)n), out);
    }
    if (tmp) k->r->alloc.free(k->r->alloc.ctx, tmp, (size_t)usize + 1);
    if (!ok) *out = NULL;
    return ok;
}

static bool walk(walker *k, const bzon_frame *f, bzon_cursor c, unsigned depth, bzon_value **out) {
    *out = NULL;
    bool tree = k->mode == WALK_TREE, json = k->mode == WALK_JSON;
    if (c.flags & CUR_NULL) {
        if (json) bzj_null(k->jw);
        return !tree || made(k, bzon_new_null(k->doc), out);
    }
    const bzal_node *t = cur_node(&c);
    switch ((bzon_type)t->type) {
    case BZON_BOOL: {
        bool b;
        if (bzon_cursor_bool(c, &b) != BZON_OK)
            return wfail(k, f, &c, BZON_E_FORMAT, "malformed container: invalid bool byte");
        if (json) bzj_bool(k->jw, b);
        return !tree || made(k, bzon_new_bool(k->doc, b), out);
    }
    case BZON_U8: case BZON_U16: case BZON_U32: case BZON_U64: {
        uint64_t u = 0;
        bzon_cursor_uint(c, &u);
        if (json) bzj_u64(k->jw, u);
        return !tree || made(k, bzon_new_uint(k->doc, u), out);
    }
    case BZON_S8: case BZON_S16: case BZON_S32: case BZON_S64: {
        int64_t i = 0;
        bzon_cursor_int(c, &i);
        if (json) bzj_s64(k->jw, i);
        return !tree || made(k, bzon_new_int(k->doc, i), out);
    }
    case BZON_F16: case BZON_F32: case BZON_F64: {
        double d = 0;
        bzon_cursor_double(c, &d);
        uint8_t bits = t->type == BZON_F16 ? 16 : t->type == BZON_F32 ? 32 : 64;
        if (json) {
            if (d != d || d - d != 0)
                return wfail(k, f, &c, BZON_E_RANGE, "%s has no JSON form", d != d ? "NaN" : "infinity");
            char text[32];
            bzj_number(k->jw, text, bzon_format_float(d, bits, text));
        }
        if (!tree) return true;
        if (!made(k, bzon_new_float(k->doc, d), out)) return false;
        (*out)->float_bits = bits == 64 ? 0 : bits;
        return true;
    }
    case BZON_ENUM: {
        const char *name;
        if (bzon_cursor_enum(c, NULL, &name) != BZON_OK)
            return wfail(k, f, &c, BZON_E_FORMAT, "malformed container: enum index out of range");
        size_t len = strlen(name);
        if (json) bzj_string(k->jw, name, len);
        return !tree || made(k, bzon_new_string(k->doc, name, len), out);
    }
    case BZON_STRING:
    case BZON_BLOB:
        return walk_bytes(k, f, &c, out);
    case BZON_ARRAY:
    case BZON_OBJECT:
    case BZON_MAP:
        if (depth >= k->r->max_depth)
            return wfail(k, f, &c, BZON_E_LIMIT, "nesting is deeper than %u", k->r->max_depth);
        return t->type == BZON_ARRAY ? walk_array(k, f, &c, depth, out)
             : t->type == BZON_MAP   ? walk_map(k, f, &c, depth, out)
                                     : walk_object(k, f, &c, depth, out);
    case BZON_REF:
        break;
    }
    return wfail(k, f, &c, BZON_E_FORMAT, "internal error: unexpected schema type");
}

/* ------------------------------------------------------------------------ */
/* Entry points                                                              */
/* ------------------------------------------------------------------------ */

bzon_status bzr_validate(bzon_cursor c, bzon_error *err) {
    walker k = { c.reader, WALK_CHECK, NULL, NULL, err, BZON_OK, c.reader->validate_utf8, 0 };
    bzon_value *v;
    walk(&k, NULL, c, 0, &v);
    return k.status;
}

bzon_status bzon_cursor_to_value(bzon_cursor c, bzon_doc *doc, bzon_value **out) {
    if (out) *out = NULL;
    if (!c.reader || !c.schema || !doc || !out) return BZON_E_ARG;
    walker k = { c.reader, WALK_TREE, doc, NULL, NULL, BZON_OK, c.reader->validate_utf8, 0 };
    walk(&k, NULL, c, 0, out);
    if (k.status != BZON_OK) *out = NULL;
    return k.status;
}

/* Open for a full decode: the walk checks everything, so only the checksum is added. */
static bzon_status open_for_decode(const bzon_almanac *a, const void *data, size_t size,
                                   const bzon_decode_opts *opts, const bzon_allocator *alloc,
                                   bzon_reader **r, bool *utf8, bzon_error *err) {
    bzon_decode_opts o;
    memset(&o, 0, sizeof o);
    if (opts) o = *opts;
    *utf8 = o.validate_utf8;
    o.verify_checksum = true;
    o.validate = o.validate_utf8 = false;
    return bzon_reader_open(a, data, size, &o, alloc, r, err);
}

bzon_status bzon_decode(const bzon_almanac *a, const void *data, size_t size,
                        const bzon_decode_opts *opts, const bzon_allocator *alloc,
                        bzon_doc **out_doc, bzon_value **out_root, bzon_error *err) {
    if (out_doc) *out_doc = NULL;
    if (out_root) *out_root = NULL;
    if (!out_doc || !out_root) {
        bzon_set_error(err, BZON_E_ARG, NULL, "`out_doc` or `out_root` is NULL");
        return BZON_E_ARG;
    }
    bzon_reader *r;
    bool utf8;
    bzon_status st = open_for_decode(a, data, size, opts, alloc, &r, &utf8, err);
    if (st != BZON_OK) return st;
    bzon_doc *doc = bzon_doc_new(alloc);
    if (!doc) {
        bzon_reader_close(r);
        bzon_set_error(err, BZON_E_NOMEM, NULL, "out of memory");
        return BZON_E_NOMEM;
    }
    walker k = { r, WALK_TREE, doc, NULL, err, BZON_OK, utf8, 0 };
    bzon_value *root;
    walk(&k, NULL, r->root, 0, &root);
    bzon_reader_close(r);
    if (k.status != BZON_OK) {
        bzon_doc_free(doc);
        return k.status;
    }
    *out_doc = doc;
    *out_root = root;
    return BZON_OK;
}

bzon_status bzon_decode_json(const bzon_almanac *a, const void *data, size_t size,
                             const bzon_decode_opts *opts, uint32_t json_flags,
                             bzon_buffer *out, bzon_error *err) {
    if (err) memset(err, 0, sizeof *err);
    if (!out || (json_flags & ~(uint32_t)BZON_JSON_PRETTY)) {
        bzon_set_error(err, BZON_E_ARG, NULL, "invalid argument");
        return BZON_E_ARG;
    }
    bzon_reader *r;
    bool utf8;
    bzon_status st = open_for_decode(a, data, size, opts, bzon_buf_allocator(out), &r, &utf8, err);
    if (st != BZON_OK) return st;
    size_t before = out->size;
    json_writer jw;
    bzj_writer_init(&jw, out, (json_flags & BZON_JSON_PRETTY) != 0);
    walker k = { r, WALK_JSON, NULL, &jw, err, BZON_OK, utf8, 0 };
    bzon_value *unused;
    walk(&k, NULL, r->root, 0, &unused);
    bzj_finish(&jw);
    bzon_reader_close(r);
    if (k.status == BZON_OK && !jw.ok) {
        k.status = BZON_E_NOMEM;
        bzon_set_error(err, BZON_E_NOMEM, NULL, "out of memory");
    }
    if (k.status != BZON_OK) out->size = before;
    return k.status;
}
