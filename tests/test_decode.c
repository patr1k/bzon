/* Tests for the reader, cursors, the decoder and JSON output (milestone 4). */
#include "bzon.h"
#include "test.h"
#include "util.h"

#include <float.h>
#include <locale.h>
#include <math.h>

/* ---- Helpers ------------------------------------------------------------ */

static bzon_almanac *alm(const char *json) {
    bzon_almanac *a = NULL;
    bzon_error e;
    if (bzon_almanac_from_json(json, strlen(json), NULL, &a, &e) != BZON_OK)
        fprintf(stderr, "  almanac error: %s at %s\n", e.message, e.path);
    return a;
}

static char *read_file(const char *rel, size_t *len) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", BZON_SOURCE_DIR, rel);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)n + 1);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); buf = NULL; }
    fclose(f);
    if (buf) { buf[n] = '\0'; *len = (size_t)n; }
    return buf;
}

static bzon_status encode(const bzon_almanac *a, const char *json, uint32_t flags, bzon_buffer *out) {
    bzon_encode_opts o = { flags, -1, BZON_MAX_DEPTH_LIMIT, 0 };
    bzon_error e;
    bzon_status st = bzon_encode_json(a, json, strlen(json), &o, out, &e);
    if (st != BZON_OK) fprintf(stderr, "  encode: %s at %s\n", e.message, e.path);
    return st;
}

/* decode_json(encode(json)) as a NUL-terminated string (static buffer). */
static const char *round_trip(const char *alm_json, const char *json) {
    static char result[4096];
    snprintf(result, sizeof result, "(error)");
    bzon_almanac *a = alm(alm_json);
    if (!a) return result;
    bzon_buffer bin = { 0 }, text = { 0 };
    bzon_error e;
    if (encode(a, json, 0, &bin) == BZON_OK) {
        bzon_status st = bzon_decode_json(a, bin.data, bin.size, NULL, 0, &text, &e);
        if (st == BZON_OK) snprintf(result, sizeof result, "%.*s", (int)text.size, (const char *)text.data);
        else snprintf(result, sizeof result, "(%s: %s)", bzon_status_str(st), e.message);
    }
    bzon_buffer_free(&bin);
    bzon_buffer_free(&text);
    bzon_almanac_free(a);
    return result;
}

static size_t unhex(const char *s, uint8_t *out) {
    size_t n = 0;
    int hi = -1;
    for (; *s; s++) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
        else continue;
        if (hi < 0) hi = d;
        else { out[n++] = (uint8_t)(hi << 4 | d); hi = -1; }
    }
    return n;
}

static const char address_almanac[] =
    "{\"$id\": 1, \"description\": \"Address\", \"type\": \"object\", \"properties\": {"
    "\"streetAddress\": {\"type\": \"string\", \"max_length\": 100, \"required\": true},"
    "\"city\": {\"type\": \"string\", \"max_length\": 100, \"required\": true},"
    "\"state\": {\"enum\": [\"CO\", \"WY\", \"UT\", \"NM\", \"TX\"], \"required\": true},"
    "\"zip\": {\"type\": \"string\", \"length\": 5, \"required\": true},"
    "\"zip_ext\": {\"type\": \"string\", \"length\": 4}}}";

/* SPEC §8, without the CRC trailer's bytes being recomputed by hand: see fix_crc. */
static const char spec8_hex[] =
    "2C B0 01 01 00 10 FC 41 BF AD 00 1D 00"
    "01 09 00 31 20 4D 61 69 6E 20 53 74"
    "02 06 00 44 65 6E 76 65 72"
    "03 00 04 38 30 32 30 32"
    "B4 FE 59 E7";

/* Recompute the CRC trailer of an uncompressed container with C=1. */
static void fix_crc(uint8_t *p, size_t n) {
    bzon_put_le(p + n - 4, bzon_crc32(0, p + 10, n - 14), 4);
}

/* ---- The SPEC §8 container through every reading API ----------------------- */

static void test_spec_example(void) {
    bzon_almanac *a = alm(address_almanac);
    CHECK(a);
    uint8_t buf[64];
    size_t n = unhex(spec8_hex, buf);
    bzon_reader *r;
    bzon_error e;
    bzon_decode_opts vo = { 0, 0, true, true, true };
    CHECK_EQ(bzon_reader_open(a, buf, n, &vo, NULL, &r, &e), BZON_OK);
    bzon_cursor root = bzon_root(r), c;
    CHECK_EQ(bzon_cursor_type(root), BZON_OBJECT);
    CHECK(!bzon_cursor_is_null(root));

    const char *s;
    size_t len;
    CHECK_EQ(bzon_cursor_key(root, "city", &c), BZON_OK);
    CHECK_EQ(bzon_cursor_string(c, &s, &len), BZON_OK);
    CHECK(len == 6 && memcmp(s, "Denver", 6) == 0);
    CHECK(s == (const char *)buf + 28);   /* zero-copy */
    CHECK_EQ(bzon_cursor_key(root, "state", &c), BZON_OK);
    uint32_t idx;
    const char *name;
    CHECK_EQ(bzon_cursor_enum(c, &idx, &name), BZON_OK);
    CHECK_EQ(idx, 0);
    CHECK_STR(name, "CO");
    CHECK_EQ(bzon_cursor_key_id(root, 4, &c), BZON_OK);
    CHECK_EQ(bzon_cursor_string(c, &s, &len), BZON_OK);
    CHECK(len == 5 && memcmp(s, "80202", 5) == 0);
    CHECK_EQ(bzon_cursor_path(root, "/streetAddress", &c), BZON_OK);
    CHECK_EQ(bzon_cursor_string(c, &s, &len), BZON_OK);
    CHECK_EQ(len, 9);
    CHECK_EQ(bzon_cursor_key(root, "zip_ext", &c), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_key(root, "nope", &c), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_key_id(root, 6, &c), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_key_id(root, 0, &c), BZON_E_NOT_FOUND);

    /* Iteration: present keys, in almanac order. */
    const char *want[] = { "streetAddress", "city", "state", "zip" };
    bzon_iter it = bzon_iter_begin(root);
    const char *key;
    int count = 0;
    while (bzon_iter_next(&it, &key, &c)) {
        CHECK(count < 4);
        CHECK_STR(key, want[count]);
        count++;
    }
    CHECK_EQ(count, 4);
    CHECK_EQ(bzon_iter_status(&it), BZON_OK);
    bzon_reader_close(r);

    /* Whole-container decoding. */
    bzon_buffer text = { 0 };
    CHECK_EQ(bzon_decode_json(a, buf, n, NULL, 0, &text, &e), BZON_OK);
    const char *expect = "{\"streetAddress\":\"1 Main St\",\"city\":\"Denver\",\"state\":\"CO\",\"zip\":\"80202\"}";
    CHECK(text.size == strlen(expect) && memcmp(text.data, expect, text.size) == 0);
    bzon_buffer_free(&text);
    CHECK_EQ(bzon_decode_json(a, buf, n, NULL, BZON_JSON_PRETTY, &text, &e), BZON_OK);
    const char *pretty = "{\n  \"streetAddress\": \"1 Main St\",\n  \"city\": \"Denver\",\n"
                         "  \"state\": \"CO\",\n  \"zip\": \"80202\"\n}\n";
    CHECK(text.size == strlen(pretty) && memcmp(text.data, pretty, text.size) == 0);
    bzon_buffer_free(&text);

    bzon_doc *doc;
    bzon_value *v;
    CHECK_EQ(bzon_decode(a, buf, n, NULL, NULL, &doc, &v, &e), BZON_OK);
    CHECK_EQ(bzon_value_count(v), 4);
    CHECK_STR(bzon_value_string(bzon_object_get(v, "state"), NULL), "CO");
    CHECK_EQ(bzon_json_write(v, 0, &text, &e), BZON_OK);
    CHECK(text.size == strlen(expect) && memcmp(text.data, expect, text.size) == 0);
    bzon_buffer_free(&text);
    bzon_doc_free(doc);
    bzon_almanac_free(a);
}

