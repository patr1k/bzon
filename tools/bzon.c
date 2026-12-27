/*
 * bzon: the data tool (docs/API.md, "Tools").
 *
 *   bzon encode   -a ALMANAC in.json  -o out.bzon [-z] [--level N] [--no-checksum]
 *                 [--no-value-compression] [--ignore-unknown]
 *   bzon decode   -a ALMANAC in.bzon  [-o out.json] [--pretty] [--utf8]
 *   bzon get      -a ALMANAC in.bzon  POINTER [-o FILE] [--pretty] [--raw]
 *   bzon inspect  -a ALMANAC in.bzon  [--depth N] [--items N]
 *   bzon validate -a ALMANAC in.bzon  [--utf8]
 *
 * Every command takes --max-size SIZE, the limit on inflated data.
 * ALMANAC is a JSON almanac or a .bzal file. "-" reads stdin or writes stdout.
 * Exit codes: 0 success, 1 invalid input or failure, 2 usage error.
 */
#include "common.h"
#include "reader.h"

#include <stdlib.h>
#include <string.h>

enum { EXIT_INVALID = 1, EXIT_USAGE = 2 };

typedef struct args {
    const char *cmd;
    const char *almanac;
    const char *input;
    const char *output;
    const char *pointer;
    bool        z, pretty, utf8, raw, no_checksum, no_value_z, ignore_unknown;
    int         level;
    long        depth;     /* inspect: -1 = unlimited */
    long        items;     /* inspect: elements shown per array */
    uint64_t    max_size;  /* max_uncompressed_size, 0 = the library's default */
} args;

static void usage(FILE *f) {
    fprintf(f,
            "usage: bzon encode   -a ALMANAC in.json -o out.bzon [-z] [--level N] [--no-checksum]\n"
            "                     [--no-value-compression] [--ignore-unknown]\n"
            "       bzon decode   -a ALMANAC in.bzon [-o out.json] [--pretty] [--utf8]\n"
            "       bzon get      -a ALMANAC in.bzon POINTER [-o FILE] [--pretty] [--raw]\n"
            "       bzon inspect  -a ALMANAC in.bzon [--depth N] [--items N]\n"
            "       bzon validate -a ALMANAC in.bzon [--utf8]\n"
            "\n"
            "ALMANAC is a JSON almanac or a .bzal file; \"-\" is stdin or stdout.\n"
            "  -z, --compress          compress the whole container (zlib)\n"
            "  --level N               zlib level 0-9\n"
            "  --no-checksum           leave out the CRC-32 trailer\n"
            "  --no-value-compression  store `compress` fields uncompressed\n"
            "  --ignore-unknown        drop object keys the almanac does not have\n"
            "  --pretty                indented JSON\n"
            "  --utf8                  also check that strings are valid UTF-8\n"
            "  --raw                   get: write a string's or blob's bytes, not JSON\n"
            "  --max-size SIZE         limit on inflated data, e.g. 500M or 4G (default 1G)\n"
            "  --depth N, --items N    inspect: nesting shown, elements shown per array (10)\n");
}

static long number_arg(const char *opt, const char *v, long lo, long hi) {
    char *end;
    long n = strtol(v, &end, 10);
    if (!*v || *end || n < lo || n > hi) die(EXIT_USAGE, "%s needs a number from %ld to %ld", opt, lo, hi);
    return n;
}

/* A positive byte count with an optional K, M or G (powers of 1024). */
static uint64_t size_arg(const char *opt, const char *v) {
    uint64_t n = 0;
    const char *p = v;
    bool ok = *p >= '0' && *p <= '9';
    for (; *p >= '0' && *p <= '9'; p++) {
        unsigned d = (unsigned)(*p - '0');
        if (n > (UINT64_MAX - d) / 10) ok = false;
        else n = n * 10 + d;
    }
    unsigned shift = *p == 'K' ? 10 : *p == 'M' ? 20 : *p == 'G' ? 30 : 0;
    if (shift) p++;
    if (!ok || *p || n == 0 || n > UINT64_MAX >> shift)
        die(EXIT_USAGE, "%s needs a size such as 1000000, 500M or 4G", opt);
    return n << shift;
}

/* "IN: error: message (at /path, byte N)" */
static void report(const char *input, const bzon_error *e) {
    fprintf(stderr, "%s: error: %s (", input, e->message);
    if (e->path[0]) fprintf(stderr, "at %s, ", e->path);
    fprintf(stderr, "byte %llu)\n", (unsigned long long)e->offset);
}

