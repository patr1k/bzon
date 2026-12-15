/*
 * bzonc: the almanac compiler (docs/API.md, "Tools").
 *
 *   bzonc almanac.json --check          compile and report errors only
 *   bzonc almanac.json --dump           print the almanac ID, key ids and fixed sizes
 *   bzonc almanac.json -o out.bzal      binary almanac
 *   bzonc almanac.json -o alm_x.h       C/C++ header with the almanac embedded
 *   bzonc out.bzal -o almanac.json      back to JSON
 *   bzonc --id "game/scene-v1"          almanac ID of a string $id
 *
 * The tool uses the library's internal block layout (src/almanac.h) to name key
 * identifiers and enum values; it is built together with the library it ships with.
 */
#include "almanac.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef BZONC_VERSION
#define BZONC_VERSION "0.0.0"
#endif

enum { EXIT_ALMANAC = 1, EXIT_USAGE = 2 };

/* ---- Small helpers ------------------------------------------------------------ */

static const char *g_prog = "bzonc";

static void die(int code, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s: error: ", g_prog);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(code);
}

static void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) die(EXIT_FAILURE, "out of memory");
    return q;
}

/* Growable NUL-terminated string. */
typedef struct str {
    char  *p;
    size_t n, cap;
} str;

static void s_putn(str *s, const char *t, size_t n) {
    if (s->n + n + 1 > s->cap) {
        size_t cap = s->cap ? s->cap : 64;
        while (cap < s->n + n + 1) cap *= 2;
        s->p = (char *)xrealloc(s->p, cap);
        s->cap = cap;
    }
    memcpy(s->p + s->n, t, n);
    s->n += n;
    s->p[s->n] = '\0';
}

static void s_puts(str *s, const char *t) { s_putn(s, t, strlen(t)); }

static void s_printf(str *s, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) die(EXIT_FAILURE, "formatting failed");
    if ((size_t)n < sizeof tmp) {
        s_putn(s, tmp, (size_t)n);
        return;
    }
    char *big = (char *)xrealloc(NULL, (size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    s_putn(s, big, (size_t)n);
    free(big);
}

static char *s_dup(const char *t) {
    str s = { 0 };
    s_puts(&s, t);
    return s.p;
}

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) die(EXIT_ALMANAC, "cannot open %s: %s", path, strerror(errno));
    str s = { 0 };
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s_putn(&s, buf, n);
    bool bad = ferror(f) != 0;
    fclose(f);
    if (bad) die(EXIT_ALMANAC, "cannot read %s", path);
    if (!s.p) s_putn(&s, "", 0);
    *len = s.n;
    return s.p;
}

static void write_file(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) die(EXIT_FAILURE, "cannot create %s: %s", path, strerror(errno));
    bool ok = fwrite(data, 1, len, f) == len;
    ok = fclose(f) == 0 && ok;
    if (!ok) {
        remove(path);
        die(EXIT_FAILURE, "cannot write %s", path);
    }
}

static const char *base_name(const char *path) {
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') b = p + 1;
    return b;
}

static const char *extension(const char *path) {
    const char *b = base_name(path), *dot = strrchr(b, '.');
    return dot ? dot : "";
}

static bool ends_with(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcmp(s + a - b, suffix) == 0;
}

/* ---- C identifiers -------------------------------------------------------------- */

/* Upper-case `s`; every character that is not an ASCII letter or digit becomes one '_'
 * (one per UTF-8 code point). */
static void ident_part(str *out, const char *s, bool upper) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if ((*p & 0xC0) == 0x80) continue;            /* UTF-8 continuation byte */
        char c = *p < 0x80 && isalnum(*p) ? (char)*p : '_';
        c = upper ? (char)toupper((unsigned char)c) : (char)tolower((unsigned char)c);
        s_putn(out, &c, 1);
    }
}

/* A JSON pointer segment (RFC 6901). */
static void ptr_segment(str *out, const char *seg) {
    s_putn(out, "/", 1);
    for (const char *p = seg; *p; p++) {
        if (*p == '~') s_puts(out, "~0");
        else if (*p == '/') s_puts(out, "~1");
        else s_putn(out, p, 1);
    }
}

/* Text that goes inside a generated comment: never let it close the comment. */
static char *comment_text(const char *t) {
    str s = { 0 };
    for (const char *p = t; *p; p++) {
        s_putn(&s, p, 1);
        if (p[0] == '*' && p[1] == '/') s_putn(&s, "\\", 1);
    }
    if (!s.p) s_putn(&s, "", 0);
    return s.p;
}