/* ---- Round trips of every layout ------------------------------------------- */

#define ROOT(t) "{\"$id\": 7, " t "}"

typedef struct rt_case {
    const char *almanac, *in, *out;
} rt_case;

static const rt_case rt_cases[] = {
    { ROOT("\"type\": \"bool\""), "false", "false" },
    { ROOT("\"type\": \"u8\""), "255", "255" },
    { ROOT("\"type\": \"s8\""), "-128", "-128" },
    { ROOT("\"type\": \"u16\""), "2.0", "2" },
    { ROOT("\"type\": \"s32\""), "-2147483648", "-2147483648" },
    { ROOT("\"type\": \"u64\""), "18446744073709551615", "18446744073709551615" },
    { ROOT("\"type\": \"s64\""), "-9223372036854775808", "-9223372036854775808" },
    { ROOT("\"type\": \"f16\""), "0.1", "0.1" },
    { ROOT("\"type\": \"f16\""), "65504", "65500.0" },
    { ROOT("\"type\": \"f16\""), "-0.0", "-0.0" },
    { ROOT("\"type\": \"f32\""), "6.1", "6.1" },
    { ROOT("\"type\": \"f32\""), "1.88", "1.88" },
    { ROOT("\"type\": \"f32\""), "3.4028234663852886e38", "3.4028235e+38" },
    { ROOT("\"type\": \"f32\""), "1e-45", "1e-45" },
    { ROOT("\"type\": \"f64\""), "0.1", "0.1" },
    { ROOT("\"type\": \"f64\""), "100", "100.0" },
    { ROOT("\"type\": \"f64\""), "1e20", "1e+20" },
    { ROOT("\"type\": \"f64\""), "5e-324", "5e-324" },
    { ROOT("\"type\": \"f64\""), "0.30000000000000004", "0.30000000000000004" },
    { ROOT("\"enum\": [\"a\", \"b\"]"), "\"b\"", "\"b\"" },
    { ROOT("\"type\": \"string\""), "\"h\\u00e9\\n\\u0000\\\"\"", "\"h\xC3\xA9\\n\\u0000\\\"\"" },
    { ROOT("\"type\": \"string\", \"length\": 2"), "\"hi\"", "\"hi\"" },
    { ROOT("\"type\": \"string\", \"compress\": true"), "\"hi\"", "\"hi\"" },
    { ROOT("\"type\": \"blob\""), "\"AQID\"", "\"AQID\"" },
    { ROOT("\"type\": \"blob\""), "\"\"", "\"\"" },
    { ROOT("\"type\": \"blob\", \"length\": 1, \"compress\": true"), "\"/w==\"", "\"/w==\"" },
    { ROOT("\"type\": \"u16\", \"nullable\": true"), "null", "null" },
    { ROOT("\"type\": \"u16\", \"nullable\": true"), "7", "7" },
    { ROOT("\"type\": \"array\", \"items\": {\"type\": \"u8\"}, \"length\": 3"), "[1, 2, 3]", "[1,2,3]" },
    { ROOT("\"type\": \"array\", \"items\": {\"type\": \"u8\"}"), "[1, 2, 3]", "[1,2,3]" },
    { ROOT("\"type\": \"array\", \"items\": {\"type\": \"u8\"}"), "[]", "[]" },
    { ROOT("\"type\": \"array\", \"items\": {\"type\": \"string\"}, \"length\": 2"), "[\"a\", \"\"]", "[\"a\",\"\"]" },
    { ROOT("\"type\": \"array\", \"items\": {\"type\": \"string\"}"), "[\"a\", \"bc\"]", "[\"a\",\"bc\"]" },
    { ROOT("\"type\": \"array\", \"items\": {\"type\": \"string\", \"nullable\": true}"),
      "[null, \"x\", null]", "[null,\"x\",null]" },
    { ROOT("\"type\": \"array\", \"items\": {\"type\": \"u8\", \"nullable\": true}"), "[null, 1]", "[null,1]" },
    { ROOT("\"type\": \"array\", \"prefixItems\": [{\"type\": \"u8\"}, {\"type\": \"string\"}]"),
      "[5, \"hi\"]", "[5,\"hi\"]" },
    { ROOT("\"type\": \"array\", \"prefixItems\": [{\"type\": \"u16\"}, {\"type\": \"bool\"}],"
           " \"items\": {\"type\": \"u8\"}"), "[258, true, 3, 4]", "[258,true,3,4]" },
    { ROOT("\"type\": \"array\", \"prefixItems\": [{\"type\": \"u16\"}, {\"type\": \"bool\"}],"
           " \"items\": {\"type\": \"u8\"}"), "[258]", "[258]" },
    { ROOT("\"type\": \"array\", \"prefixItems\": [{\"type\": \"u16\"}], \"items\": {\"type\": \"string\"}"),
      "[1, \"a\", \"b\"]", "[1,\"a\",\"b\"]" },
    { ROOT("\"type\": \"array\", \"items\": {\"type\": \"array\", \"length\": 2, \"items\": {\"type\": \"f16\"}}"),
      "[[1, 2], [-2, 0.5]]", "[[1.0,2.0],[-2.0,0.5]]" },
    { ROOT("\"type\": \"array\", \"items\": {\"type\": \"array\", \"items\": {\"type\": \"u8\"}}"),
      "[[], [1], [2, 3]]", "[[],[1],[2,3]]" },
    { ROOT("\"type\": \"object\", \"properties\": {\"a\": {\"type\": \"u8\"},"
           " \"b\": {\"type\": \"string\", \"nullable\": true},"
           " \"c\": {\"type\": \"object\", \"properties\": {\"d\": {\"type\": \"bool\"}}}}"),
      "{\"c\": {\"d\": true}, \"b\": null}", "{\"b\":null,\"c\":{\"d\":true}}" },
    { ROOT("\"type\": \"object\", \"properties\": {}"), "{}", "{}" },
    { "{\"$id\": 7, \"$defs\": {\"vec3\": {\"type\": \"array\", \"items\": {\"type\": \"f32\"}, \"length\": 3},"
      "\"node\": {\"type\": \"object\", \"properties\": {"
      "\"name\": {\"type\": \"string\", \"required\": true},"
      "\"position\": {\"$ref\": \"#/$defs/vec3\", \"required\": true},"
      "\"mesh\": {\"type\": \"string\", \"nullable\": true},"
      "\"children\": {\"type\": \"array\", \"items\": {\"$ref\": \"#/$defs/node\"}}}}},"
      "\"$ref\": \"#/$defs/node\", \"nullable\": true}",
      "{\"name\": \"r\", \"position\": [0, 0, 1.5], \"mesh\": null, \"children\": [{\"name\": \"c\","
      " \"position\": [1, 2, 3], \"children\": []}]}",
      "{\"name\":\"r\",\"position\":[0.0,0.0,1.5],\"mesh\":null,\"children\":[{\"name\":\"c\","
      "\"position\":[1.0,2.0,3.0],\"children\":[]}]}" },
};

