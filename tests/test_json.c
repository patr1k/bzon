/* Milestone 2: internal JSON parser and writer. */
#include "json.h"
#include "test.h"

static json_val *parse_ok(json_doc *doc, const char *text) {
    bzon_error err;
    memset(&err, 0, sizeof err);
    bzon_status st = json_parse(text, strlen(text), bzon_default_allocator(), JSON_DEFAULT_MAX_DEPTH, doc, &err);
    if (st != BZON_OK) {
        fprintf(stderr, "  parse of %s failed: %s\n", text, err.message);
        return NULL;
    }
    return doc->root;
}

/* Expect a parse failure with `status` at byte `offset`. */
static int parse_fails(const char *text, size_t len, bzon_status status, size_t offset) {
    json_doc doc;
    bzon_error err;
    memset(&err, 0, sizeof err);
    bzon_status st = json_parse(text, len, bzon_default_allocator(), 8, &doc, &err);
    int ok = st == status && err.status == status && err.offset == offset && doc.root == NULL;
    if (!ok)
        fprintf(stderr, "  input %.*s: expected %s at %zu, got %s at %llu (%s)\n", (int)len, text,
                bzon_status_str(status), offset, bzon_status_str(st), (unsigned long long)err.offset,
                err.message);
    if (st == BZON_OK) json_doc_free(&doc);
    return ok;
}
#define FAILS(text, status, offset) CHECK(parse_fails(text, sizeof(text) - 1, status, offset))

/* Write a parsed tree back out (numbers verbatim). */
static void write_val(json_writer *w, const json_val *v) {
    switch (v->kind) {
    case JSON_NULL:  json_null(w); break;
    case JSON_FALSE: json_bool(w, false); break;
    case JSON_TRUE:  json_bool(w, true); break;
    case JSON_NUMBER: {
        /* No raw-number writer yet; integers round-trip through s64/u64. */
        int64_t s;
        uint64_t u;
        if (json_to_s64(v, &s)) json_s64(w, s);
        else if (json_to_u64(v, &u)) json_u64(w, u);
        else json_string(w, "?", 1);
        break;
    }
    case JSON_STRING: json_string(w, v->u.str.s, v->u.str.len); break;
    case JSON_ARRAY:
        json_begin_array(w);
        for (size_t i = 0; i < v->u.arr.count; i++) write_val(w, v->u.arr.items[i]);
        json_end_array(w);
        break;
    case JSON_OBJECT:
        json_begin_object(w);
        for (size_t i = 0; i < v->u.obj.count; i++) {
            json_key(w, v->u.obj.members[i].key, v->u.obj.members[i].key_len);
            write_val(w, v->u.obj.members[i].val);
        }
        json_end_object(w);
        break;
    }
}

static char *write_tree(const json_val *v, bool pretty, bzon_buffer *buf) {
    json_writer w;
    buf->size = 0;
    json_writer_init(&w, buf, pretty);
    write_val(&w, v);
    json_finish(&w);
    if (!w.ok || !bzon_buf_putc(buf, '\0')) return NULL;
    return (char *)buf->data;
}

/* ------------------------------------------------------------------------ */

static void test_structure_and_order(void) {
    json_doc doc;
    json_val *v = parse_ok(&doc, " {\"b\": [1, true, null], \"a\": {}, \"b\": \"x\"} ");
    CHECK(v);
    CHECK_EQ(v->kind, JSON_OBJECT);
    CHECK_EQ(v->offset, 1);
    CHECK_EQ(v->u.obj.count, 3);                 /* duplicates are kept... */
    CHECK_STR(v->u.obj.members[0].key, "b");
    CHECK_STR(v->u.obj.members[1].key, "a");
    CHECK_STR(v->u.obj.members[2].key, "b");     /* ...in document order */
    CHECK_EQ(v->u.obj.members[0].key_offset, 2);
    const json_val *arr = v->u.obj.members[0].val;
    CHECK_EQ(arr->kind, JSON_ARRAY);
    CHECK_EQ(arr->offset, 7);
    CHECK_EQ(arr->u.arr.count, 3);
    CHECK_EQ(arr->u.arr.items[0]->kind, JSON_NUMBER);
    CHECK_EQ(arr->u.arr.items[1]->kind, JSON_TRUE);
    CHECK_EQ(arr->u.arr.items[2]->kind, JSON_NULL);
    CHECK_EQ(arr->u.arr.items[2]->offset, 17);
    CHECK_EQ(v->u.obj.members[1].val->u.obj.count, 0);
    CHECK(json_find(v, "b") == &v->u.obj.members[0]);   /* first match */
    CHECK(json_find(v, "zz") == NULL);
    json_doc_free(&doc);

    CHECK(parse_ok(&doc, "\xEF\xBB\xBF[]"));     /* BOM is skipped */
    json_doc_free(&doc);
    CHECK(parse_ok(&doc, "\"top-level string\""));
    json_doc_free(&doc);
}