/* Text that goes inside a C string literal. */
static char *literal_text(const char *t) {
    str s = { 0 };
    for (const char *p = t; *p; p++) {
        if (*p == '"' || *p == '\\' || *p == '?') s_putn(&s, "\\", 1);
        s_putn(&s, p, 1);
    }
    if (!s.p) s_putn(&s, "", 0);
    return s.p;
}

/* ---- Schema walk: names for objects and enums ------------------------------------ */

typedef struct obj_name {
    uint32_t node;
    char    *prefix;      /* upper-case name path, "" at the root */
    char    *source;      /* JSON pointer into the almanac */
    char    *data_path;   /* human-readable data path, for --dump */
} obj_name;

typedef struct enum_info {
    uint32_t node;
    char    *field;       /* upper-case field name */
    char    *source;
} enum_info;

typedef struct names {
    const bzon_almanac *a;
    obj_name           *objs;
    size_t              nobj, capobj;
    enum_info          *enums;
    size_t              nenum, capenum;
} names;

static int obj_cmp(const void *x, const void *y) {
    uint32_t a = ((const obj_name *)x)->node, b = ((const obj_name *)y)->node;
    return a < b ? -1 : a > b;
}

static void walk(names *nm, uint32_t off, const char *prefix, const char *field, const char *source,
                 const char *data_path) {
    const bzal_node *n = bzal_node_at(nm->a, off);
    switch (n->type) {
    case BZON_OBJECT: {
        if (nm->nobj == nm->capobj) {
            nm->capobj = nm->capobj ? 2 * nm->capobj : 32;
            nm->objs = (obj_name *)xrealloc(nm->objs, nm->capobj * sizeof *nm->objs);
        }
        nm->objs[nm->nobj++] = (obj_name){ off, s_dup(prefix), s_dup(source), s_dup(data_path) };
        const bzal_prop *props = bzal_props(nm->a, n);
        for (uint32_t i = 0; i < n->count; i++) {
            const char *name = bzal_str(nm->a, props[i].name);
            str p = { 0 }, f = { 0 }, src = { 0 }, dp = { 0 };
            s_puts(&p, prefix);
            if (*prefix) s_putn(&p, "_", 1);
            ident_part(&p, name, true);
            ident_part(&f, name, true);
            s_puts(&src, source);
            s_puts(&src, "/properties");
            ptr_segment(&src, name);
            s_puts(&dp, data_path);
            ptr_segment(&dp, name);
            walk(nm, props[i].node, p.p, f.p ? f.p : "", src.p, dp.p);
            free(p.p);
            free(f.p);
            free(src.p);
            free(dp.p);
        }
        break;
    }
    case BZON_ARRAY: {
        const uint32_t *pre = bzal_u32s(nm->a, n->list);
        for (uint32_t i = 0; i < n->count; i++) {
            str src = { 0 }, dp = { 0 };
            s_printf(&src, "%s/prefixItems/%u", source, i);
            s_printf(&dp, "%s/%u", data_path, i);
            walk(nm, pre[i], prefix, field, src.p, dp.p);
            free(src.p);
            free(dp.p);
        }
        if (n->items) {
            str src = { 0 }, dp = { 0 };
            s_printf(&src, "%s/items", source);
            s_printf(&dp, "%s/*", data_path);
            walk(nm, n->items, prefix, field, src.p, dp.p);
            free(src.p);
            free(dp.p);
        }
        break;
    }
    case BZON_ENUM:
        if (nm->nenum == nm->capenum) {
            nm->capenum = nm->capenum ? 2 * nm->capenum : 16;
            nm->enums = (enum_info *)xrealloc(nm->enums, nm->capenum * sizeof *nm->enums);
        }
        nm->enums[nm->nenum++] = (enum_info){ off, s_dup(field), s_dup(source[0] ? source : "/") };
        break;
    default:
        break;   /* scalars, and references: their targets are walked as $defs */
    }
}