static void test_round_trips(void) {
    for (size_t i = 0; i < sizeof rt_cases / sizeof *rt_cases; i++) {
        const char *got = round_trip(rt_cases[i].almanac, rt_cases[i].in);
        if (strcmp(got, rt_cases[i].out) != 0) {
            fprintf(stderr, "  case %zu: %s -> %s, want %s\n", i, rt_cases[i].in, got, rt_cases[i].out);
            test_current_failed_ = 1;
        }
    }
}

/* ---- Samples: encode -> decode -> JSON -> encode -------------------------- */

/* Same value as the original JSON, at the decoded precision. */
static bool same_value(const bzon_value *orig, const bzon_value *dec) {
    bzon_kind ko = bzon_value_kind(orig), kd = bzon_value_kind(dec);
    if (kd == BZON_KIND_FLOAT) {
        double o = bzon_value_float(orig), d = bzon_value_float(dec);
        return o == d || (float)o == (float)d;   /* f32 fields */
    }
    if (kd == BZON_KIND_INT || kd == BZON_KIND_UINT) {
        if (ko != BZON_KIND_INT && ko != BZON_KIND_UINT) return false;
        bool on = ko == BZON_KIND_INT && bzon_value_int(orig) < 0;
        bool dn = kd == BZON_KIND_INT && bzon_value_int(dec) < 0;
        if (on != dn) return false;
        return on ? bzon_value_int(orig) == bzon_value_int(dec)
                  : bzon_value_uint(orig) == bzon_value_uint(dec);
    }
    if (ko != kd) return false;
    switch (kd) {
    case BZON_KIND_NULL: return true;
    case BZON_KIND_BOOL: return bzon_value_bool(orig) == bzon_value_bool(dec);
    case BZON_KIND_STRING: {
        size_t lo, ld;
        const char *so = bzon_value_string(orig, &lo), *sd = bzon_value_string(dec, &ld);
        return lo == ld && memcmp(so, sd, lo) == 0;
    }
    case BZON_KIND_ARRAY:
        if (bzon_value_count(orig) != bzon_value_count(dec)) return false;
        for (size_t i = 0; i < bzon_value_count(dec); i++)
            if (!same_value(bzon_array_get(orig, i), bzon_array_get(dec, i))) return false;
        return true;
    case BZON_KIND_OBJECT:
        if (bzon_value_count(orig) != bzon_value_count(dec)) return false;
        for (size_t i = 0; i < bzon_value_count(dec); i++) {
            const char *k;
            bzon_value *v;
            bzon_object_entry(dec, i, &k, &v);
            if (!same_value(bzon_object_get(orig, k), v)) return false;
        }
        return true;
    default:
        return false;
    }
}

static void sample_round_trip(const char *name) {
    char path[128];
    size_t alen, jlen;
    snprintf(path, sizeof path, "samples/%s.almanac.json", name);
    char *atext = read_file(path, &alen);
    snprintf(path, sizeof path, "samples/%s.json", name);
    char *jtext = read_file(path, &jlen);
    CHECK(atext && jtext);
    bzon_almanac *a = NULL;
    CHECK_EQ(bzon_almanac_from_json(atext, alen, NULL, &a, NULL), BZON_OK);

    bzon_buffer bin = { 0 }, text = { 0 }, bin2 = { 0 }, text2 = { 0 };
    bzon_error e;
    CHECK_EQ(bzon_encode_json(a, jtext, jlen, NULL, &bin, &e), BZON_OK);
    bzon_decode_opts vo = { 0, 0, true, true, true };
    CHECK_EQ(bzon_decode_json(a, bin.data, bin.size, &vo, BZON_JSON_PRETTY, &text, &e), BZON_OK);

    /* The JSON we wrote encodes to the same bytes. */
    CHECK_EQ(bzon_encode_json(a, (const char *)text.data, text.size, NULL, &bin2, &e), BZON_OK);
    CHECK(bin.size == bin2.size && memcmp(bin.data, bin2.data, bin.size) == 0);

    /* The decoded tree holds the original values, and writes the same JSON. */
    bzon_doc *orig = bzon_doc_new(NULL), *dec;
    bzon_value *ov, *dv;
    CHECK_EQ(bzon_json_parse(jtext, jlen, orig, &ov, &e), BZON_OK);
    CHECK_EQ(bzon_decode(a, bin.data, bin.size, NULL, NULL, &dec, &dv, &e), BZON_OK);
    CHECK(same_value(ov, dv));
    CHECK_EQ(bzon_json_write(dv, BZON_JSON_PRETTY, &text2, &e), BZON_OK);
    CHECK(text.size == text2.size && memcmp(text.data, text2.data, text.size) == 0);

    /* Every value is reachable through the lazy API too: compare against the tree. */
    bzon_reader *r;
    CHECK_EQ(bzon_reader_open(a, bin.data, bin.size, NULL, NULL, &r, &e), BZON_OK);
    bzon_doc *lazy = bzon_doc_new(NULL);
    bzon_value *lv;
    CHECK_EQ(bzon_cursor_to_value(bzon_root(r), lazy, &lv), BZON_OK);
    CHECK(same_value(dv, lv));
    bzon_reader_close(r);

    bzon_doc_free(lazy);
    bzon_doc_free(orig);
    bzon_doc_free(dec);
    bzon_buffer_free(&bin);
    bzon_buffer_free(&bin2);
    bzon_buffer_free(&text);
    bzon_buffer_free(&text2);
    bzon_almanac_free(a);
    free(atext);
    free(jtext);
}

static void test_samples(void) {
    sample_round_trip("employees");
    sample_round_trip("bios");
}

/* ---- Cursor navigation ------------------------------------------------------ */

static const char roster_almanac[] =
    "{\"$id\": 2, \"type\": \"array\", \"max_length\": 60, \"items\": {\"type\": \"object\", \"properties\": {"
    "\"firstName\": {\"type\": \"string\", \"required\": true},"
    "\"lastName\": {\"type\": \"string\", \"required\": true},"
    "\"dob\": {\"type\": \"array\", \"prefixItems\": [{\"type\": \"u16\"}, {\"type\": \"u8\"}, {\"type\": \"u8\"}],"
    " \"items\": false, \"required\": true},"
    "\"gender\": {\"enum\": [\"M\", \"F\", \"U\"], \"required\": true},"
    "\"gpa\": {\"type\": \"object\", \"properties\": {\"weighted\": {\"type\": \"f32\"}, \"unweighted\": {\"type\": \"f32\"}}},"
    "\"photo\": {\"type\": \"blob\", \"nullable\": true, \"compress\": true}}}}";

