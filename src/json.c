#include "json.h"

#include <stdio.h>

/* ------------------------------------------------------------------------ */
/* Parser                                                                    */
/* ------------------------------------------------------------------------ */

typedef struct parser {
    const unsigned char *p, *start, *end;
    const bzon_allocator *al;
    bzon_arena *arena;
    bzon_error *err;
    bzon_status status;
    unsigned depth, max_depth;

    /* Shared scratch stacks: children of open arrays/objects are pushed here and
     * moved into the arena when the container closes. */
    json_val   **vals;  size_t nvals, capvals;
    json_member *mems;  size_t nmems, capmems;

    char  *sbuf;  size_t scap;   /* string decoding scratch */
} parser;

static void perr(parser *ps, bzon_status st, const unsigned char *at, const char *what) {
    if (ps->status != BZON_OK) return;
    ps->status = st;
    if (!ps->err) return;
    size_t off = (size_t)(at - ps->start);
    unsigned long line, col;
    bzj_line_col((const char *)ps->start, (size_t)(ps->end - ps->start), off, &line, &col);
    if (st == BZON_E_NOMEM)
        bzon_set_error(ps->err, st, NULL, "out of memory parsing JSON");
    else
        bzon_set_error(ps->err, st, NULL, "JSON line %lu, column %lu: %s", line, col, what);
    ps->err->offset = off;
}

static void *grow(parser *ps, void *ptr, size_t *cap, size_t elem, const unsigned char *at) {
    size_t ncap = *cap ? *cap * 2 : 64;
    if (ncap > SIZE_MAX / elem) { perr(ps, BZON_E_NOMEM, at, ""); return NULL; }
    void *q = ptr ? ps->al->realloc(ps->al->ctx, ptr, *cap * elem, ncap * elem)
                  : ps->al->alloc(ps->al->ctx, ncap * elem);
    if (!q) { perr(ps, BZON_E_NOMEM, at, ""); return NULL; }
    *cap = ncap;
    return q;
}