static void test_strings(void) {
    json_doc doc;
    json_val *v = parse_ok(&doc, "[\"a\\\"b\\\\c\\/d\\b\\f\\n\\r\\t\", \"\\u00e9\\u20AC\", \"\\ud83d\\ude00\", "
                                 "\"nul\\u0000here\", \"caf\xC3\xA9\"]");
    CHECK(v);
    CHECK_STR(v->u.arr.items[0]->u.str.s, "a\"b\\c/d\b\f\n\r\t");
    CHECK_STR(v->u.arr.items[1]->u.str.s, "\xC3\xA9\xE2\x82\xAC");
    CHECK_STR(v->u.arr.items[2]->u.str.s, "\xF0\x9F\x98\x80");
    CHECK_EQ(v->u.arr.items[3]->u.str.len, 8);
    CHECK(memcmp(v->u.arr.items[3]->u.str.s, "nul\0here", 9) == 0);
    CHECK_STR(v->u.arr.items[4]->u.str.s, "caf\xC3\xA9");
    json_doc_free(&doc);

    FAILS("\"abc", BZON_E_JSON, 0);
    FAILS("\"a\\x\"", BZON_E_JSON, 2);
    FAILS("\"a\\u12g4\"", BZON_E_JSON, 2);
    FAILS("\"\\ud800\"", BZON_E_JSON, 1);            /* unpaired high surrogate */
    FAILS("\"\\ud800\\u0041\"", BZON_E_JSON, 1);
    FAILS("\"\\udc00\"", BZON_E_JSON, 1);            /* unpaired low surrogate */
    FAILS("\"tab\there\"", BZON_E_JSON, 4);          /* raw control character */
    FAILS("\"\xC0\x80\"", BZON_E_JSON, 0);           /* overlong NUL */
    FAILS("\"\xED\xA0\x80\"", BZON_E_JSON, 0);       /* encoded surrogate */
    FAILS("\"\xF5\x80\x80\x80\"", BZON_E_JSON, 0);   /* above U+10FFFF */
    FAILS("\"\xE2\x82\"", BZON_E_JSON, 0);           /* truncated sequence */
    FAILS("\"\\n\xFF\"", BZON_E_JSON, 0);            /* invalid byte on the slow path */
}