static void test_cursor(void) {
    bzon_almanac *a = alm(roster_almanac);
    CHECK(a);
    bzon_buffer j = { 0 };
    CHECK(bzon_buf_puts(&j, "["));
    for (int i = 0; i < 60; i++) {
        char s[256];
        snprintf(s, sizeof s, "%s{\"firstName\": \"F%d\", \"lastName\": \"L%d\", \"dob\": [%d, %d, %d],"
                 " \"gender\": \"%s\"%s%s}", i ? "," : "", i, i, 2000 + i, 1 + i % 12, 1 + i % 28,
                 i % 2 ? "F" : "M", i % 3 ? ", \"gpa\": {\"weighted\": 3.5}" : "",
                 i % 5 == 0 ? ", \"photo\": \"AAECAw==\"" : i % 5 == 1 ? ", \"photo\": null" : "");
        CHECK(bzon_buf_puts(&j, s));
    }
    CHECK(bzon_buf_puts(&j, "]"));
    CHECK(bzon_buf_putc(&j, '\0'));
    bzon_buffer bin = { 0 };
    CHECK_EQ(encode(a, (const char *)j.data, 0, &bin), BZON_OK);

    bzon_reader *r;
    CHECK_EQ(bzon_reader_open(a, bin.data, bin.size, NULL, NULL, &r, NULL), BZON_OK);
    bzon_cursor root = bzon_root(r), c, d;
    CHECK_EQ(bzon_cursor_count(root), 60);
    const char *s;
    size_t len;
    CHECK_EQ(bzon_cursor_path(root, "/41/firstName", &c), BZON_OK);
    CHECK_EQ(bzon_cursor_string(c, &s, &len), BZON_OK);
    CHECK(len == 3 && memcmp(s, "F41", 3) == 0);

    /* dob: fixed-size tuple of mixed widths. */
    CHECK_EQ(bzon_cursor_path(root, "/41/dob", &c), BZON_OK);
    CHECK_EQ(bzon_cursor_count(c), 3);
    uint64_t u;
    int64_t i64;
    CHECK_EQ(bzon_cursor_index(c, 0, &d), BZON_OK);
    CHECK_EQ(bzon_cursor_uint(d, &u), BZON_OK);
    CHECK_EQ(u, 2041);
    CHECK_EQ(bzon_cursor_index(c, 2, &d), BZON_OK);
    CHECK_EQ(bzon_cursor_int(d, &i64), BZON_OK);
    CHECK_EQ(i64, 1 + 41 % 28);
    double dbl;
    CHECK_EQ(bzon_cursor_double(d, &dbl), BZON_OK);
    CHECK(dbl == 1 + 41 % 28);
    CHECK_EQ(bzon_cursor_index(c, 3, &d), BZON_E_RANGE);

    CHECK_EQ(bzon_cursor_path(root, "/41/gpa/weighted", &c), BZON_OK);
    CHECK_EQ(bzon_cursor_double(c, &dbl), BZON_OK);
    CHECK(dbl == 3.5);
    CHECK_EQ(bzon_cursor_int(c, &i64), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_path(root, "/42/gpa", &c), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_path(root, "/41/gender", &c), BZON_OK);
    const char *g;
    CHECK_EQ(bzon_cursor_enum(c, NULL, &g), BZON_OK);
    CHECK_STR(g, "F");

    /* Blobs with `compress`: stored values read like any other. */
    CHECK_EQ(bzon_cursor_path(root, "/40/photo", &c), BZON_OK);
    CHECK(!bzon_cursor_is_null(c));
    CHECK(!bzon_cursor_is_compressed(c));
    const void *bp;
    CHECK_EQ(bzon_cursor_blob(c, &bp, &len), BZON_OK);
    CHECK(len == 4 && memcmp(bp, "\0\1\2\3", 4) == 0);
    CHECK_EQ(bzon_cursor_data_size(c, &u), BZON_OK);
    CHECK_EQ(u, 4);
    uint8_t copy[4];
    CHECK_EQ(bzon_cursor_data_copy(c, copy, 3), BZON_E_ARG);
    CHECK_EQ(bzon_cursor_data_copy(c, copy, 4), BZON_OK);
    CHECK(memcmp(copy, "\0\1\2\3", 4) == 0);
    void *m;
    CHECK_EQ(bzon_cursor_data_alloc(c, &m, &len), BZON_OK);
    CHECK(len == 4 && memcmp(m, "\0\1\2\3", 4) == 0);
    bzon_free(r, m, len);
    CHECK_EQ(bzon_cursor_string(c, &s, &len), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_path(root, "/41/photo", &c), BZON_OK);
    CHECK(bzon_cursor_is_null(c));
    CHECK_EQ(bzon_cursor_blob(c, &bp, &len), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_type(c), BZON_BLOB);
    CHECK_EQ(bzon_cursor_path(root, "/42/photo", &c), BZON_E_NOT_FOUND);

    /* Bad pointers and wrong types. */
    CHECK_EQ(bzon_cursor_path(root, "", &c), BZON_OK);
    CHECK(c.payload == root.payload);
    CHECK_EQ(bzon_cursor_path(root, "41", &c), BZON_E_ARG);
    CHECK_EQ(bzon_cursor_path(root, "/060", &c), BZON_E_RANGE);
    CHECK_EQ(bzon_cursor_path(root, "/60", &c), BZON_E_RANGE);
    CHECK_EQ(bzon_cursor_path(root, "/-", &c), BZON_E_RANGE);
    CHECK_EQ(bzon_cursor_path(root, "/99999999999999999999999", &c), BZON_E_RANGE);
    CHECK_EQ(bzon_cursor_path(root, "/1/firstName/0", &c), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_path(root, "/1/first~2Name", &c), BZON_E_ARG);
    CHECK_EQ(bzon_cursor_path(root, "/1/nope", &c), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_key(root, "firstName", &c), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_index(bzon_root(NULL), 0, &c), BZON_E_ARG);
    bzon_cursor zero;
    memset(&zero, 0, sizeof zero);
    CHECK_EQ(bzon_cursor_count(zero), 0);
    CHECK_EQ(bzon_iter_status(&(bzon_iter){ zero, 0, 0, BZON_OK }), BZON_OK);
    bzon_iter it = bzon_iter_begin(zero);
    CHECK(!bzon_iter_next(&it, NULL, NULL));
    CHECK_EQ(bzon_iter_status(&it), BZON_E_ARG);

    /* Iterate the array, and each object's keys. */
    it = bzon_iter_begin(root);
    int n = 0, keys = 0;
    while (bzon_iter_next(&it, NULL, &c)) {
        bzon_iter kt = bzon_iter_begin(c);
        const char *k;
        while (bzon_iter_next(&kt, &k, &d)) keys++;
        CHECK_EQ(bzon_iter_status(&kt), BZON_OK);
        n++;
    }
    CHECK_EQ(n, 60);
    CHECK_EQ(keys, 60 * 4 + 40 + 24);   /* 4 required, gpa on 40, photo on 24 */

    bzon_reader_close(r);
    bzon_buffer_free(&bin);
    bzon_buffer_free(&j);
    bzon_almanac_free(a);
}

static void test_scalar_access(void) {
    bzon_almanac *a = alm(ROOT("\"type\": \"array\", \"prefixItems\": [{\"type\": \"u64\"}, {\"type\": \"s8\"},"
                               " {\"type\": \"bool\"}, {\"type\": \"f16\"}, {\"type\": \"s64\"}]"));
    CHECK(a);
    bzon_buffer bin = { 0 };
    CHECK_EQ(encode(a, "[18446744073709551615, -1, true, 0.5, -9223372036854775808]", 0, &bin), BZON_OK);
    bzon_reader *r;
    CHECK_EQ(bzon_reader_open(a, bin.data, bin.size, NULL, NULL, &r, NULL), BZON_OK);
    bzon_cursor root = bzon_root(r), c;
    int64_t i;
    uint64_t u;
    double d;
    bool b;
    CHECK_EQ(bzon_cursor_index(root, 0, &c), BZON_OK);
    CHECK_EQ(bzon_cursor_int(c, &i), BZON_E_RANGE);
    CHECK_EQ(bzon_cursor_uint(c, &u), BZON_OK);
    CHECK_EQ(u, UINT64_MAX);
    CHECK_EQ(bzon_cursor_double(c, &d), BZON_OK);
    CHECK(d == 18446744073709551615.0);
    CHECK_EQ(bzon_cursor_bool(c, &b), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_index(root, 1, &c), BZON_OK);
    CHECK_EQ(bzon_cursor_uint(c, &u), BZON_E_RANGE);
    CHECK_EQ(bzon_cursor_int(c, &i), BZON_OK);
    CHECK_EQ(i, (uint64_t)-1);
    CHECK_EQ(bzon_cursor_index(root, 2, &c), BZON_OK);
    CHECK_EQ(bzon_cursor_bool(c, &b), BZON_OK);
    CHECK(b);
    CHECK_EQ(bzon_cursor_index(root, 3, &c), BZON_OK);
    CHECK_EQ(bzon_cursor_double(c, &d), BZON_OK);
    CHECK(d == 0.5);
    CHECK_EQ(bzon_cursor_enum(c, NULL, NULL), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_index(root, 4, &c), BZON_OK);
    CHECK_EQ(bzon_cursor_int(c, &i), BZON_OK);
    CHECK(i == INT64_MIN);
    bzon_reader_close(r);
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);
}