static void skip_ws(parser *ps) {
    while (ps->p < ps->end && (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r'))
        ps->p++;
}

static json_val *new_val(parser *ps, json_kind kind, const unsigned char *at) {
    json_val *v = (json_val *)bzon_arena_alloc(ps->arena, sizeof *v);
    if (!v) { perr(ps, BZON_E_NOMEM, at, ""); return NULL; }
    memset(v, 0, sizeof *v);
    v->kind = kind;
    v->offset = (size_t)(at - ps->start);
    return v;
}

static int hexval(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool read_hex4(parser *ps, uint32_t *out) {
    if (ps->end - ps->p < 4) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hexval(ps->p[i]);
        if (h < 0) return false;
        v = v << 4 | (uint32_t)h;
    }
    ps->p += 4;
    *out = v;
    return true;
}

static bool sbuf_put(parser *ps, size_t *n, const void *data, size_t len) {
    if (!len) return true;   /* sbuf may still be NULL */
    while (ps->scap - *n < len) {
        void *q = grow(ps, ps->sbuf, &ps->scap, 1, ps->p);
        if (!q) return false;
        ps->sbuf = (char *)q;
    }
    memcpy(ps->sbuf + *n, data, len);
    *n += len;
    return true;
}

/* Parse a string at ps->p (which is at the opening quote) into the arena. */
static bool parse_string(parser *ps, const char **out, size_t *out_len) {
    const unsigned char *open = ps->p++;
    /* Fast path: no escapes. */
    const unsigned char *q = ps->p;
    while (q < ps->end && *q != '"' && *q != '\\' && *q >= 0x20) q++;
    if (q < ps->end && *q == '"') {
        size_t len = (size_t)(q - ps->p);
        if (!bzon_utf8_valid(ps->p, len)) { perr(ps, BZON_E_JSON, open, "string is not valid UTF-8"); return false; }
        char *s = bzon_arena_strdup(ps->arena, (const char *)ps->p, len);
        if (!s) { perr(ps, BZON_E_NOMEM, open, ""); return false; }
        ps->p = q + 1;
        *out = s;
        *out_len = len;
        return true;
    }

    size_t n = 0;
    for (;;) {
        const unsigned char *run = ps->p;
        while (ps->p < ps->end && *ps->p != '"' && *ps->p != '\\' && *ps->p >= 0x20) ps->p++;
        size_t rlen = (size_t)(ps->p - run);
        if (!bzon_utf8_valid(run, rlen)) { perr(ps, BZON_E_JSON, open, "string is not valid UTF-8"); return false; }
        if (!sbuf_put(ps, &n, run, rlen)) return false;
        if (ps->p >= ps->end) { perr(ps, BZON_E_JSON, open, "unterminated string"); return false; }
        unsigned char c = *ps->p;
        if (c == '"') { ps->p++; break; }
        if (c < 0x20) { perr(ps, BZON_E_JSON, ps->p, "control character in string (use an escape)"); return false; }
        /* Backslash escape. */
        const unsigned char *esc = ps->p++;
        if (ps->p >= ps->end) { perr(ps, BZON_E_JSON, open, "unterminated string"); return false; }
        char ch;
        switch (*ps->p++) {
        case '"':  ch = '"';  break;
        case '\\': ch = '\\'; break;
        case '/':  ch = '/';  break;
        case 'b':  ch = '\b'; break;
        case 'f':  ch = '\f'; break;
        case 'n':  ch = '\n'; break;
        case 'r':  ch = '\r'; break;
        case 't':  ch = '\t'; break;
        case 'u': {
            uint32_t cp;
            if (!read_hex4(ps, &cp)) { perr(ps, BZON_E_JSON, esc, "\\u must be followed by 4 hex digits"); return false; }
            if (cp >= 0xDC00 && cp <= 0xDFFF) { perr(ps, BZON_E_JSON, esc, "unpaired low surrogate"); return false; }
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                uint32_t lo;
                if (ps->end - ps->p < 2 || ps->p[0] != '\\' || ps->p[1] != 'u') {
                    perr(ps, BZON_E_JSON, esc, "unpaired high surrogate");
                    return false;
                }
                ps->p += 2;
                if (!read_hex4(ps, &lo)) { perr(ps, BZON_E_JSON, esc, "\\u must be followed by 4 hex digits"); return false; }
                if (lo < 0xDC00 || lo > 0xDFFF) { perr(ps, BZON_E_JSON, esc, "unpaired high surrogate"); return false; }
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            }
            unsigned char u[4];
            size_t ulen;
            if (cp < 0x80)        { u[0] = (unsigned char)cp; ulen = 1; }
            else if (cp < 0x800)  { u[0] = (unsigned char)(0xC0 | cp >> 6);
                                    u[1] = (unsigned char)(0x80 | (cp & 0x3F)); ulen = 2; }
            else if (cp < 0x10000){ u[0] = (unsigned char)(0xE0 | cp >> 12);
                                    u[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
                                    u[2] = (unsigned char)(0x80 | (cp & 0x3F)); ulen = 3; }
            else                  { u[0] = (unsigned char)(0xF0 | cp >> 18);
                                    u[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
                                    u[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
                                    u[3] = (unsigned char)(0x80 | (cp & 0x3F)); ulen = 4; }
            if (!sbuf_put(ps, &n, u, ulen)) return false;
            continue;
        }
        default:
            perr(ps, BZON_E_JSON, esc, "invalid escape sequence");
            return false;
        }
        if (!sbuf_put(ps, &n, &ch, 1)) return false;
    }
    char *s = bzon_arena_strdup(ps->arena, ps->sbuf ? ps->sbuf : "", n);
    if (!s) { perr(ps, BZON_E_NOMEM, open, ""); return false; }
    *out = s;
    *out_len = n;
    return true;
}

static bool is_digit(unsigned char c) { return c >= '0' && c <= '9'; }

static json_val *parse_number(parser *ps) {
    const unsigned char *s = ps->p;
    bool integer = true;
    if (ps->p < ps->end && *ps->p == '-') ps->p++;
    if (ps->p >= ps->end || !is_digit(*ps->p)) { perr(ps, BZON_E_JSON, s, "invalid number"); return NULL; }
    if (*ps->p == '0') {
        ps->p++;
        if (ps->p < ps->end && is_digit(*ps->p)) { perr(ps, BZON_E_JSON, s, "numbers must not have leading zeros"); return NULL; }
    } else {
        while (ps->p < ps->end && is_digit(*ps->p)) ps->p++;
    }
    if (ps->p < ps->end && *ps->p == '.') {
        integer = false;
        ps->p++;
        if (ps->p >= ps->end || !is_digit(*ps->p)) { perr(ps, BZON_E_JSON, s, "invalid number: digit expected after '.'"); return NULL; }
        while (ps->p < ps->end && is_digit(*ps->p)) ps->p++;
    }
    if (ps->p < ps->end && (*ps->p == 'e' || *ps->p == 'E')) {
        integer = false;
        ps->p++;
        if (ps->p < ps->end && (*ps->p == '+' || *ps->p == '-')) ps->p++;
        if (ps->p >= ps->end || !is_digit(*ps->p)) { perr(ps, BZON_E_JSON, s, "invalid number: digit expected in exponent"); return NULL; }
        while (ps->p < ps->end && is_digit(*ps->p)) ps->p++;
    }
    json_val *v = new_val(ps, JSON_NUMBER, s);
    if (!v) return NULL;
    v->is_integer = integer;
    v->u.str.len = (size_t)(ps->p - s);
    v->u.str.s = bzon_arena_strdup(ps->arena, (const char *)s, v->u.str.len);
    if (!v->u.str.s) { perr(ps, BZON_E_NOMEM, s, ""); return NULL; }
    return v;
}

static bool literal(parser *ps, const char *word) {
    size_t n = strlen(word);
    if ((size_t)(ps->end - ps->p) < n || memcmp(ps->p, word, n) != 0) return false;
    ps->p += n;
    return true;
}

static json_val *parse_value(parser *ps);

static json_val *parse_array(parser *ps) {
    const unsigned char *open = ps->p++;
    json_val *v = new_val(ps, JSON_ARRAY, open);
    if (!v) return NULL;
    size_t base = ps->nvals;
    skip_ws(ps);
    if (ps->p < ps->end && *ps->p == ']') { ps->p++; return v; }
    for (;;) {
        json_val *item = parse_value(ps);
        if (!item) return NULL;
        if (ps->nvals == ps->capvals) {
            void *q = grow(ps, ps->vals, &ps->capvals, sizeof *ps->vals, ps->p);
            if (!q) return NULL;
            ps->vals = (json_val **)q;
        }
        ps->vals[ps->nvals++] = item;
        skip_ws(ps);
        if (ps->p < ps->end && *ps->p == ',') { ps->p++; continue; }
        if (ps->p < ps->end && *ps->p == ']') { ps->p++; break; }
        perr(ps, BZON_E_JSON, ps->p, ps->p < ps->end ? "expected ',' or ']'" : "unterminated array");
        return NULL;
    }
    size_t count = ps->nvals - base;
    json_val **items = (json_val **)bzon_arena_alloc(ps->arena, count * sizeof *items);
    if (!items) { perr(ps, BZON_E_NOMEM, open, ""); return NULL; }
    memcpy(items, ps->vals + base, count * sizeof *items);
    ps->nvals = base;
    v->u.arr.items = items;
    v->u.arr.count = count;
    return v;
}

static json_val *parse_object(parser *ps) {
    const unsigned char *open = ps->p++;
    json_val *v = new_val(ps, JSON_OBJECT, open);
    if (!v) return NULL;
    size_t base = ps->nmems;
    skip_ws(ps);
    if (ps->p < ps->end && *ps->p == '}') { ps->p++; return v; }
    for (;;) {
        skip_ws(ps);
        if (ps->p >= ps->end || *ps->p != '"') {
            perr(ps, BZON_E_JSON, ps->p, ps->p < ps->end ? "expected a string key" : "unterminated object");
            return NULL;
        }
        json_member m;
        m.key_offset = (size_t)(ps->p - ps->start);
        if (!parse_string(ps, &m.key, &m.key_len)) return NULL;
        skip_ws(ps);
        if (ps->p >= ps->end || *ps->p != ':') { perr(ps, BZON_E_JSON, ps->p, "expected ':' after key"); return NULL; }
        ps->p++;
        m.val = parse_value(ps);
        if (!m.val) return NULL;
        if (ps->nmems == ps->capmems) {
            void *q = grow(ps, ps->mems, &ps->capmems, sizeof *ps->mems, ps->p);
            if (!q) return NULL;
            ps->mems = (json_member *)q;
        }
        ps->mems[ps->nmems++] = m;
        skip_ws(ps);
        if (ps->p < ps->end && *ps->p == ',') { ps->p++; continue; }
        if (ps->p < ps->end && *ps->p == '}') { ps->p++; break; }
        perr(ps, BZON_E_JSON, ps->p, ps->p < ps->end ? "expected ',' or '}'" : "unterminated object");
        return NULL;
    }
    size_t count = ps->nmems - base;
    json_member *mems = (json_member *)bzon_arena_alloc(ps->arena, count * sizeof *mems);
    if (!mems) { perr(ps, BZON_E_NOMEM, open, ""); return NULL; }
    memcpy(mems, ps->mems + base, count * sizeof *mems);
    ps->nmems = base;
    v->u.obj.members = mems;
    v->u.obj.count = count;
    return v;
}

static json_val *parse_value(parser *ps) {
    skip_ws(ps);
    if (ps->p >= ps->end) { perr(ps, BZON_E_JSON, ps->p, "unexpected end of input"); return NULL; }
    const unsigned char *at = ps->p;
    switch (*ps->p) {
    case '{':
    case '[': {
        if (ps->depth >= ps->max_depth) {
            perr(ps, BZON_E_LIMIT, at, "nesting is too deep");
            return NULL;
        }
        ps->depth++;
        json_val *v = *ps->p == '{' ? parse_object(ps) : parse_array(ps);
        ps->depth--;
        return v;
    }
    case '"': {
        json_val *v = new_val(ps, JSON_STRING, at);
        if (!v || !parse_string(ps, &v->u.str.s, &v->u.str.len)) return NULL;
        return v;
    }
    case 't': if (literal(ps, "true"))  return new_val(ps, JSON_TRUE, at);  break;
    case 'f': if (literal(ps, "false")) return new_val(ps, JSON_FALSE, at); break;
    case 'n': if (literal(ps, "null"))  return new_val(ps, JSON_NULL, at);  break;
    default:
        if (*ps->p == '-' || is_digit(*ps->p)) return parse_number(ps);
        break;
    }
    perr(ps, BZON_E_JSON, at, "unexpected character");
    return NULL;
}

bzon_status bzj_parse(const char *text, size_t len, const bzon_allocator *al, unsigned max_depth,
                       json_doc *doc, bzon_error *err) {
    bzon_arena_init(&doc->arena, al);
    doc->root = NULL;
    parser ps;
    memset(&ps, 0, sizeof ps);
    ps.start = ps.p = (const unsigned char *)text;
    ps.end = ps.start + len;
    ps.al = al;
    ps.arena = &doc->arena;
    ps.err = err;
    ps.max_depth = max_depth;

    if (len >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) ps.p += 3;   /* BOM */
    json_val *root = parse_value(&ps);
    if (root) {
        skip_ws(&ps);
        if (ps.p != ps.end) perr(&ps, BZON_E_JSON, ps.p, "unexpected content after the JSON value");
    }
    if (ps.vals) al->free(al->ctx, ps.vals, ps.capvals * sizeof *ps.vals);
    if (ps.mems) al->free(al->ctx, ps.mems, ps.capmems * sizeof *ps.mems);
    if (ps.sbuf) al->free(al->ctx, ps.sbuf, ps.scap);
    if (ps.status != BZON_OK) {
        bzon_arena_free(&doc->arena);
        return ps.status;
    }
    doc->root = root;
    return BZON_OK;
}

void bzj_doc_free(json_doc *doc) {
    bzon_arena_free(&doc->arena);
    doc->root = NULL;
}

const json_member *bzj_find(const json_val *obj, const char *key) {
    if (!obj || obj->kind != JSON_OBJECT) return NULL;
    size_t n = strlen(key);
    for (size_t i = 0; i < obj->u.obj.count; i++) {
        const json_member *m = &obj->u.obj.members[i];
        if (m->key_len == n && memcmp(m->key, key, n) == 0) return m;
    }
    return NULL;
}

bool bzj_to_u64(const json_val *v, uint64_t *out) {
    if (v->kind != JSON_NUMBER || !v->is_integer || v->u.str.s[0] == '-') return false;
    uint64_t x = 0;
    for (const char *p = v->u.str.s; *p; p++) {
        unsigned d = (unsigned)(*p - '0');
        if (x > (UINT64_MAX - d) / 10) return false;
        x = x * 10 + d;
    }
    *out = x;
    return true;
}

bool bzj_to_s64(const json_val *v, int64_t *out) {
    if (v->kind != JSON_NUMBER || !v->is_integer) return false;
    const char *p = v->u.str.s;
    bool neg = *p == '-';
    if (neg) p++;
    uint64_t x = 0, limit = neg ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
    for (; *p; p++) {
        unsigned d = (unsigned)(*p - '0');
        if (x > (limit - d) / 10) return false;
        x = x * 10 + d;
    }
    *out = neg ? (x == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(int64_t)x) : (int64_t)x;
    return true;
}

const json_val *bzj_pointer(const json_val *root, const char *ptr, bool *complete) {
    const json_val *v = root;
    *complete = true;
    char seg[256];
    while (v && *ptr == '/') {
        ptr++;
        size_t n = 0;
        while (*ptr && *ptr != '/') {
            char c = *ptr++;
            if (c == '~' && *ptr == '0') { c = '~'; ptr++; }
            else if (c == '~' && *ptr == '1') { c = '/'; ptr++; }
            if (n + 1 >= sizeof seg) { *complete = false; return v; }
            seg[n++] = c;
        }
        seg[n] = '\0';
        const json_val *next = NULL;
        if (v->kind == JSON_OBJECT) {
            /* Last match: paths in error messages that name a duplicated key should
             * point at the duplicate. Valid almanacs and data have unique keys. */
            for (size_t i = v->u.obj.count; i-- > 0;) {
                const json_member *m = &v->u.obj.members[i];
                if (m->key_len == n && memcmp(m->key, seg, n) == 0) { next = m->val; break; }
            }
        } else if (v->kind == JSON_ARRAY && n > 0 && n < 19) {
            size_t idx = 0;
            bool digits = true;
            for (size_t i = 0; i < n; i++) {
                if (seg[i] < '0' || seg[i] > '9') { digits = false; break; }
                idx = idx * 10 + (size_t)(seg[i] - '0');
            }
            if (digits && idx < v->u.arr.count) next = v->u.arr.items[idx];
        }
        if (!next) { *complete = false; return v; }
        v = next;
    }
    if (*ptr) *complete = false;
    return v;
}

void bzj_line_col(const char *text, size_t len, size_t offset, unsigned long *line, unsigned long *col) {
    unsigned long l = 1;
    size_t line_start = 0;
    if (offset > len) offset = len;
    for (size_t i = 0; i < offset; i++) {
        if (text[i] == '\n') { l++; line_start = i + 1; }
    }
    *line = l;
    *col = (unsigned long)(offset - line_start) + 1;
}

/* ------------------------------------------------------------------------ */
/* Writer                                                                    */
/* ------------------------------------------------------------------------ */

void bzj_writer_init(json_writer *w, bzon_buffer *buf, bool pretty) {
    memset(w, 0, sizeof *w);
    w->buf = buf;
    w->pretty = pretty;
    w->ok = true;
}

static void put(json_writer *w, const char *s, size_t n) {
    if (w->ok && !bzon_buf_append(w->buf, s, n)) w->ok = false;
}

static void newline_indent(json_writer *w, unsigned depth) {
    if (!w->pretty) return;
    put(w, "\n", 1);
    for (unsigned i = 0; i < depth; i++) put(w, "  ", 2);
}

static bool level_has_items(const json_writer *w, unsigned d) {
    return (w->has_items[d / 8] >> (d % 8)) & 1u;
}

static void set_level(json_writer *w, unsigned d, bool v) {
    if (v) w->has_items[d / 8] = (uint8_t)(w->has_items[d / 8] | (1u << (d % 8)));
    else   w->has_items[d / 8] = (uint8_t)(w->has_items[d / 8] & ~(1u << (d % 8)));
}

/* Separator before a value or key at the current level. */
static void before_item(json_writer *w) {
    if (w->after_key) { w->after_key = false; return; }
    if (w->depth == 0) return;
    if (level_has_items(w, w->depth)) put(w, ",", 1);
    set_level(w, w->depth, true);
    newline_indent(w, w->depth);
}

static void begin(json_writer *w, char c) {
    before_item(w);
    if (w->depth + 1 >= JSON_WRITER_MAX_DEPTH) { w->ok = false; return; }
    put(w, &c, 1);
    w->depth++;
    set_level(w, w->depth, false);
}

static void end(json_writer *w, char c) {
    if (w->depth == 0) { w->ok = false; return; }
    bool items = level_has_items(w, w->depth);
    w->depth--;
    if (items) newline_indent(w, w->depth);
    put(w, &c, 1);
}

void bzj_begin_object(json_writer *w) { begin(w, '{'); }
void bzj_end_object(json_writer *w)   { end(w, '}'); }
void bzj_begin_array(json_writer *w)  { begin(w, '['); }
void bzj_end_array(json_writer *w)    { end(w, ']'); }

static void put_quoted(json_writer *w, const char *s, size_t len) {
    static const char hex[] = "0123456789abcdef";
    put(w, "\"", 1);
    size_t run = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        const char *esc = NULL;
        char u[7];
        if (c == '"') esc = "\\\"";
        else if (c == '\\') esc = "\\\\";
        else if (c == '\n') esc = "\\n";
        else if (c == '\r') esc = "\\r";
        else if (c == '\t') esc = "\\t";
        else if (c == '\b') esc = "\\b";
        else if (c == '\f') esc = "\\f";
        else if (c < 0x20 || c == 0x7F) {
            u[0] = '\\'; u[1] = 'u'; u[2] = '0'; u[3] = '0';
            u[4] = hex[c >> 4]; u[5] = hex[c & 15]; u[6] = '\0';
            esc = u;
        }
        if (esc) {
            put(w, s + run, i - run);
            put(w, esc, strlen(esc));
            run = i + 1;
        }
    }
    put(w, s + run, len - run);
    put(w, "\"", 1);
}

void bzj_key(json_writer *w, const char *key, size_t len) {
    before_item(w);
    put_quoted(w, key, len);
    put(w, w->pretty ? ": " : ":", w->pretty ? 2 : 1);
    w->after_key = true;
}

void bzj_string(json_writer *w, const char *s, size_t len) {
    before_item(w);
    put_quoted(w, s, len);
}

void bzj_u64(json_writer *w, uint64_t v) {
    char num[24];
    int n = snprintf(num, sizeof num, "%llu", (unsigned long long)v);
    before_item(w);
    put(w, num, (size_t)n);
}

void bzj_s64(json_writer *w, int64_t v) {
    char num[24];
    int n = snprintf(num, sizeof num, "%lld", (long long)v);
    before_item(w);
    put(w, num, (size_t)n);
}

void bzj_bool(json_writer *w, bool v) {
    before_item(w);
    put(w, v ? "true" : "false", v ? 4 : 5);
}

void bzj_number(json_writer *w, const char *text, size_t len) {
    before_item(w);
    put(w, text, len);
}

void bzj_base64(json_writer *w, const void *data, size_t len) {
    before_item(w);
    size_t n = bzon_base64_encoded_len(len);
    if (!w->ok || n > SIZE_MAX - 2 || !bzon_buf_reserve(w->buf, n + 2)) {
        w->ok = false;
        return;
    }
    uint8_t *p = w->buf->data + w->buf->size;
    p[0] = '"';
    bzon_base64_encode(data, len, (char *)p + 1);
    p[n + 1] = '"';
    w->buf->size += n + 2;
}

void bzj_null(json_writer *w) {
    before_item(w);
    put(w, "null", 4);
}

void bzj_finish(json_writer *w) {
    if (w->pretty) put(w, "\n", 1);
}

void bzj_error_position(bzon_error *err, const char *text, size_t len) {
    if (!err) return;
    unsigned long line, col;
    bzj_line_col(text, len, (size_t)err->offset, &line, &col);
    char msg[sizeof err->message];
    int n = snprintf(msg, sizeof msg, "line %lu, column %lu: ", line, col);
    size_t at = n < 0 ? 0 : (size_t)n;   /* the prefix always fits */
    size_t rest = strlen(err->message);
    if (rest > sizeof msg - 1 - at) rest = sizeof msg - 1 - at;
    memcpy(msg + at, err->message, rest);
    memset(msg + at + rest, 0, sizeof msg - at - rest);
    memcpy(err->message, msg, sizeof msg);
}