static void test_numbers(void) {
    json_doc doc;
    json_val *v = parse_ok(&doc, "[0, -0, 12, -7, 1.5, 2e10, -3.25E-2, 18446744073709551615, "
                                 "18446744073709551616, -9223372036854775808, -9223372036854775809, 1.0]");
    CHECK(v);
    json_val **it = v->u.arr.items;
    uint64_t u;
    int64_t s;
    CHECK(it[0]->is_integer && json_to_u64(it[0], &u) && u == 0);
    CHECK(json_to_s64(it[1], &s) && s == 0);
    CHECK(!json_to_u64(it[1], &u));                  /* "-0" is negative for u64 purposes */
    CHECK(json_to_u64(it[2], &u) && u == 12);
    CHECK(json_to_s64(it[3], &s) && s == -7);
    CHECK(!it[4]->is_integer && !json_to_u64(it[4], &u));
    CHECK(!it[5]->is_integer);
    CHECK_STR(it[6]->u.str.s, "-3.25E-2");           /* source text is kept */
    CHECK(json_to_u64(it[7], &u) && u == UINT64_MAX);
    CHECK(!json_to_s64(it[7], &s));
    CHECK(!json_to_u64(it[8], &u));                  /* 2^64 overflows */
    CHECK(json_to_s64(it[9], &s) && s == INT64_MIN);
    CHECK(!json_to_s64(it[10], &s));
    CHECK(!it[11]->is_integer && !json_to_u64(it[11], &u));
    json_doc_free(&doc);

    FAILS("01", BZON_E_JSON, 0);
    FAILS("-", BZON_E_JSON, 0);
    FAILS("1.", BZON_E_JSON, 0);
    FAILS(".5", BZON_E_JSON, 0);
    FAILS("1e", BZON_E_JSON, 0);
    FAILS("+1", BZON_E_JSON, 0);
    FAILS("NaN", BZON_E_JSON, 0);
    FAILS("[Infinity]", BZON_E_JSON, 1);
}

static void test_syntax_errors(void) {
    FAILS("", BZON_E_JSON, 0);
    FAILS("   ", BZON_E_JSON, 3);
    FAILS("[1,]", BZON_E_JSON, 3);
    FAILS("[1 2]", BZON_E_JSON, 3);
    FAILS("{\"a\":1,}", BZON_E_JSON, 7);
    FAILS("{\"a\" 1}", BZON_E_JSON, 5);
    FAILS("{a:1}", BZON_E_JSON, 1);
    FAILS("{\"a\":1", BZON_E_JSON, 6);
    FAILS("[1", BZON_E_JSON, 2);
    FAILS("{} x", BZON_E_JSON, 3);
    FAILS("// c\n{}", BZON_E_JSON, 0);
    FAILS("tru", BZON_E_JSON, 0);
    FAILS("nul", BZON_E_JSON, 0);
    FAILS("[1]\0", BZON_E_JSON, 3);                  /* embedded NUL after the value */

    /* Messages carry line and column. */
    json_doc doc;
    bzon_error err;
    const char *text = "{\n  \"a\": 1,\n  \"b\": ]\n}";
    CHECK_EQ(json_parse(text, strlen(text), bzon_default_allocator(), 8, &doc, &err), BZON_E_JSON);
    CHECK_EQ(err.offset, 19);
    CHECK(strstr(err.message, "line 3, column 8") != NULL);
    unsigned long line, col;
    json_line_col(text, strlen(text), 0, &line, &col);
    CHECK(line == 1 && col == 1);
}

static void test_depth_limit(void) {
    char text[64];
    memset(text, '[', 8);
    memset(text + 8, ']', 8);
    json_doc doc;
    bzon_error err;
    CHECK_EQ(json_parse(text, 16, bzon_default_allocator(), 8, &doc, &err), BZON_OK);
    json_doc_free(&doc);
    memset(text, '[', 9);
    memset(text + 9, ']', 9);
    CHECK_EQ(json_parse(text, 18, bzon_default_allocator(), 8, &doc, &err), BZON_E_LIMIT);
    CHECK_EQ(err.offset, 8);
}

static void test_pointer(void) {
    json_doc doc;
    json_val *v = parse_ok(&doc, "{\"a/b\": {\"m~n\": [10, 20, {\"\": 5}]}, \"x\": 1}");
    CHECK(v);
    bool complete;
    const json_val *r = json_pointer(v, "", &complete);
    CHECK(r == v && complete);
    r = json_pointer(v, "/a~1b/m~0n/1", &complete);
    CHECK(complete && r->kind == JSON_NUMBER && strcmp(r->u.str.s, "20") == 0);
    r = json_pointer(v, "/a~1b/m~0n/2/", &complete);
    CHECK(complete && strcmp(r->u.str.s, "5") == 0);
    r = json_pointer(v, "/a~1b/m~0n/9", &complete);
    CHECK(!complete && r->kind == JSON_ARRAY);       /* deepest value reached */
    r = json_pointer(v, "/nope/deeper", &complete);
    CHECK(!complete && r == v);
    json_doc_free(&doc);
}