static void names_build(names *nm, const bzon_almanac *a) {
    memset(nm, 0, sizeof *nm);
    nm->a = a;
    const bzal_block *h = bzal_header(a);
    walk(nm, h->root, "", "ROOT", "", "");
    const bzal_def *defs = bzal_defs(a);
    for (uint32_t i = 0; i < h->def_count; i++) {
        const char *name = bzal_str(a, defs[i].name);
        str p = { 0 }, src = { 0 }, dp = { 0 };
        ident_part(&p, name, true);
        s_puts(&src, "/$defs");
        ptr_segment(&src, name);
        s_puts(&dp, "#/$defs");
        ptr_segment(&dp, name);
        walk(nm, defs[i].node, p.p ? p.p : "", p.p ? p.p : "", src.p, dp.p);
        free(p.p);
        free(src.p);
        free(dp.p);
    }
    if (nm->nobj) qsort(nm->objs, nm->nobj, sizeof *nm->objs, obj_cmp);
}

static void names_free(names *nm) {
    for (size_t i = 0; i < nm->nobj; i++) {
        free(nm->objs[i].prefix);
        free(nm->objs[i].source);
        free(nm->objs[i].data_path);
    }
    for (size_t i = 0; i < nm->nenum; i++) {
        free(nm->enums[i].field);
        free(nm->enums[i].source);
    }
    free(nm->objs);
    free(nm->enums);
}

/* Every object is reached exactly once (only $refs share nodes, and refs are not
 * followed), so a key's object is always found. */
static const obj_name *find_obj(const names *nm, uint32_t node) {
    obj_name key = { node, NULL, NULL, NULL };
    const obj_name *o = (const obj_name *)bsearch(&key, nm->objs, nm->nobj, sizeof key, obj_cmp);
    if (!o) die(EXIT_FAILURE, "internal error: object node %u was not reached", node);
    return o;
}

static bool same_enum(const bzon_almanac *a, uint32_t x, uint32_t y) {
    const bzal_node *nx = bzal_node_at(a, x), *ny = bzal_node_at(a, y);
    if (nx->count != ny->count) return false;
    const uint32_t *vx = bzal_u32s(a, nx->list), *vy = bzal_u32s(a, ny->list);
    for (uint32_t i = 0; i < nx->count; i++)
        if (strcmp(bzal_str(a, vx[i]), bzal_str(a, vy[i])) != 0) return false;
    return true;
}

/* ---- Collision check ---------------------------------------------------------------- */

typedef struct ident {
    char *name;
    char *source;
} ident;

typedef struct idents {
    ident *v;
    size_t n, cap;
} idents;

static void ids_add(idents *ids, const char *name, const char *source) {
    if (ids->n == ids->cap) {
        ids->cap = ids->cap ? 2 * ids->cap : 64;
        ids->v = (ident *)xrealloc(ids->v, ids->cap * sizeof *ids->v);
    }
    ids->v[ids->n++] = (ident){ s_dup(name), s_dup(source) };
}

static int ident_cmp(const void *x, const void *y) {
    const ident *a = (const ident *)x, *b = (const ident *)y;
    int c = strcmp(a->name, b->name);
    return c ? c : strcmp(a->source, b->source);
}

/* Fail, naming both sources, if two generated identifiers are equal. */
static void ids_check(idents *ids, const char *input) {
    ident *sorted = (ident *)xrealloc(NULL, ids->n * sizeof *sorted);
    memcpy(sorted, ids->v, ids->n * sizeof *sorted);
    qsort(sorted, ids->n, sizeof *sorted, ident_cmp);
    for (size_t i = 1; i < ids->n; i++)
        if (strcmp(sorted[i - 1].name, sorted[i].name) == 0)
            die(EXIT_ALMANAC, "%s: generated name %s comes from both %s and %s; rename one of them",
                input, sorted[i].name, sorted[i - 1].source, sorted[i].source);
    free(sorted);
}

static void ids_free(idents *ids) {
    for (size_t i = 0; i < ids->n; i++) {
        free(ids->v[i].name);
        free(ids->v[i].source);
    }
    free(ids->v);
}

/* ---- Header generation ------------------------------------------------------------- */

typedef struct gen_opts {
    const char *prefix;       /* NULL: from the output file name */
    bool        big_endian;
    bool        split;
    bool        no_data;
    bool        no_keys;
    bool        no_enums;
} gen_opts;

typedef struct key_line {
    char    *name;
    uint32_t id;
} key_line;

static void put_aligned_define(str *out, const char *name, size_t width, const char *value) {
    s_printf(out, "#define %s", name);
    for (size_t k = strlen(name); k < width; k++) s_putn(out, " ", 1);
    s_printf(out, " %s\n", value);
}