/* ---- encode / decode / validate ---------------------------------------------------- */

static int cmd_encode(const args *a, const bzon_almanac *alm) {
    if (!a->output) die(EXIT_USAGE, "encode needs -o FILE (or -o - for stdout)");
    size_t len;
    char *json = read_file(a->input, &len);
    bzon_encode_opts eo = { 0, a->level, 0, a->max_size };
    if (a->z) eo.flags |= BZON_ENC_COMPRESS;
    if (a->no_checksum) eo.flags |= BZON_ENC_NO_CHECKSUM;
    if (a->no_value_z) eo.flags |= BZON_ENC_NO_VALUE_COMPRESSION;
    if (a->ignore_unknown) eo.flags |= BZON_ENC_IGNORE_UNKNOWN;
    bzon_buffer out = { 0 };
    bzon_error e;
    if (bzon_encode_json(alm, json, len, &eo, &out, &e) != BZON_OK) {
        if (e.status == BZON_E_UNSUPPORTED || e.status == BZON_E_ZLIB || e.status == BZON_E_NOMEM)
            fprintf(stderr, "%s: error: %s\n", a->input, e.message);   /* nothing to point at */
        else
            report_text_error(a->input, json, len, &e);
        return EXIT_INVALID;
    }
    write_file(a->output, out.data, out.size);
    bzon_buffer_free(&out);
    free(json);
    return 0;
}

static int cmd_decode(const args *a, const bzon_almanac *alm) {
    size_t len;
    char *data = read_file(a->input, &len);
    bzon_decode_opts o;
    memset(&o, 0, sizeof o);
    o.max_uncompressed_size = a->max_size;
    o.validate_utf8 = a->utf8;
    bzon_buffer out = { 0 };
    bzon_error e;
    if (bzon_decode_json(alm, data, len, &o, a->pretty ? BZON_JSON_PRETTY : 0, &out, &e) != BZON_OK) {
        report(a->input, &e);
        return EXIT_INVALID;
    }
    if (!bzon_buf_putc(&out, '\n')) die(EXIT_FAILURE, "out of memory");
    write_file(a->output ? a->output : "-", out.data, out.size);
    bzon_buffer_free(&out);
    free(data);
    return 0;
}

static int cmd_validate(const args *a, const bzon_almanac *alm) {
    size_t len;
    char *data = read_file(a->input, &len);
    bzon_decode_opts o;
    memset(&o, 0, sizeof o);
    o.max_uncompressed_size = a->max_size;
    o.validate = true;
    o.validate_utf8 = a->utf8;
    bzon_reader *r;
    bzon_error e;
    if (bzon_reader_open(alm, data, len, &o, NULL, &r, &e) != BZON_OK) {
        report(a->input, &e);
        return EXIT_INVALID;
    }
    printf("%s: valid (%zu bytes, almanac 0x%04x)\n", a->input, len, bzon_almanac_id(alm));
    bzon_reader_close(r);
    free(data);
    return 0;
}

/* ---- get ------------------------------------------------------------------------------ */