/* ---- Malformed containers ---------------------------------------------------- */

static bzon_status open_status(const bzon_almanac *a, const uint8_t *p, size_t n, bool verify,
                               bzon_error *e) {
    bzon_reader *r = NULL;
    bzon_decode_opts o = { 0, 0, verify, false, false };
    bzon_status st = bzon_reader_open(a, p, n, &o, NULL, &r, e);
    bzon_reader_close(r);
    return st;
}

static void test_header(void) {
    bzon_almanac *a = alm(address_almanac);
    CHECK(a);
    uint8_t good[64], b[64];
    size_t n = unhex(spec8_hex, good);
    bzon_error e;
#define MUT(off, val) (memcpy(b, good, n), b[off] = (uint8_t)(val), b)
    CHECK_EQ(open_status(a, good, n, true, &e), BZON_OK);
    CHECK_EQ(open_status(a, good, 9, true, &e), BZON_E_FORMAT);
    CHECK_EQ(open_status(a, MUT(0, 0x2D), n, true, &e), BZON_E_FORMAT);
    CHECK_STR(e.message, "not a BZON container (bad magic)");
    CHECK_EQ(open_status(a, MUT(2, 0), n, true, &e), BZON_E_VERSION);    /* the draft format */
    CHECK_EQ(open_status(a, MUT(2, 2), n, true, &e), BZON_E_VERSION);
    CHECK_EQ(e.offset, 2);
    CHECK_EQ(open_status(a, MUT(5, 0x30), n, true, &e), BZON_E_VERSION);
    CHECK_EQ(open_status(a, MUT(3, 2), n, true, &e), BZON_E_ALMANAC_MISMATCH);
    CHECK_STR(e.message, "container is for almanac ID 0x0002, not 0x0001");
    CHECK_EQ(open_status(a, MUT(6, 0xFD), n, false, &e), BZON_E_ALMANAC_MISMATCH);
    CHECK_STR(e.message, "almanac 0x0001 has changed since the container was written "
                         "(fingerprint 0xadbf41fd, not 0xadbf41fc)");
    CHECK_EQ(e.offset, 6);
    CHECK_EQ(open_status(a, MUT(5, 0x18), n, true, &e), BZON_E_ALMANAC_MISMATCH);
#ifdef BZON_HAVE_ZLIB
    CHECK_EQ(open_status(a, MUT(5, 0x01), n, true, &e), BZON_E_ZLIB);   /* not a zlib stream */
#else
    CHECK_EQ(open_status(a, MUT(5, 0x01), n, true, &e), BZON_E_UNSUPPORTED);
#endif
    CHECK_EQ(open_status(a, MUT(5, 0x11), n, true, &e), BZON_E_FORMAT);
    /* A wrong CRC is only noticed when asked for. */
    CHECK_EQ(open_status(a, MUT(45, 0), n, true, &e), BZON_E_CHECKSUM);
    CHECK_EQ(e.offset, 42);
    CHECK_EQ(open_status(a, MUT(45, 0), n, false, &e), BZON_OK);
    /* W = 3 changes every field: the root length no longer matches. */
    CHECK_EQ(open_status(a, MUT(5, 0x12), n, false, &e), BZON_E_FORMAT);
    CHECK_EQ(open_status(a, MUT(10, 1), n, false, &e), BZON_E_FORMAT);
    CHECK_STR(e.message, "root identifier is not 0");
    CHECK_EQ(open_status(a, MUT(11, 0x1C), n, false, &e), BZON_E_FORMAT);
    CHECK_STR(e.message, "trailing bytes after the root value");
    CHECK_EQ(open_status(a, MUT(11, 0x1E), n, false, &e), BZON_E_FORMAT);
    CHECK_STR(e.message, "value extends past its container");
    /* Without the trailer (C=0) the last 4 bytes are trailing garbage. */
    CHECK_EQ(open_status(a, MUT(5, 0x00), n, false, &e), BZON_E_FORMAT);
    CHECK_EQ(open_status(a, MUT(5, 0x00), n - 4, false, &e), BZON_OK);
#undef MUT
    bzon_reader *r = (bzon_reader *)1;
    CHECK_EQ(bzon_reader_open(NULL, good, n, NULL, NULL, &r, &e), BZON_E_ARG);
    CHECK(r == NULL);
    CHECK_EQ(bzon_reader_open(a, NULL, 3, NULL, NULL, &r, &e), BZON_E_ARG);
    bzon_decode_opts o = { 0, BZON_MAX_DEPTH_LIMIT + 1, false, false, false };
    CHECK_EQ(bzon_reader_open(a, good, n, &o, NULL, &r, &e), BZON_E_ARG);
    bzon_almanac_free(a);
}

/* An almanac edited without a new $id must not read old files: here, swapping two
 * properties of the same type would silently exchange their values. */
static void test_edited_almanac(void) {
    bzon_almanac *v1 = alm(ROOT("\"type\": \"object\", \"properties\": {"
                                "\"hp\": {\"type\": \"u32\"}, \"gold\": {\"type\": \"u32\"}}"));
    bzon_almanac *v2 = alm(ROOT("\"type\": \"object\", \"properties\": {"
                                "\"gold\": {\"type\": \"u32\"}, \"hp\": {\"type\": \"u32\"}}"));
    CHECK(v1 && v2);
    const uint32_t flags[] = { 0, BZON_ENC_COMPRESS };
#ifdef BZON_HAVE_ZLIB
    const int variants = 2;
#else
    const int variants = 1;
#endif
    for (int k = 0; k < variants; k++) {
        bzon_buffer bin = { 0 };
        CHECK_EQ(encode(v1, "{\"hp\": 100, \"gold\": 7}", flags[k], &bin), BZON_OK);
        bzon_error e;
        CHECK_EQ(open_status(v1, bin.data, bin.size, true, &e), BZON_OK);
        CHECK_EQ(open_status(v2, bin.data, bin.size, false, &e), BZON_E_ALMANAC_MISMATCH);
        bzon_buffer_free(&bin);
    }
    bzon_almanac_free(v1);
    bzon_almanac_free(v2);
}