static void put_bytes(str *out, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (i % 12 == 0) s_puts(out, "    ");
        s_printf(out, "0x%02x,", p[i]);
        s_puts(out, i % 12 == 11 || i + 1 == n ? "\n" : " ");
    }
}

static void put_load_body(str *out, const char *lo) {
    s_printf(out,
             "    return bzon_almanac_load(%s_bzal, sizeof %s_bzal,\n"
             "                             BZON_ALM_LOAD_IN_PLACE | BZON_ALM_LOAD_TRUSTED, NULL, out, NULL);\n",
             lo, lo);
}

/* Writes the header (and, with --split, the source file next to it). */
static void generate_header(const bzon_almanac *a, const char *input, const char *output, const gen_opts *o) {
    /* Identifier prefixes. */
    str lo = { 0 }, up = { 0 };
    if (o->prefix) {
        ident_part(&lo, o->prefix, false);
    } else {
        const char *b = base_name(output);
        str stem = { 0 };
        s_putn(&stem, b, strlen(b) - strlen(extension(b)));
        ident_part(&lo, stem.p ? stem.p : "", false);
        free(stem.p);
    }
    if (!lo.p || !lo.p[0]) die(EXIT_USAGE, "cannot make an identifier prefix from \"%s\"; use --prefix", output);
    if (isdigit((unsigned char)lo.p[0])) {
        str t = { 0 };
        s_puts(&t, "_");
        s_puts(&t, lo.p);
        free(lo.p);
        lo = t;
    }
    ident_part(&up, lo.p, true);

    names nm;
    names_build(&nm, a);
    idents ids = { 0 };
    str name = { 0 };
#define IDENT(fmt, ...) (name.n = 0, s_printf(&name, fmt, __VA_ARGS__), name.p)

    ids_add(&ids, IDENT("%s_H", up.p), "the include guard");
    ids_add(&ids, IDENT("%s_ID", up.p), "the almanac ID");
    if (!o->no_data) {
        ids_add(&ids, IDENT("%s_bzal", lo.p), "the embedded almanac");
        ids_add(&ids, IDENT("%s_load", lo.p), "the load function");
    }

    /* Keys, in identifier order. */
    const bzal_block *h = bzal_header(a);
    key_line *keys = NULL;
    size_t nkeys = 0, key_width = 0;
    if (!o->no_keys && h->key_count) {
        keys = (key_line *)xrealloc(NULL, h->key_count * sizeof *keys);
        const bzal_key *kt = bzal_keys(a);
        for (uint32_t id = 1; id <= h->key_count; id++) {
            const obj_name *obj = find_obj(&nm, kt[id].object);
            const bzal_prop *prop = (const bzal_prop *)(const void *)(a->block + kt[id].prop);
            const char *pname = bzal_str(a, prop->name);
            str k = { 0 }, src = { 0 };
            s_printf(&k, "%s_KEY_", up.p);
            if (obj->prefix[0]) s_printf(&k, "%s_", obj->prefix);
            ident_part(&k, pname, true);
            s_puts(&src, obj->source);
            s_puts(&src, "/properties");
            ptr_segment(&src, pname);
            ids_add(&ids, k.p, src.p);
            free(src.p);
            keys[nkeys++] = (key_line){ k.p, id };
            if (k.n > key_width) key_width = k.n;
        }
    }

    /* Enums: one per field name; equal enums under the same name are emitted once. */
    bool *emit = (bool *)xrealloc(NULL, (nm.nenum ? nm.nenum : 1) * sizeof *emit);
    for (size_t i = 0; i < nm.nenum; i++) {
        emit[i] = !o->no_enums;
        for (size_t j = 0; j < i && emit[i]; j++)
            if (emit[j] && strcmp(nm.enums[i].field, nm.enums[j].field) == 0) {
                if (!same_enum(a, nm.enums[i].node, nm.enums[j].node))
                    die(EXIT_ALMANAC, "%s: enums at %s and %s would both be named %s_%s but have "
                        "different values; rename one of the fields",
                        input, nm.enums[j].source, nm.enums[i].source, up.p, nm.enums[i].field);
                emit[i] = false;
            }
        if (!emit[i]) continue;
        const bzal_node *en = bzal_node_at(a, nm.enums[i].node);
        const uint32_t *vals = bzal_u32s(a, en->list);
        str tn = { 0 };
        s_printf(&tn, "%s_", lo.p);
        ident_part(&tn, nm.enums[i].field, false);
        ids_add(&ids, tn.p, nm.enums[i].source);
        free(tn.p);
        for (uint32_t v = 0; v < en->count; v++) {
            str c = { 0 }, src = { 0 };
            s_printf(&c, "%s_%s_", up.p, nm.enums[i].field);
            ident_part(&c, bzal_str(a, vals[v]), true);
            s_printf(&src, "%s/enum/%u", nm.enums[i].source, v);
            ids_add(&ids, c.p, src.p);
            free(c.p);
            free(src.p);
        }
    }
    ids_check(&ids, input);

    /* The text. */
    str out = { 0 };
    const char *hdr_name = base_name(output);
    char *in_c = comment_text(base_name(input)), *hdr_lit = literal_text(hdr_name);
    s_printf(&out, "/* Generated by bzonc %s from %s. DO NOT EDIT. */\n", BZONC_VERSION, in_c);
    s_printf(&out, "#ifndef %s_H\n#define %s_H\n\n#include <bzon.h>\n\n", up.p, up.p);
    if (!o->no_data)
        s_printf(&out,
                 "/* Fails at build time, not at runtime, if libbzon's layout changed since generation. */\n"
                 "#if BZON_ALMANAC_LAYOUT_VERSION != %d\n"
                 "#error \"%s is stale: regenerate it with this libbzon's bzonc\"\n"
                 "#endif\n\n",
                 BZON_ALMANAC_LAYOUT_VERSION, hdr_lit);
    s_printf(&out, "#define %s_ID 0x%04xu   /* almanac ID, as written in container headers */\n",
             up.p, bzon_almanac_id(a));

    if (nkeys) {
        s_puts(&out, "\n/* Key identifiers (SPEC 4.5), named by schema path. Use with bzon_cursor_key_id(). */\n");
        for (size_t i = 0; i < nkeys; i++) {
            char v[16];
            snprintf(v, sizeof v, "%uu", keys[i].id);
            put_aligned_define(&out, keys[i].name, key_width, v);
        }
    }

    for (size_t i = 0; i < nm.nenum; i++) {
        if (!emit[i]) continue;
        const bzal_node *en = bzal_node_at(a, nm.enums[i].node);
        const uint32_t *vals = bzal_u32s(a, en->list);
        str tn = { 0 };
        s_printf(&tn, "%s_", lo.p);
        ident_part(&tn, nm.enums[i].field, false);
        size_t w = 0;
        for (uint32_t v = 0; v < en->count; v++) {
            str c = { 0 };
            s_printf(&c, "%s_%s_", up.p, nm.enums[i].field);
            ident_part(&c, bzal_str(a, vals[v]), true);
            if (c.n > w) w = c.n;
            free(c.p);
        }
        char *where = comment_text(nm.enums[i].source);
        s_printf(&out, "\n/* Enum at %s.\n   Compare with the index from bzon_cursor_enum(). */\ntypedef enum %s {\n",
                 where, tn.p);
        free(where);
        for (uint32_t v = 0; v < en->count; v++) {
            str c = { 0 };
            s_printf(&c, "%s_%s_", up.p, nm.enums[i].field);
            ident_part(&c, bzal_str(a, vals[v]), true);
            s_printf(&out, "    %s", c.p);
            for (size_t k = c.n; k < w; k++) s_putn(&out, " ", 1);
            s_printf(&out, " = %u%s\n", v, v + 1 < en->count ? "," : "");
            free(c.p);
        }
        s_printf(&out, "} %s;\n", tn.p);
        free(tn.p);
    }

    str src = { 0 };
    if (!o->no_data) {
        bzon_buffer file = { 0 };
        if (bzal_save(a, o->big_endian, &file) != BZON_OK) die(EXIT_FAILURE, "out of memory");
        const char *order_note = o->big_endian ? " Big-endian: loads only on big-endian targets." : "";
        if (o->split) {
            s_printf(&out,
                     "\n#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n"
                     "/* The compiled almanac (.bzal file), 8-byte aligned for in-place loading.%s */\n"
                     "extern const unsigned char %s_bzal[%zu];\n\n"
                     "/* Load it in place: no parsing, no copy. Free with bzon_almanac_free(). */\n"
                     "bzon_status %s_load(bzon_almanac **out);\n\n"
                     "#ifdef __cplusplus\n}\n#endif\n",
                     order_note, lo.p, file.size, lo.p);
            s_printf(&src, "/* Generated by bzonc %s from %s. DO NOT EDIT. */\n#include \"%s\"\n\n",
                     BZONC_VERSION, in_c, hdr_lit);
            s_printf(&src, "BZON_ALIGNED(8) const unsigned char %s_bzal[%zu] = {\n", lo.p, file.size);
            put_bytes(&src, file.data, file.size);
            s_printf(&src, "};\n\nbzon_status %s_load(bzon_almanac **out) {\n", lo.p);
            put_load_body(&src, lo.p);
            s_puts(&src, "}\n");
        } else {
            s_printf(&out, "\n/* The compiled almanac (.bzal file), 8-byte aligned for in-place loading.%s */\n"
                           "BZON_ALIGNED(8) static const unsigned char %s_bzal[%zu] = {\n",
                     order_note, lo.p, file.size);
            put_bytes(&out, file.data, file.size);
            s_printf(&out, "};\n\n/* Load it in place: no parsing, no copy. Free with bzon_almanac_free(). */\n"
                           "static inline bzon_status %s_load(bzon_almanac **out) {\n", lo.p);
            put_load_body(&out, lo.p);
            s_puts(&out, "}\n");
        }
        bzon_buffer_free(&file);
    }
    s_printf(&out, "\n#endif /* %s_H */\n", up.p);

    write_file(output, out.p, out.n);
    if (src.p) {
        str path = { 0 };
        s_putn(&path, output, strlen(output) - strlen(extension(output)));
        s_puts(&path, ends_with(output, ".hpp") || ends_with(output, ".hh") ? ".cpp" : ".c");
        write_file(path.p, src.p, src.n);
        free(path.p);
    }

    for (size_t i = 0; i < nkeys; i++) free(keys[i].name);
    free(keys);
    free(emit);
    free(in_c);
    free(hdr_lit);
    free(out.p);
    free(src.p);
    free(name.p);
    free(lo.p);
    free(up.p);
    ids_free(&ids);
    names_free(&nm);
#undef IDENT
}