static int cmd_get(const args *a, const bzon_almanac *alm) {
    size_t len;
    char *data = read_file(a->input, &len);
    bzon_decode_opts o;
    memset(&o, 0, sizeof o);
    o.max_uncompressed_size = a->max_size;
    o.validate_utf8 = a->utf8;
    bzon_reader *r;
    bzon_error e;
    if (bzon_reader_open(alm, data, len, &o, NULL, &r, &e) != BZON_OK) {
        report(a->input, &e);
        return EXIT_INVALID;
    }
    bzon_cursor c;
    bzon_status st = bzon_cursor_path(bzon_root(r), a->pointer, &c);
    if (st != BZON_OK) {
        fprintf(stderr, "%s: error: %s: %s\n", a->input, a->pointer,
                st == BZON_E_NOT_FOUND || st == BZON_E_RANGE ? "no such value" : bzon_status_str(st));
        return EXIT_INVALID;
    }
    const char *out = a->output ? a->output : "-";
    if (a->raw) {
        bzon_type t = bzon_cursor_type(c);
        if ((t != BZON_STRING && t != BZON_BLOB) || bzon_cursor_is_null(c))
            die(EXIT_USAGE, "--raw needs a string or blob, and %s is not one", a->pointer);
        void *bytes = NULL;
        size_t n = 0;
        st = bzon_cursor_data_alloc(c, &bytes, &n);
        if (st != BZON_OK) {
            fprintf(stderr, "%s: error: %s: %s\n", a->input, a->pointer, bzon_status_str(st));
            return EXIT_INVALID;
        }
        write_file(out, bytes, n);
        bzon_free(r, bytes, n);
    } else {
        bzon_doc *doc = bzon_doc_new(NULL);
        bzon_value *v;
        if (!doc) die(EXIT_FAILURE, "out of memory");
        st = bzon_cursor_to_value(c, doc, &v);
        if (st != BZON_OK) {
            /* Explain it: validation of the whole container gives the message and place. */
            bzon_decode_opts vo = o;
            vo.validate = true;
            bzon_reader *vr;
            if (bzon_reader_open(alm, data, len, &vo, NULL, &vr, &e) != BZON_OK) report(a->input, &e);
            else fprintf(stderr, "%s: error: %s: %s\n", a->input, a->pointer, bzon_status_str(st));
            return EXIT_INVALID;
        }
        bzon_buffer j = { 0 };
        st = bzon_json_write(v, a->pretty ? BZON_JSON_PRETTY : 0, &j, &e);
        if (st != BZON_OK) {
            fprintf(stderr, "%s: error: %s: %s\n", a->input, a->pointer, e.message);
            return EXIT_INVALID;
        }
        bzon_buf_putc(&j, '\n');
        write_file(out, j.data, j.size);
        bzon_buffer_free(&j);
        bzon_doc_free(doc);
    }
    bzon_reader_close(r);
    free(data);
    return 0;
}

/* ---- inspect ------------------------------------------------------------------------- */

typedef struct insp {
    const bzon_reader *r;
    long               depth, items;
    str                path;
} insp;

static const char *const k_types[] = {
    "bool", "u8", "s8", "u16", "s16", "u32", "s32", "u64", "s64", "f16", "f32", "f64",
    "enum", "string", "blob", "array", "object", "$ref", "map"
};

/* A short, quoted preview of text: at most `max` bytes, cut on a UTF-8 boundary. */
static void preview(str *out, const uint8_t *p, size_t n, size_t max) {
    size_t k = n > max ? max : n;
    while (k < n && k > 0 && (p[k] & 0xC0) == 0x80) k--;
    s_putn(out, "\"", 1);
    for (size_t i = 0; i < k; i++) {
        uint8_t ch = p[i];
        if (ch == '"' || ch == '\\') s_printf(out, "\\%c", ch);
        else if (ch == '\n') s_puts(out, "\\n");
        else if (ch == '\t') s_puts(out, "\\t");
        else if (ch < 0x20 || ch == 0x7F) s_printf(out, "\\x%02x", ch);
        else s_putn(out, (const char *)&ch, 1);
    }
    s_puts(out, k < n ? "\"..." : "\"");
}

static void describe_value(const insp *x, bzon_cursor c, str *d) {
    const bzal_node *t = cur_node(&c);
    bzon_type type = (bzon_type)t->type;
    if (bzon_cursor_is_null(c)) {
        s_printf(d, "%s, null", k_types[type]);
        return;
    }
    switch (type) {
    case BZON_BOOL: {
        bool b;
        if (bzon_cursor_bool(c, &b) == BZON_OK) s_puts(d, b ? "bool true" : "bool false");
        else s_printf(d, "bool, invalid byte 0x%02x", c.size ? c.payload[0] : 0);
        break;
    }
    case BZON_U8: case BZON_U16: case BZON_U32: case BZON_U64: {
        uint64_t u = 0;
        bzon_cursor_uint(c, &u);
        s_printf(d, "%s %llu", k_types[type], (unsigned long long)u);
        break;
    }
    case BZON_S8: case BZON_S16: case BZON_S32: case BZON_S64: {
        int64_t i = 0;
        bzon_cursor_int(c, &i);
        s_printf(d, "%s %lld", k_types[type], (long long)i);
        break;
    }
    case BZON_F16: case BZON_F32: case BZON_F64: {
        double v = 0;
        bzon_cursor_double(c, &v);
        if (v != v) s_printf(d, "%s NaN", k_types[type]);
        else s_printf(d, "%s %.9g", k_types[type], v);
        break;
    }
    case BZON_ENUM: {
        uint32_t i;
        const char *name;
        if (bzon_cursor_enum(c, &i, &name) == BZON_OK) s_printf(d, "enum %u \"%s\"", i, name);
        else s_puts(d, "enum, index out of range");
        break;
    }
    case BZON_STRING:
    case BZON_BLOB: {
        uint64_t usize = 0;
        if (bzon_cursor_data_size(c, &usize) != BZON_OK) {
            s_printf(d, "%s, malformed", k_types[type]);
            break;
        }
        bool z = bzon_cursor_is_compressed(c);
        if (z) s_printf(d, "%s, zlib %llu -> %llu bytes", k_types[type],
                        (unsigned long long)(c.size - 1 - x->r->w), (unsigned long long)usize);
        else s_printf(d, "%s, %llu bytes", k_types[type], (unsigned long long)usize);
        if (type == BZON_STRING) {
            if (!z) {
                const char *s;
                size_t len;
                if (bzon_cursor_string(c, &s, &len) == BZON_OK) {
                    s_putn(d, " ", 1);
                    preview(d, (const uint8_t *)s, len, 48);
                }
            } else if (usize <= (1u << 20)) {
                void *m;
                size_t len;
                if (bzon_cursor_data_alloc(c, &m, &len) == BZON_OK) {
                    s_putn(d, " ", 1);
                    preview(d, (const uint8_t *)m, len, 48);
                    bzon_free(x->r, m, len);
                }
            }
        }
        break;
    }
    default:
        break;
    }
}