/* Lazy reading succeeds on what it touches; decoding finds the rest. */
static void test_structure(void) {
    bzon_almanac *a = alm(address_almanac);
    CHECK(a);
    uint8_t good[64], b[64];
    size_t n = unhex(spec8_hex, good);
    bzon_error e;
    bzon_doc *doc;
    bzon_value *v;
    bzon_reader *r;
    bzon_cursor c;

    /* Drop the required zip (6 bytes): fix the root length and the CRC. */
    memcpy(b, good, 36);
    memcpy(b + 36, good + 42, 4);
    b[11] = 0x1D - 6;
    fix_crc(b, 40);
    CHECK_EQ(bzon_reader_open(a, b, 40, NULL, NULL, &r, &e), BZON_OK);
    CHECK_EQ(bzon_cursor_key(bzon_root(r), "city", &c), BZON_OK);
    CHECK_EQ(bzon_cursor_key(bzon_root(r), "zip", &c), BZON_E_NOT_FOUND);
    bzon_reader_close(r);
    CHECK_EQ(bzon_decode(a, b, 40, NULL, NULL, &doc, &v, &e), BZON_E_FORMAT);
    CHECK(doc == NULL && v == NULL);
    CHECK_STR(e.message, "malformed container: missing required property \"zip\"");
    CHECK_STR(e.path, "");
    bzon_decode_opts vo = { 0, 0, false, true, false };
    CHECK_EQ(bzon_reader_open(a, b, 40, &vo, NULL, &r, &e), BZON_E_FORMAT);

    /* zip's key block repeats state's identifier. */
    memcpy(b, good, n);
    b[36] = 0x03;
    fix_crc(b, n);
    CHECK_EQ(bzon_decode(a, b, n, NULL, NULL, &doc, &v, &e), BZON_E_FORMAT);
    CHECK_STR(e.message, "malformed container: key blocks are out of order or repeated");
    CHECK_EQ(e.offset, 36);

    /* Unknown key identifier. */
    memcpy(b, good, n);
    b[36] = 0x09;
    fix_crc(b, n);
    CHECK_EQ(bzon_decode(a, b, n, NULL, NULL, &doc, &v, &e), BZON_E_FORMAT);
    CHECK_STR(e.message, "malformed container: unknown key identifier");
    CHECK_EQ(e.offset, 36);

    /* Enum index out of range: lazily only when read. */
    memcpy(b, good, n);
    b[35] = 5;
    fix_crc(b, n);
    CHECK_EQ(bzon_reader_open(a, b, n, NULL, NULL, &r, &e), BZON_OK);
    CHECK_EQ(bzon_cursor_key(bzon_root(r), "state", &c), BZON_OK);
    CHECK_EQ(bzon_cursor_enum(c, NULL, NULL), BZON_E_FORMAT);
    bzon_reader_close(r);
    CHECK_EQ(bzon_decode(a, b, n, NULL, NULL, &doc, &v, &e), BZON_E_FORMAT);
    CHECK_STR(e.path, "/state");
    CHECK_STR(e.message, "malformed container: enum index out of range");

    /* Invalid UTF-8 is accepted unless asked for. */
    memcpy(b, good, n);
    b[29] = 0xFF;
    fix_crc(b, n);
    CHECK_EQ(bzon_decode(a, b, n, NULL, NULL, &doc, &v, &e), BZON_OK);
    bzon_doc_free(doc);
    bzon_decode_opts uo = { 0, 0, false, false, true };
    CHECK_EQ(bzon_decode(a, b, n, &uo, NULL, &doc, &v, &e), BZON_E_FORMAT);
    CHECK_STR(e.path, "/city");
    CHECK_EQ(e.offset, 28);
    CHECK_EQ(bzon_reader_open(a, b, n, &uo, NULL, &r, &e), BZON_E_FORMAT);

    /* Decoding always checks the CRC. */
    memcpy(b, good, n);
    b[44] ^= 1;
    CHECK_EQ(bzon_decode(a, b, n, NULL, NULL, &doc, &v, &e), BZON_E_CHECKSUM);
    bzon_buffer out = { 0 };
    CHECK(bzon_buf_puts(&out, "x"));
    CHECK_EQ(bzon_decode_json(a, b, n, NULL, 0, &out, &e), BZON_E_CHECKSUM);
    CHECK_EQ(out.size, 1);
    bzon_buffer_free(&out);
    bzon_almanac_free(a);
}

/* Bad bytes in unpacked arrays and nullable values. */
static void test_arrays_malformed(void) {
    bzon_almanac *a = alm(ROOT("\"type\": \"array\", \"items\": {\"type\": \"string\", \"nullable\": true}"));
    CHECK(a);
    bzon_buffer bin = { 0 };
    CHECK_EQ(encode(a, "[\"ab\", null, \"c\"]", BZON_ENC_NO_CHECKSUM, &bin), BZON_OK);
    /* 00 | len 0E 00 | N 03 00 | end 03 00 04 00 06 00 | 01 61 62 | 00 | 01 63 */
    uint8_t expect[] = { 0x2C, 0xB0, 1, 7, 0, 0, 0, 0, 0, 0, 0, 0x0E, 0, 3, 0, 3, 0, 4, 0, 6, 0,
                               1, 'a', 'b', 0, 1, 'c' };
    bzon_put_le(expect + 6, bzon_almanac_fingerprint(a), 4);
    CHECK(bin.size == sizeof expect && memcmp(bin.data, expect, sizeof expect) == 0);
    uint8_t b[64];
    bzon_doc *doc;
    bzon_value *v;
    bzon_error e;
    struct { size_t off; uint8_t val; const char *msg; } cases[] = {
        { 19, 5, "last offset-table entry does not match the elements" },
        { 15, 5, "offset table is not non-decreasing" },
        { 21, 2, "invalid presence tag" },
        { 17, 5, "null element has trailing bytes" },   /* element 1 is now [3,5): "00 01" */
        { 13, 9, "offset table extends past the array" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        memcpy(b, expect, sizeof expect);
        b[cases[i].off] = cases[i].val;
        bzon_status st = bzon_decode(a, b, sizeof expect, NULL, NULL, &doc, &v, &e);
        if (st != BZON_E_FORMAT || !strstr(e.message, cases[i].msg)) {
            fprintf(stderr, "  case %zu: %s: %s\n", i, bzon_status_str(st), st ? e.message : "");
            test_current_failed_ = 1;
        }
        if (st == BZON_OK) bzon_doc_free(doc);
    }
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);

    /* Packed arrays: the count must match the payload. */
    a = alm(ROOT("\"type\": \"array\", \"items\": {\"type\": \"u16\"}"));
    CHECK(a);
    CHECK_EQ(encode(a, "[1, 2]", BZON_ENC_NO_CHECKSUM, &bin), BZON_OK);
    memcpy(b, bin.data, bin.size);
    b[13] = 3;
    CHECK_EQ(bzon_decode(a, b, bin.size, NULL, NULL, &doc, &v, &e), BZON_E_FORMAT);
    CHECK(strstr(e.message, "array size does not match its element count"));
    bzon_reader *r;
    CHECK_EQ(bzon_reader_open(a, b, bin.size, NULL, NULL, &r, &e), BZON_OK);
    CHECK_EQ(bzon_cursor_count(bzon_root(r)), 0);
    bzon_cursor c;
    CHECK_EQ(bzon_cursor_index(bzon_root(r), 0, &c), BZON_E_FORMAT);
    bzon_iter it = bzon_iter_begin(bzon_root(r));
    CHECK(!bzon_iter_next(&it, NULL, &c));
    CHECK_EQ(bzon_iter_status(&it), BZON_E_FORMAT);
    bzon_reader_close(r);
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);

    /* A bool byte other than 0 or 1. */
    a = alm(ROOT("\"type\": \"bool\""));
    CHECK(a);
    uint8_t bb[] = { 0x2C, 0xB0, 1, 7, 0, 0, 0, 0, 0, 0, 0, 2 };
    bzon_put_le(bb + 6, bzon_almanac_fingerprint(a), 4);
    CHECK_EQ(bzon_decode(a, bb, sizeof bb, NULL, NULL, &doc, &v, &e), BZON_E_FORMAT);
    CHECK_STR(e.message, "malformed container: invalid bool byte");
    bzon_almanac_free(a);
}