/* ---- --dump ----------------------------------------------------------------------- */

static const char *const k_types[] = {
    "bool", "u8", "s8", "u16", "s16", "u32", "s32", "u64", "s64", "f16", "f32", "f64",
    "enum", "string", "blob", "array", "object", "$ref"
};

static void describe(str *out, const bzon_almanac *a, const bzal_node *n) {
    if (n->type == BZON_REF) s_printf(out, "$ref %s", bzal_str(a, n->ref_name));
    else s_puts(out, k_types[n->type]);
    if (bzal_is_nullable(n)) s_puts(out, ", nullable");
    if (bzal_is_fixed(n))
        s_printf(out, ", fixed %llu byte%s", (unsigned long long)n->size, n->size == 1 ? "" : "s");
}

static void dump(const bzon_almanac *a) {
    const bzal_block *h = bzal_header(a);
    str out = { 0 };
    if (h->id_string) s_printf(&out, "almanac   %s\n", bzal_str(a, h->id_string));
    s_printf(&out, "id        0x%04x\n", h->almanac_id);
    s_printf(&out, "keys      %u (%u-byte key ids)\n", h->key_count, h->id_width);
    s_puts(&out, "root      ");
    describe(&out, a, bzal_node_at(a, h->root));
    s_puts(&out, "\n");
    const bzal_def *defs = bzal_defs(a);
    for (uint32_t i = 0; i < h->def_count; i++) {
        s_printf(&out, "$defs/%s  ", bzal_str(a, defs[i].name));
        describe(&out, a, bzal_node_at(a, defs[i].node));
        s_puts(&out, "\n");
    }
    names nm;
    names_build(&nm, a);
    const bzal_key *kt = bzal_keys(a);
    size_t w = 0;
    for (uint32_t id = 1; id <= h->key_count; id++) {
        const obj_name *obj = find_obj(&nm, kt[id].object);
        const bzal_prop *prop = (const bzal_prop *)(const void *)(a->block + kt[id].prop);
        size_t len = strlen(obj->data_path) + 1 + strlen(bzal_str(a, prop->name));
        if (len > w) w = len;
    }
    if (h->key_count) s_puts(&out, "\n  key  path\n");
    for (uint32_t id = 1; id <= h->key_count; id++) {
        const obj_name *obj = find_obj(&nm, kt[id].object);
        const bzal_prop *prop = (const bzal_prop *)(const void *)(a->block + kt[id].prop);
        str p = { 0 };
        s_puts(&p, obj->data_path);
        ptr_segment(&p, bzal_str(a, prop->name));
        s_printf(&out, "%5u  %s", id, p.p);
        for (size_t k = p.n; k < w + 2; k++) s_putn(&out, " ", 1);
        describe(&out, a, bzal_node_at(a, prop->node));
        s_puts(&out, prop->required ? ", required\n" : "\n");
        free(p.p);
    }
    names_free(&nm);
    fputs(out.p, stdout);
    free(out.p);
}