static void line(const insp *x, bzon_cursor c, const char *desc) {
    unsigned long long off = (unsigned long long)(c.payload - x->r->base);
    printf("%8llu %8llu  %-30s  %s\n", off, (unsigned long long)c.size, x->path.n ? x->path.p : "/", desc);
}

static void inspect_value(insp *x, bzon_cursor c, long depth, uint16_t key_id) {
    str d = { 0 };
    const bzal_node *t = cur_node(&c);
    bool container = (t->type == BZON_ARRAY || t->type == BZON_OBJECT || t->type == BZON_MAP) &&
                     !bzon_cursor_is_null(c);
    if (container) {
        uint64_t n = bzon_cursor_count(c);
        if (t->type == BZON_ARRAY)
            s_printf(&d, "array, %llu element%s, %s", (unsigned long long)n, n == 1 ? "" : "s",
                     (t->flags & BZAL_F_PACKED) ? "packed" : "offset table");
        else if (t->type == BZON_MAP)
            s_printf(&d, "map, %llu entr%s, %s", (unsigned long long)n, n == 1 ? "y" : "ies",
                     (t->flags & BZAL_F_PACKED) ? "packed values" : "value table");
        else
            s_puts(&d, "object");
    } else {
        describe_value(x, c, &d);
    }
    if (key_id) s_printf(&d, " (key %u)", key_id);
    line(x, c, d.p);
    free(d.p);
    if (!container || (x->depth >= 0 && depth >= x->depth)) return;

    size_t saved = x->path.n;
    const char *key;
    bzon_cursor v;
    long shown = 0;
    uint64_t index = 0;
    if (t->type == BZON_MAP) {
        uint64_t n = bzon_cursor_count(c);
        size_t len;
        for (; index < n && bzon_cursor_map_entry(c, index, &key, &len, &v) == BZON_OK; index++) {
            if (shown >= x->items) {
                printf("%8s %8s  %-30s  ... %llu more entr%s\n", "", "", "",
                       (unsigned long long)(n - index), n - index == 1 ? "y" : "ies");
                break;
            }
            x->path.n = saved;
            if (x->path.p) x->path.p[saved] = '\0';
            s_putn(&x->path, "/", 1);
            for (size_t i = 0; i < len; i++) {
                if (key[i] == '~') s_puts(&x->path, "~0");
                else if (key[i] == '/') s_puts(&x->path, "~1");
                else if ((unsigned char)key[i] < 0x20 || key[i] == 0x7F)
                    s_printf(&x->path, "\\x%02x", (unsigned char)key[i]);
                else s_putn(&x->path, key + i, 1);
            }
            inspect_value(x, v, depth + 1, 0);
            shown++;
        }
        x->path.n = saved;
        if (x->path.p) x->path.p[saved] = '\0';
        return;
    }
    bzon_iter it = bzon_iter_begin(c);
    while (bzon_iter_next(&it, &key, &v)) {
        if (t->type == BZON_ARRAY && shown >= x->items) {
            uint64_t rest = bzon_cursor_count(c) - index;
            printf("%8s %8s  %-30s  ... %llu more element%s\n", "", "", "", (unsigned long long)rest,
                   rest == 1 ? "" : "s");
            break;
        }
        x->path.n = saved;
        if (x->path.p) x->path.p[saved] = '\0';
        if (key) {
            s_putn(&x->path, "/", 1);
            for (const char *p = key; *p; p++) {
                if (*p == '~') s_puts(&x->path, "~0");
                else if (*p == '/') s_puts(&x->path, "~1");
                else s_putn(&x->path, p, 1);
            }
        } else {
            s_printf(&x->path, "/%llu", (unsigned long long)index);
        }
        inspect_value(x, v, depth + 1, key ? (uint16_t)it.index : 0);
        shown++;
        index++;
    }
    x->path.n = saved;
    if (x->path.p) x->path.p[saved] = '\0';
    if (bzon_iter_status(&it) != BZON_OK)
        printf("%8s %8s  %-30s  error: %s\n", "", "", x->path.n ? x->path.p : "/",
               bzon_status_str(bzon_iter_status(&it)));
}