/* Every single-bit and single-byte corruption of a real container either decodes to
 * something that re-encodes to exactly those bytes, or is rejected cleanly. The lazy
 * API is driven over every corrupted container too (ASan/UBSan catch any overrun). */
static void walk_lazily(bzon_cursor c, int depth) {
    if (depth > 300) return;
    bzon_type t = bzon_cursor_type(c);
    bool b;
    int64_t i;
    uint64_t u;
    double d;
    const char *s;
    size_t n;
    const void *p;
    (void)bzon_cursor_bool(c, &b);
    (void)bzon_cursor_int(c, &i);
    (void)bzon_cursor_uint(c, &u);
    (void)bzon_cursor_double(c, &d);
    (void)bzon_cursor_enum(c, NULL, &s);
    (void)bzon_cursor_string(c, &s, &n);
    (void)bzon_cursor_blob(c, &p, &n);
    (void)bzon_cursor_data_size(c, &u);
    if (t == BZON_ARRAY || t == BZON_OBJECT) {
        bzon_iter it = bzon_iter_begin(c);
        bzon_cursor v;
        const char *k;
        while (bzon_iter_next(&it, &k, &v)) walk_lazily(v, depth + 1);
        (void)bzon_cursor_count(c);
        (void)bzon_cursor_index(c, 1, &v);
    }
}

static void test_corruption(void) {
    const char *names[] = { "employees", "bios" };
    long rejected = 0, accepted = 0, nan_cases = 0;
    for (int f = 0; f < 2; f++) {
        char path[128];
        size_t alen, jlen;
        snprintf(path, sizeof path, "samples/%s.almanac.json", names[f]);
        char *atext = read_file(path, &alen);
        snprintf(path, sizeof path, "samples/%s.json", names[f]);
        char *jtext = read_file(path, &jlen);
        CHECK(atext && jtext);
        bzon_almanac *a = NULL;
        CHECK_EQ(bzon_almanac_from_json(atext, alen, NULL, &a, NULL), BZON_OK);
        bzon_buffer bin = { 0 };
        CHECK_EQ(bzon_encode_json(a, jtext, jlen, NULL, &bin, NULL), BZON_OK);
        uint8_t *b = (uint8_t *)malloc(bin.size);
        CHECK(b);
        const uint8_t masks[] = { 0x01, 0x10, 0x80, 0xFF };
        /* bios is large: sample its bytes. */
        size_t step = f == 0 ? 1 : 41;
        for (size_t off = 0; off < bin.size - 4; off += step) {
            for (size_t m = 0; m < sizeof masks; m++) {
                memcpy(b, bin.data, bin.size);
                b[off] ^= masks[m];
                fix_crc(b, bin.size);
                bzon_doc *doc;
                bzon_value *v;
                bzon_error e;
                bzon_decode_opts uo = { 0, 0, false, false, true };
                bzon_status st = bzon_decode(a, b, bin.size, &uo, NULL, &doc, &v, &e);
                if (st == BZON_OK) {
                    accepted++;
                    bzon_buffer re = { 0 }, js = { 0 };
                    CHECK_EQ(bzon_encode(a, v, NULL, &re, &e), BZON_OK);
                    if (!(re.size == bin.size && memcmp(re.data, b, re.size) == 0)) {
                        /* Only a NaN (whose payload a double need not keep) may differ. */
                        CHECK_EQ(bzon_json_write(v, 0, &js, &e), BZON_E_RANGE);
                        nan_cases++;
                    }
                    bzon_buffer_free(&re);
                    bzon_buffer_free(&js);
                    bzon_doc_free(doc);
                } else {
                    rejected++;
                    if (st != BZON_E_FORMAT && st != BZON_E_VERSION && st != BZON_E_ALMANAC_MISMATCH &&
                        st != BZON_E_UNSUPPORTED) {
                        fprintf(stderr, "  offset %zu mask %02X: %s\n", off, masks[m], bzon_status_str(st));
                        test_current_failed_ = 1;
                    }
                }
                bzon_reader *r;
                if (bzon_reader_open(a, b, bin.size, NULL, NULL, &r, NULL) == BZON_OK) {
                    walk_lazily(bzon_root(r), 0);
                    bzon_reader_close(r);
                }
            }
        }
        /* Every truncation. */
        for (size_t len = 0; len < bin.size; len += step) {
            bzon_reader *r;
            if (bzon_reader_open(a, bin.data, len, NULL, NULL, &r, NULL) == BZON_OK) {
                walk_lazily(bzon_root(r), 0);
                bzon_reader_close(r);
            }
        }
        free(b);
        bzon_buffer_free(&bin);
        bzon_almanac_free(a);
        free(atext);
        free(jtext);
    }
    printf("     corruptions: %ld rejected, %ld accepted (%ld NaN)\n", rejected, accepted, nan_cases);
}

static void test_depth(void) {
    bzon_almanac *a = alm("{\"$id\": 7, \"$defs\": {\"node\": {\"type\": \"object\", \"properties\": {"
                          "\"children\": {\"type\": \"array\", \"items\": {\"$ref\": \"#/$defs/node\"}}}}},"
                          "\"$ref\": \"#/$defs/node\"}");
    CHECK(a);
    bzon_buffer j = { 0 }, bin = { 0 }, text = { 0 };
    for (int i = 0; i < 200; i++) CHECK(bzon_buf_puts(&j, "{\"children\": ["));
    CHECK(bzon_buf_puts(&j, "{}"));
    for (int i = 0; i < 200; i++) CHECK(bzon_buf_puts(&j, "]}"));
    CHECK(bzon_buf_putc(&j, '\0'));
    CHECK_EQ(encode(a, (const char *)j.data, 0, &bin), BZON_OK);
    bzon_error e;
    CHECK_EQ(bzon_decode_json(a, bin.data, bin.size, NULL, 0, &text, &e), BZON_E_LIMIT);
    CHECK_EQ(text.size, 0);
    bzon_decode_opts o = { 0, 401, false, false, false };
    CHECK_EQ(bzon_decode_json(a, bin.data, bin.size, &o, 0, &text, &e), BZON_OK);
    CHECK(text.size == j.size - 1 - 200);   /* no spaces after the colons */
    bzon_reader *r;
    CHECK_EQ(bzon_reader_open(a, bin.data, bin.size, NULL, NULL, &r, &e), BZON_OK);
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *v;
    CHECK_EQ(bzon_cursor_to_value(bzon_root(r), d, &v), BZON_E_LIMIT);   /* reader's limit */
    bzon_cursor c;
    CHECK_EQ(bzon_cursor_path(bzon_root(r), "/children/0/children/0", &c), BZON_OK);
    bzon_reader_close(r);
    bzon_doc_free(d);
    bzon_buffer_free(&j);
    bzon_buffer_free(&bin);
    bzon_buffer_free(&text);
    bzon_almanac_free(a);
}