/* ---- Depfile -------------------------------------------------------------------------- */

static void dep_escape(str *out, const char *path) {
    for (const char *p = path; *p; p++) {
        if (*p == ' ' || *p == '#' || *p == '\\') s_putn(out, "\\", 1);
        if (*p == '$') s_putn(out, "$", 1);
        s_putn(out, p, 1);
    }
}

/* ---- Main ------------------------------------------------------------------------------ */

static void usage(FILE *f) {
    fprintf(f,
            "usage: bzonc ALMANAC [--check | --dump | -o FILE] [options]\n"
            "       bzonc --id STRING\n"
            "\n"
            "ALMANAC is a JSON almanac or a .bzal file.\n"
            "\n"
            "  --check            compile and report errors only\n"
            "  --dump             print the almanac ID, key ids and fixed sizes\n"
            "  -o FILE            .bzal = binary almanac, .h/.hpp = C/C++ header, .json = JSON\n"
            "  --format F         bzal, header or json (instead of the extension)\n"
            "  --prefix NAME      prefix of generated identifiers (default: output file name)\n"
            "  --endian E         little (default) or big: byte order of the almanac block\n"
            "  --split            header with declarations plus a .c file with the data\n"
            "  --no-data          header with constants only\n"
            "  --no-keys          leave out key identifier constants\n"
            "  --no-enums         leave out enum types\n"
            "  --depfile FILE     write a Make/Ninja dependency file\n"
            "  --id STRING        print the almanac ID of a string $id\n"
            "  --version          print the version\n");
}