static int cmd_inspect(const args *a, const bzon_almanac *alm) {
    size_t len;
    uint8_t *data = (uint8_t *)read_file(a->input, &len);
    printf("container  %s, %zu bytes\n", a->input, len);
    if (len < BZON_HEADER_SIZE || data[0] != 0x2C || data[1] != 0xB0) {
        printf("header     not a BZON container\n");
        return EXIT_INVALID;
    }
    if (data[2] != BZON_FORMAT_VERSION) {
        printf("header     version %u, but this tool reads version %d\n", data[2], BZON_FORMAT_VERSION);
        return EXIT_INVALID;
    }
    uint8_t flags = data[5];
    unsigned w = 2u + ((flags >> 1) & 3u), iw = (flags & 0x08) ? 2u : 1u;
    bool z = flags & 0x01, crc = flags & 0x10;
    unsigned id = (unsigned)(data[3] | data[4] << 8);
    printf("header     version %u, almanac 0x%04x, flags 0x%02x: W=%u I=%u%s%s\n", data[2], id, flags, w,
           iw, z ? ", compressed" : "", crc ? ", CRC-32" : "");
    if (id != bzon_almanac_id(alm))
        printf("           the given almanac's ID is 0x%04x\n", bzon_almanac_id(alm));
    uint32_t fp = (uint32_t)bzon_get_le(data + BZON_HEADER_FINGERPRINT, 4);
    printf("schema     0x%08x (%s)\n", fp,
           fp == bzon_almanac_fingerprint(alm) ? "matches" : "does NOT match the given almanac");
    if (crc && len >= BZON_HEADER_SIZE + 4) {
        uint32_t stored = (uint32_t)bzon_get_le(data + len - 4, 4);
        printf("checksum   0x%08x (%s)\n", stored,
               stored == bzon_crc32(0, data + BZON_HEADER_SIZE, len - BZON_HEADER_SIZE - 4) ? "matches" : "does NOT match");
    }
    if (z && len >= BZON_HEADER_SIZE + w)
        printf("data       zlib stream of %zu bytes, inflating to %llu; offsets below are in the inflated data\n",
               len - BZON_HEADER_SIZE - w, (unsigned long long)bzon_get_le(data + BZON_HEADER_SIZE, w));

    bzon_decode_opts o;
    memset(&o, 0, sizeof o);
    o.max_uncompressed_size = a->max_size;
    bzon_reader *r;
    bzon_error e;
    if (bzon_reader_open(alm, data, len, &o, NULL, &r, &e) != BZON_OK) {
        report(a->input, &e);
        return EXIT_INVALID;
    }
    printf("\n  offset     size  path                            value\n");
    insp x = { r, a->depth, a->items, { 0 } };
    inspect_value(&x, bzon_root(r), 0, 0);
    free(x.path.p);
    bzon_reader_close(r);

    o.validate = true;
    o.validate_utf8 = a->utf8;
    int rc = 0;
    if (bzon_reader_open(alm, data, len, &o, NULL, &r, &e) == BZON_OK) {
        printf("\nvalid\n");
        bzon_reader_close(r);
    } else {
        printf("\ninvalid: %s (%s%sbyte %llu)\n", e.message, e.path[0] ? "at " : "", e.path[0] ? e.path : "",
               (unsigned long long)e.offset);
        rc = EXIT_INVALID;
    }
    free(data);
    return rc;
}

/* ---- main ---------------------------------------------------------------------------- */