static void test_oom(void) {
    size_t alen, jlen;
    char *atext = read_file("samples/employees.almanac.json", &alen);
    char *jtext = read_file("samples/employees.json", &jlen);
    CHECK(atext && jtext);
    bzon_almanac *a = NULL;
    CHECK_EQ(bzon_almanac_from_json(atext, alen, NULL, &a, NULL), BZON_OK);
    bzon_buffer bin = { 0 }, ref = { 0 };
    CHECK_EQ(bzon_encode_json(a, jtext, jlen, NULL, &bin, NULL), BZON_OK);
    CHECK_EQ(bzon_decode_json(a, bin.data, bin.size, NULL, 0, &ref, NULL), BZON_OK);

    for (int which = 0; which < 3; which++) {
        bool done = false;
        for (long fail = 0; !done && fail < 100000; fail++) {
            counting cnt = { 0, 0, fail };
            bzon_allocator al = { c_alloc, c_realloc, c_free, &cnt };
            bzon_status st;
            if (which == 0) {
                bzon_doc *doc;
                bzon_value *v;
                st = bzon_decode(a, bin.data, bin.size, NULL, &al, &doc, &v, NULL);
                if (st == BZON_OK) bzon_doc_free(doc);
            } else if (which == 1) {
                bzon_buffer out = { 0 };
                out.alloc = &al;
                st = bzon_decode_json(a, bin.data, bin.size, NULL, 0, &out, NULL);
                if (st == BZON_OK) CHECK(out.size == ref.size && memcmp(out.data, ref.data, ref.size) == 0);
                else CHECK_EQ(out.size, 0);
                bzon_buffer_free(&out);
            } else {
                bzon_reader *r;
                st = bzon_reader_open(a, bin.data, bin.size, NULL, &al, &r, NULL);
                if (st == BZON_OK) {
                    void *m;
                    size_t len;
                    bzon_cursor c;
                    CHECK_EQ(bzon_cursor_path(bzon_root(r), "/0/employee/name", &c), BZON_OK);
                    st = bzon_cursor_data_alloc(c, &m, &len);
                    if (st == BZON_OK) bzon_free(r, m, len);
                    bzon_reader_close(r);
                }
            }
            if (st == BZON_OK) done = true;
            else CHECK_EQ(st, BZON_E_NOMEM);
            CHECK_EQ(cnt.live, 0);
        }
        CHECK(done);
    }
    bzon_buffer_free(&bin);
    bzon_buffer_free(&ref);
    bzon_almanac_free(a);
    free(atext);
    free(jtext);
}

/* ---- JSON output of trees and number formatting -------------------------------- */

static void test_json_write(void) {
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *o = bzon_new_object(d), *arr = bzon_new_array(d);
    CHECK_EQ(bzon_object_set(o, "b", bzon_new_blob(d, "\xFF", 1)), BZON_OK);
    CHECK_EQ(bzon_object_set(o, "f", bzon_new_float(d, 0.1)), BZON_OK);
    CHECK_EQ(bzon_object_set(o, "a", arr), BZON_OK);
    CHECK_EQ(bzon_array_push(arr, bzon_new_float(d, 2)), BZON_OK);
    CHECK_EQ(bzon_array_push(arr, bzon_new_int(d, -2)), BZON_OK);
    CHECK_EQ(bzon_array_push(arr, bzon_new_string(d, "q\"", 2)), BZON_OK);
    bzon_buffer out = { 0 };
    bzon_error e;
    CHECK_EQ(bzon_json_write(o, 0, &out, &e), BZON_OK);
    const char *want = "{\"b\":\"/w==\",\"f\":0.1,\"a\":[2.0,-2,\"q\\\"\"]}";
    CHECK(out.size == strlen(want) && memcmp(out.data, want, out.size) == 0);
    size_t before = out.size;
    CHECK_EQ(bzon_array_push(arr, bzon_new_float(d, (double)NAN)), BZON_OK);
    CHECK_EQ(bzon_json_write(o, 0, &out, &e), BZON_E_RANGE);
    CHECK_STR(e.path, "/a/3");
    CHECK_STR(e.message, "NaN has no JSON form");
    CHECK_EQ(out.size, before);
    CHECK_EQ(bzon_json_write(NULL, 0, &out, &e), BZON_E_ARG);
    CHECK_EQ(bzon_json_write(o, 2, &out, &e), BZON_E_ARG);
    bzon_buffer_free(&out);
    bzon_doc_free(d);
}

static void test_format_float(void) {
    struct { double d; unsigned bits; const char *s; } v[] = {
        { 0.1, 64, "0.1" }, { 1.0 / 3, 64, "0.3333333333333333" }, { 100, 64, "100.0" },
        { -0.0, 64, "-0.0" }, { 1e20, 64, "1e+20" }, { 1e-7, 64, "1e-7" }, { 1e-5, 64, "0.00001" }, { 1.5e15, 64, "1500000000000000.0" }, { 1e16, 64, "1e+16" },
        { 5e-324, 64, "5e-324" }, { DBL_MAX, 64, "1.7976931348623157e+308" },
        { 123456789012345678.0, 64, "1.2345678901234568e+17" },
        { (double)6.1f, 32, "6.1" }, { (double)FLT_MAX, 32, "3.4028235e+38" },
        { (double)FLT_TRUE_MIN, 32, "1e-45" }, { (double)16777216.0f, 32, "16777216.0" },
        { 65504, 16, "65500.0" }, { 0x1p-24, 16, "6e-8" }, { 1234.5, 64, "1234.5" }, { -2.5e-3, 64, "-0.0025" }, { 0.0999755859375, 16, "0.1" },
    };
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
        char out[32];
        size_t n = bzon_format_float(v[i].d, v[i].bits, out);
        if (strcmp(out, v[i].s) != 0 || n != strlen(out)) {
            fprintf(stderr, "  %a/%u -> %s, want %s\n", v[i].d, v[i].bits, out, v[i].s);
            test_current_failed_ = 1;
        }
    }
    /* Every f16 value round-trips through its text. */
    for (uint32_t h = 0; h < 0x7C00; h++) {
        char out[32];
        double d = bzon_f16_to_f64((uint16_t)h);
        bzon_format_float(d, 16, out);
        uint16_t back;
        CHECK(bzon_f64_to_f16(strtod(out, NULL), &back) && back == h);
    }

    /* A locale with a decimal comma changes neither output nor parsing. */
    if (setlocale(LC_NUMERIC, "de_DE.UTF-8") || setlocale(LC_NUMERIC, "de_DE")) {
        char out[32];
        bzon_format_float(0.5, 64, out);
        CHECK_STR(out, "0.5");
        bzon_doc *d = bzon_doc_new(NULL);
        bzon_value *v1;
        CHECK_EQ(bzon_json_parse("1.25", 4, d, &v1, NULL), BZON_OK);
        CHECK(bzon_value_float(v1) == 1.25);
        bzon_doc_free(d);
        setlocale(LC_NUMERIC, "C");
    } else {
        printf("     (no de_DE locale: decimal-comma check skipped)\n");
    }
}

int main(void) {
    RUN(test_spec_example);
    RUN(test_round_trips);
    RUN(test_samples);
    RUN(test_cursor);
    RUN(test_scalar_access);
    RUN(test_header);
    RUN(test_edited_almanac);
    RUN(test_structure);
    RUN(test_arrays_malformed);
    RUN(test_corruption);
    RUN(test_depth);
    RUN(test_oom);
    RUN(test_json_write);
    RUN(test_format_float);
    return TEST_EXIT();
}