static void test_writer(void) {
    bzon_buffer buf = { 0 };
    json_doc doc;
    json_val *v = parse_ok(&doc, "{\"k\":[1,-2,{}],\"e\":[],\"s\":\"q\\\"\\\\\\n\\u0001\\u007f\xC3\xA9\",\"t\":true,\"n\":null}");
    CHECK(v);
    CHECK_STR(write_tree(v, false, &buf),
              "{\"k\":[1,-2,{}],\"e\":[],\"s\":\"q\\\"\\\\\\n\\u0001\\u007f\xC3\xA9\",\"t\":true,\"n\":null}");
    CHECK_STR(write_tree(v, true, &buf),
              "{\n"
              "  \"k\": [\n"
              "    1,\n"
              "    -2,\n"
              "    {}\n"
              "  ],\n"
              "  \"e\": [],\n"
              "  \"s\": \"q\\\"\\\\\\n\\u0001\\u007f\xC3\xA9\",\n"
              "  \"t\": true,\n"
              "  \"n\": null\n"
              "}\n");
    json_doc_free(&doc);

    /* The writer appends; a NUL inside a string is escaped. */
    buf.size = 0;
    CHECK(bzon_buf_puts(&buf, "pre:"));
    json_writer w;
    json_writer_init(&w, &buf, false);
    json_string(&w, "a\0b", 3);
    json_u64(&w, UINT64_MAX);           /* invalid as a document, fine for the test */
    CHECK(w.ok);
    CHECK(bzon_buf_putc(&buf, '\0'));
    CHECK_STR((const char *)buf.data, "pre:\"a\\u0000b\"18446744073709551615");

    /* Unbalanced end is reported. */
    json_writer_init(&w, &buf, false);
    json_end_array(&w);
    CHECK(!w.ok);
    bzon_buffer_free(&buf);
    CHECK(buf.data == NULL && buf.size == 0);
}

static void test_out_of_memory(void) {
    const char *text = "{\"a\": [1, 2, {\"b\": \"x\\ny\"}], \"long\": \"0123456789012345678901234567890123456789"
                       "0123456789012345678901234567890123456789\\t\", \"c\": [[], {}, null]}";
    for (long n = 0;; n++) {
        counting c = { 0, 0, n };
        bzon_allocator al = { c_alloc, c_realloc, c_free, &c };
        json_doc doc;
        bzon_status st = json_parse(text, strlen(text), &al, 64, &doc, NULL);
        if (st == BZON_OK) {
            json_doc_free(&doc);
            CHECK_EQ(c.live, 0);
            CHECK(n > 3);
            break;
        }
        CHECK_EQ(st, BZON_E_NOMEM);
        CHECK_EQ(c.live, 0);
        CHECK(n < 1000);
    }
}

static void test_utf8_and_crc(void) {
    CHECK(bzon_utf8_valid("", 0));
    CHECK(bzon_utf8_valid("\xF4\x8F\xBF\xBF", 4));         /* U+10FFFF */
    CHECK(!bzon_utf8_valid("\xF4\x90\x80\x80", 4));        /* U+110000 */
    CHECK(!bzon_utf8_valid("\xE0\x9F\xBF", 3));            /* overlong */
    CHECK(!bzon_utf8_valid("\x80", 1));
    CHECK_EQ(bzon_crc32(0, "123456789", 9), 0xCBF43926u);  /* SPEC §5.4 check value */
    CHECK_EQ(bzon_crc32(bzon_crc32(0, "1234", 4), "56789", 5), 0xCBF43926u);
    CHECK_EQ(bzon_crc32(0, "", 0), 0);
}

int main(void) {
    RUN(test_structure_and_order);
    RUN(test_strings);
    RUN(test_numbers);
    RUN(test_syntax_errors);
    RUN(test_depth_limit);
    RUN(test_pointer);
    RUN(test_writer);
    RUN(test_out_of_memory);
    RUN(test_utf8_and_crc);
    return TEST_EXIT();
}
