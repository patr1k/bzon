#include "common.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

const char *g_prog = "bzon";

void binary_stdio(void) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
}

void die(int code, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s: error: ", g_prog);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(code);
}

void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) die(EXIT_FAILURE, "out of memory");
    return q;
}

void s_putn(str *s, const char *t, size_t n) {
    if (s->n + n + 1 > s->cap) {
        size_t cap = s->cap ? s->cap : 64;
        while (cap < s->n + n + 1) cap *= 2;
        s->p = (char *)xrealloc(s->p, cap);
        s->cap = cap;
    }
    if (n) memcpy(s->p + s->n, t, n);
    s->n += n;
    s->p[s->n] = '\0';
}

void s_puts(str *s, const char *t) { s_putn(s, t, strlen(t)); }

void s_printf(str *s, const char *fmt, ...) {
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

char *s_dup(const char *t) {
    str s = { 0 };
    s_puts(&s, t);
    return s.p;
}

char *read_file(const char *path, size_t *len) {
    bool std = strcmp(path, "-") == 0;
    FILE *f = std ? stdin : fopen(path, "rb");
    if (!f) die(1, "cannot open %s: %s", path, strerror(errno));
    str s = { 0 };
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s_putn(&s, buf, n);
    bool bad = ferror(f) != 0;
    if (!std) fclose(f);
    if (bad) die(1, "cannot read %s", path);
    if (!s.p) s_putn(&s, "", 0);
    *len = s.n;
    return s.p;
}

void write_file(const char *path, const void *data, size_t len) {
    if (strcmp(path, "-") == 0) {
        if (fwrite(data, 1, len, stdout) != len || fflush(stdout) != 0) die(EXIT_FAILURE, "cannot write output");
        return;
    }
    FILE *f = fopen(path, "wb");
    if (!f) die(EXIT_FAILURE, "cannot create %s: %s", path, strerror(errno));
    bool ok = fwrite(data, 1, len, f) == len;
    ok = fclose(f) == 0 && ok;
    if (!ok) {
        remove(path);
        die(EXIT_FAILURE, "cannot write %s", path);
    }
}

const char *base_name(const char *path) {
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') b = p + 1;
    return b;
}

const char *extension(const char *path) {
    const char *b = base_name(path), *dot = strrchr(b, '.');
    return dot ? dot : "";
}

bool ends_with(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcmp(s + a - b, suffix) == 0;
}

void line_col(const char *text, size_t len, uint64_t offset, unsigned *line, unsigned *col) {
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

void report_text_error(const char *file, const char *text, size_t len, const bzon_error *e) {
    unsigned line, col;
    line_col(text, len, e->offset, &line, &col);
    const char *msg = e->message;
    unsigned ml, mc;
    int skip = 0;
    if (sscanf(msg, "line %u, column %u: %n", &ml, &mc, &skip) == 2 && skip > 0) msg += skip;
    fprintf(stderr, "%s:%u:%u: error: %s", file, line, col, msg);
    if (e->path[0]) fprintf(stderr, " (at %s)", e->path);
    fputc('\n', stderr);
}

uint64_t tool_size_arg(const char *opt, const char *v) {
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
        die(2, "%s needs a size such as 1000000, 500M or 4G", opt);
    return n << shift;
}

const char *const tool_type_names[] = {
    "bool", "u8", "s8", "u16", "s16", "u32", "s32", "u64", "s64", "f16", "f32", "f64",
    "enum", "string", "blob", "array", "object", "$ref", "map"
};

bool tool_map_key_text(bzon_cursor key, char num[24], const char **text, size_t *len) {
    bzon_type t = bzon_cursor_type(key);
    if (t == BZON_STRING) return bzon_cursor_string(key, text, len) == BZON_OK;
    if (t == BZON_ENUM) {
        if (bzon_cursor_enum(key, NULL, text) != BZON_OK) return false;
        *len = strlen(*text);
        return true;
    }
    int64_t i;
    uint64_t u;
    int n;
    if (bzon_cursor_uint(key, &u) == BZON_OK) n = snprintf(num, 24, "%llu", (unsigned long long)u);
    else if (bzon_cursor_int(key, &i) == BZON_OK) n = snprintf(num, 24, "%lld", (long long)i);
    else return false;
    *text = num;
    *len = (size_t)n;
    return true;
}

void tool_preview(str *out, const uint8_t *p, size_t n, size_t max) {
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

bzon_almanac *tool_load_almanac(const char *path) {
    size_t len;
    char *text = read_file(path, &len);
    bzon_almanac *a = NULL;
    bzon_error err;
    if (len >= 4 && memcmp(text, "BZAL", 4) == 0) {
        if (bzon_almanac_load(text, len, 0, NULL, &a, &err) != BZON_OK) {
            fprintf(stderr, "%s: error: %s\n", path, err.message);
            exit(1);
        }
    } else if (bzon_almanac_from_json(text, len, NULL, &a, &err) != BZON_OK) {
        report_text_error(path, text, len, &err);
        exit(1);
    }
    free(text);
    return a;
}