static void line_col(const char *text, size_t len, uint64_t offset, unsigned *line, unsigned *col) {
    *line = 1;
    *col = 1;
    for (size_t i = 0; i < len && i < offset; i++) {
        if (text[i] == '\n') {
            ++*line;
            *col = 1;
        } else {
            ++*col;
        }
    }
}

int main(int argc, char **argv) {
    const char *input = NULL, *output = NULL, *format = NULL, *depfile = NULL, *id_string = NULL;
    bool check = false, do_dump = false;
    gen_opts go = { 0 };
    const char *endian = NULL;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        bool has_next = i + 1 < argc;
#define NEXT() (has_next ? argv[++i] : (die(EXIT_USAGE, "%s needs a value", arg), (const char *)NULL))
        if (!strcmp(arg, "--check")) check = true;
        else if (!strcmp(arg, "--dump")) do_dump = true;
        else if (!strcmp(arg, "-o")) output = NEXT();
        else if (!strcmp(arg, "--format")) format = NEXT();
        else if (!strcmp(arg, "--prefix")) go.prefix = NEXT();
        else if (!strcmp(arg, "--endian")) endian = NEXT();
        else if (!strcmp(arg, "--split")) go.split = true;
        else if (!strcmp(arg, "--no-data")) go.no_data = true;
        else if (!strcmp(arg, "--no-keys")) go.no_keys = true;
        else if (!strcmp(arg, "--no-enums")) go.no_enums = true;
        else if (!strcmp(arg, "--depfile")) depfile = NEXT();
        else if (!strcmp(arg, "--id")) id_string = NEXT();
        else if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) { usage(stdout); return 0; }
        else if (!strcmp(arg, "--version")) { printf("bzonc %s\n", BZONC_VERSION); return 0; }
        else if (arg[0] == '-' && arg[1]) { usage(stderr); die(EXIT_USAGE, "unknown option %s", arg); }
        else if (input) die(EXIT_USAGE, "more than one input file (%s and %s)", input, arg);
        else input = arg;