int main(int argc, char **argv) {
    g_prog = "bzon";
    binary_stdio();
    if (argc < 2) { usage(stderr); return EXIT_USAGE; }
    args a;
    memset(&a, 0, sizeof a);
    a.level = -1;
    a.depth = -1;
    a.items = 10;
    a.cmd = argv[1];
    if (!strcmp(a.cmd, "--help") || !strcmp(a.cmd, "-h")) { usage(stdout); return 0; }
    if (!strcmp(a.cmd, "--version")) { printf("bzon %s\n", BZON_TOOLS_VERSION); return 0; }
    static const char *const cmds[] = { "encode", "decode", "get", "inspect", "validate" };
    int which = -1;
    for (int i = 0; i < 5; i++)
        if (!strcmp(a.cmd, cmds[i])) which = i;
    if (which < 0) { usage(stderr); die(EXIT_USAGE, "unknown command %s", a.cmd); }

    const char *pos[3];
    int npos = 0;
    for (int i = 2; i < argc; i++) {
        const char *arg = argv[i];
        bool has_next = i + 1 < argc;
#define NEXT() (has_next ? argv[++i] : (die(EXIT_USAGE, "%s needs a value", arg), (const char *)NULL))
        if (!strcmp(arg, "-a") || !strcmp(arg, "--almanac")) a.almanac = NEXT();
        else if (!strcmp(arg, "-o")) a.output = NEXT();
        else if (!strcmp(arg, "-z") || !strcmp(arg, "--compress")) a.z = true;
        else if (!strcmp(arg, "--level")) a.level = (int)number_arg(arg, NEXT(), 0, 9);
        else if (!strcmp(arg, "--no-checksum")) a.no_checksum = true;
        else if (!strcmp(arg, "--no-value-compression")) a.no_value_z = true;
        else if (!strcmp(arg, "--ignore-unknown")) a.ignore_unknown = true;
        else if (!strcmp(arg, "--pretty")) a.pretty = true;
        else if (!strcmp(arg, "--utf8")) a.utf8 = true;
        else if (!strcmp(arg, "--raw")) a.raw = true;
        else if (!strcmp(arg, "--max-size")) a.max_size = size_arg(arg, NEXT());
        else if (!strcmp(arg, "--depth")) a.depth = number_arg(arg, NEXT(), 0, 100000);
        else if (!strcmp(arg, "--items")) a.items = number_arg(arg, NEXT(), 0, 1000000000);
        else if (arg[0] == '-' && arg[1] && !(which == 2 && npos == 1)) die(EXIT_USAGE, "unknown option %s", arg);
        else if (npos < 3) pos[npos++] = arg;
        else die(EXIT_USAGE, "too many arguments");
#undef NEXT
    }
    int want = which == 2 ? 2 : 1;
    if (npos != want)
        die(EXIT_USAGE, which == 2 ? "get needs an input file and a JSON pointer" : "%s needs one input file", a.cmd);
    a.input = pos[0];
    if (which == 2) a.pointer = pos[1];
    if (!a.almanac) die(EXIT_USAGE, "%s needs -a ALMANAC", a.cmd);

    /* Options that do not apply to the command are mistakes, not silently ignored. */
    bool enc_opts = a.z || a.level >= 0 || a.no_checksum || a.no_value_z || a.ignore_unknown;
    if (enc_opts && which != 0) die(EXIT_USAGE, "-z, --level, --no-checksum, --no-value-compression and "
                                                "--ignore-unknown apply to encode");
    if (a.pretty && which != 1 && which != 2) die(EXIT_USAGE, "--pretty applies to decode and get");
    if (a.raw && which != 2) die(EXIT_USAGE, "--raw applies to get");
    if (a.raw && a.pretty) die(EXIT_USAGE, "--raw and --pretty cannot be combined");
    if ((a.depth >= 0 || a.items != 10) && which != 3) die(EXIT_USAGE, "--depth and --items apply to inspect");
    if (a.utf8 && which == 0) die(EXIT_USAGE, "--utf8 applies to reading (encode always checks UTF-8)");
    if (a.output && (which == 3 || which == 4)) die(EXIT_USAGE, "-o does not apply to %s", a.cmd);

    bzon_almanac *alm = tool_load_almanac(a.almanac);
    int rc;
    switch (which) {
    case 0: rc = cmd_encode(&a, alm); break;
    case 1: rc = cmd_decode(&a, alm); break;
    case 2: rc = cmd_get(&a, alm); break;
    case 3: rc = cmd_inspect(&a, alm); break;
    default: rc = cmd_validate(&a, alm); break;
    }
    bzon_almanac_free(alm);
    return rc;
}