#undef NEXT
    }

    if (id_string) {
        if (input || output || check || do_dump) die(EXIT_USAGE, "--id takes no other arguments");
        printf("0x%04x\n", bzon_almanac_id_from_string(id_string, strlen(id_string)));
        return 0;
    }
    if (!input) { usage(stderr); return EXIT_USAGE; }
    if (!output && !check && !do_dump) die(EXIT_USAGE, "nothing to do: give -o FILE, --check or --dump");

    /* Output format. */
    enum { F_NONE, F_BZAL, F_HEADER, F_JSON } fmt = F_NONE;
    if (output) {
        const char *ext = extension(output);
        if (format) {
            if (!strcmp(format, "bzal")) fmt = F_BZAL;
            else if (!strcmp(format, "header")) fmt = F_HEADER;
            else if (!strcmp(format, "json")) fmt = F_JSON;
            else die(EXIT_USAGE, "unknown --format %s (bzal, header or json)", format);
        } else if (!strcmp(ext, ".bzal")) fmt = F_BZAL;
        else if (!strcmp(ext, ".h") || !strcmp(ext, ".hpp") || !strcmp(ext, ".hh")) fmt = F_HEADER;
        else if (!strcmp(ext, ".json")) fmt = F_JSON;
        else die(EXIT_USAGE, "cannot tell the format of %s from its extension; use --format", output);
    } else if (format) {
        die(EXIT_USAGE, "--format needs -o FILE");
    }
    if (endian) {
        if (!strcmp(endian, "big")) go.big_endian = true;
        else if (strcmp(endian, "little") != 0) die(EXIT_USAGE, "unknown --endian %s (little or big)", endian);
        if (fmt != F_BZAL && fmt != F_HEADER) die(EXIT_USAGE, "--endian applies to .bzal and header output");
    }
    if ((go.prefix || go.split || go.no_data || go.no_keys || go.no_enums) && fmt != F_HEADER)
        die(EXIT_USAGE, "--prefix, --split, --no-data, --no-keys and --no-enums apply to header output");
    if (go.split && go.no_data) die(EXIT_USAGE, "--split and --no-data cannot be combined");
    if (depfile && !output) die(EXIT_USAGE, "--depfile needs -o FILE");

    /* Load. */
    size_t len;
    char *text = read_file(input, &len);
    bzon_almanac *a = NULL;
    bzon_error err;
    if (len >= 4 && memcmp(text, "BZAL", 4) == 0) {
        if (bzon_almanac_load(text, len, 0, NULL, &a, &err) != BZON_OK) {
            fprintf(stderr, "%s: error: %s\n", input, err.message);
            return EXIT_ALMANAC;
        }
    } else if (bzon_almanac_from_json(text, len, NULL, &a, &err) != BZON_OK) {
        unsigned line, col;
        line_col(text, len, err.offset, &line, &col);
        /* Parse errors carry the position in the message too; say it only once. */
        const char *msg = err.message;
        unsigned ml, mc;
        int skip = 0;
        if (sscanf(msg, "line %u, column %u: %n", &ml, &mc, &skip) == 2 && skip > 0) msg += skip;
        fprintf(stderr, "%s:%u:%u: error: %s", input, line, col, msg);
        if (err.path[0]) fprintf(stderr, " (at %s)", err.path);
        fputc('\n', stderr);
        return EXIT_ALMANAC;
    }

    if (do_dump) dump(a);
    if (fmt == F_BZAL) {
        bzon_buffer b = { 0 };
        if (bzal_save(a, go.big_endian, &b) != BZON_OK) die(EXIT_FAILURE, "out of memory");
        write_file(output, b.data, b.size);
        bzon_buffer_free(&b);
    } else if (fmt == F_JSON) {
        bzon_buffer b = { 0 };
        if (bzon_almanac_to_json(a, true, &b) != BZON_OK || !bzon_buf_putc(&b, '\n'))
            die(EXIT_FAILURE, "out of memory");
        write_file(output, b.data, b.size);
        bzon_buffer_free(&b);
    } else if (fmt == F_HEADER) {
        generate_header(a, input, output, &go);
    }

    if (depfile) {
        str d = { 0 };
        dep_escape(&d, output);
        if (go.split && fmt == F_HEADER && !go.no_data) {
            s_putn(&d, " ", 1);
            str c = { 0 };
            s_putn(&c, output, strlen(output) - strlen(extension(output)));
            s_puts(&c, ends_with(output, ".hpp") || ends_with(output, ".hh") ? ".cpp" : ".c");
            dep_escape(&d, c.p);
            free(c.p);
        }
        s_puts(&d, ": ");
        dep_escape(&d, input);
        s_puts(&d, "\n");
        write_file(depfile, d.p, d.n);
        free(d.p);
    }

    bzon_almanac_free(a);
    free(text);
    return 0;
}
