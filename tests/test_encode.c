/* Tests for the value tree, the encoder and the JSON bridge (milestone 3). */
#include "bzon.h"
#include "test.h"
#include "util.h"

#include <float.h>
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

static size_t unhex(const char *s, uint8_t *out) {
    size_t n = 0;
    int hi = -1;
    for (; *s; s++) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
        else if (*s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
        else continue;
        if (hi < 0) hi = d;
        else { out[n++] = (uint8_t)(hi << 4 | d); hi = -1; }
    }
    return n;
}

static void print_hex(const char *label, const uint8_t *p, size_t n) {
    fprintf(stderr, "  %s:", label);
    for (size_t i = 0; i < n; i++) fprintf(stderr, " %02X", p[i]);
    fprintf(stderr, "\n");
}

/* Encode `value` (JSON) with almanac `alm_json` ($id 7) and no checksum, and compare the
 * data section with `data_hex` and the flags byte with `flags`. */
static int enc_matches(const char *alm_json, const char *value, uint8_t flags, const char *data_hex) {
    bzon_almanac *a = alm(alm_json);
    if (!a) return 0;
    bzon_buffer out = { 0 };
    bzon_error e;
    bzon_encode_opts o = { BZON_ENC_NO_CHECKSUM, -1, 0, 0 };
    bzon_status st = bzon_encode_json(a, value, strlen(value), &o, &out, &e);
    int ok = 0;
    if (st != BZON_OK) {
        fprintf(stderr, "  encode error %s: %s at %s\n", bzon_status_str(st), e.message, e.path);
    } else {
        uint8_t want[1024];
        size_t n = unhex(data_hex, want + 10);
        want[0] = 0x2C; want[1] = 0xB0; want[2] = 1; want[3] = 7; want[4] = 0; want[5] = flags;
        bzon_put_le(want + 6, bzon_almanac_fingerprint(a), 4);
        ok = out.size == n + 10 && memcmp(out.data, want, n + 10) == 0;
        if (!ok) {
            print_hex("got ", out.data, out.size);
            print_hex("want", want, n + 10);
        }
    }
    bzon_buffer_free(&out);
    bzon_almanac_free(a);
    return ok;
}

/* ---- SPEC §8 golden test ------------------------------------------------ */

static const char address_almanac[] =
    "{\"$id\": 1, \"description\": \"Address\", \"type\": \"object\", \"properties\": {"
    "\"streetAddress\": {\"type\": \"string\", \"max_length\": 100, \"required\": true},"
    "\"city\": {\"type\": \"string\", \"max_length\": 100, \"required\": true},"
    "\"state\": {\"enum\": [\"CO\", \"WY\", \"UT\", \"NM\", \"TX\"], \"required\": true},"
    "\"zip\": {\"type\": \"string\", \"length\": 5, \"required\": true},"
    "\"zip_ext\": {\"type\": \"string\", \"length\": 4}}}";

static const char spec8_hex[] =
    "2C B0 01 01 00 10 FC 41 BF AD"
    "00 1D 00"
    "01 09 00 31 20 4D 61 69 6E 20 53 74"
    "02 06 00 44 65 6E 76 65 72"
    "03 00"
    "04 38 30 32 30 32"
    "B4 FE 59 E7";

static void test_spec_example(void) {
    bzon_almanac *a = alm(address_almanac);
    CHECK(a);
    uint8_t want[64];
    size_t n = unhex(spec8_hex, want);
    CHECK_EQ(n, 46);

    /* From JSON. */
    const char *json = "{ \"streetAddress\": \"1 Main St\", \"city\": \"Denver\", \"state\": \"CO\", \"zip\": \"80202\" }";
    bzon_buffer out = { 0 };
    bzon_error e;
    CHECK_EQ(bzon_encode_json(a, json, strlen(json), NULL, &out, &e), BZON_OK);
    CHECK_EQ(out.size, 46);
    CHECK(memcmp(out.data, want, 46) == 0);
    CHECK_EQ(bzon_crc32(0, out.data + 10, 32), 0xE759FEB4u);

    /* From a tree built in C, in a different member order. */
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *root = bzon_new_object(d);
    CHECK_EQ(bzon_object_set(root, "zip", bzon_new_string(d, "80202", 5)), BZON_OK);
    CHECK_EQ(bzon_object_set(root, "state", bzon_new_string(d, "CO", 2)), BZON_OK);
    CHECK_EQ(bzon_object_set(root, "city", bzon_new_string(d, "Denver", 6)), BZON_OK);
    CHECK_EQ(bzon_object_set(root, "streetAddress", bzon_new_string(d, "1 Main St", 9)), BZON_OK);
    bzon_buffer out2 = { 0 };
    CHECK_EQ(bzon_encode(a, root, NULL, &out2, &e), BZON_OK);
    CHECK_EQ(out2.size, 46);
    CHECK(memcmp(out2.data, want, 46) == 0);

    /* Without the checksum: 42 bytes, C flag clear. */
    bzon_buffer out3 = { 0 };
    bzon_encode_opts o = { BZON_ENC_NO_CHECKSUM, -1, 0, 0 };
    CHECK_EQ(bzon_encode(a, root, &o, &out3, &e), BZON_OK);
    CHECK_EQ(out3.size, 42);
    CHECK_EQ(out3.data[5], 0x00);
    CHECK(memcmp(out3.data + 6, want + 6, 36) == 0);

    bzon_buffer_free(&out);
    bzon_buffer_free(&out2);
    bzon_buffer_free(&out3);
    bzon_doc_free(d);
    bzon_almanac_free(a);
}

/* ---- Exact encodings ----------------------------------------------------- */

#define ROOT(type_json) "{\"$id\": 7, " type_json "}"

static void test_scalars(void) {
    CHECK(enc_matches(ROOT("\"type\": \"bool\""), "true", 0x00, "00 01"));
    CHECK(enc_matches(ROOT("\"type\": \"u8\""), "255", 0x00, "00 FF"));
    CHECK(enc_matches(ROOT("\"type\": \"s8\""), "-1", 0x00, "00 FF"));
    CHECK(enc_matches(ROOT("\"type\": \"u16\""), "513", 0x00, "00 01 02"));
    CHECK(enc_matches(ROOT("\"type\": \"s16\""), "-32768", 0x00, "00 00 80"));
    CHECK(enc_matches(ROOT("\"type\": \"u32\""), "4294967295", 0x00, "00 FF FF FF FF"));
    CHECK(enc_matches(ROOT("\"type\": \"s32\""), "-2", 0x00, "00 FE FF FF FF"));
    CHECK(enc_matches(ROOT("\"type\": \"u64\""), "18446744073709551615", 0x00,
                      "00 FF FF FF FF FF FF FF FF"));
    CHECK(enc_matches(ROOT("\"type\": \"s64\""), "-9223372036854775808", 0x00,
                      "00 00 00 00 00 00 00 00 80"));
    /* Integral floats are accepted for integer types. */
    CHECK(enc_matches(ROOT("\"type\": \"u8\""), "2.0", 0x00, "00 02"));
    CHECK(enc_matches(ROOT("\"type\": \"s16\""), "-1e2", 0x00, "00 9C FF"));
    CHECK(enc_matches(ROOT("\"type\": \"f16\""), "1", 0x00, "00 00 3C"));
    CHECK(enc_matches(ROOT("\"type\": \"f16\""), "-0.0", 0x00, "00 00 80"));
    CHECK(enc_matches(ROOT("\"type\": \"f32\""), "1.5", 0x00, "00 00 00 C0 3F"));
    CHECK(enc_matches(ROOT("\"type\": \"f32\""), "6.1", 0x00, "00 33 33 C3 40"));
    CHECK(enc_matches(ROOT("\"type\": \"f64\""), "-2", 0x00, "00 00 00 00 00 00 00 00 C0"));
    CHECK(enc_matches(ROOT("\"enum\": [\"a\", \"b\", \"c\"]"), "\"c\"", 0x00, "00 02"));
    CHECK(enc_matches(ROOT("\"type\": \"string\""), "\"hi\"", 0x00, "00 02 00 68 69"));
    CHECK(enc_matches(ROOT("\"type\": \"string\", \"length\": 2"), "\"hi\"", 0x00, "00 68 69"));
    CHECK(enc_matches(ROOT("\"type\": \"string\""), "\"\"", 0x00, "00 00 00"));
    CHECK(enc_matches(ROOT("\"type\": \"blob\""), "\"AQID\"", 0x00, "00 03 00 01 02 03"));
    CHECK(enc_matches(ROOT("\"type\": \"blob\", \"length\": 2"), "\"AQI=\"", 0x00, "00 01 02"));
    /* compress: codec tag 0x00 (stored) before the bytes, and never fixed-size. */
    CHECK(enc_matches(ROOT("\"type\": \"string\", \"compress\": true"), "\"hi\"", 0x00,
                      "00 03 00 00 68 69"));
    CHECK(enc_matches(ROOT("\"type\": \"blob\", \"compress\": true, \"length\": 1"), "\"/w==\"",
                      0x00, "00 02 00 00 FF"));
}

static void test_nullable(void) {
    /* A nullable value is never fixed-size (SPEC §4.3), so it has a presence tag and a len. */
    CHECK(enc_matches(ROOT("\"type\": \"u16\", \"nullable\": true"), "null", 0x00, "00 00"));
    CHECK(enc_matches(ROOT("\"type\": \"u16\", \"nullable\": true"), "5", 0x00, "00 01 02 00 05 00"));
    CHECK(enc_matches(ROOT("\"type\": \"string\", \"nullable\": true"), "\"x\"", 0x00,
                      "00 01 01 00 78"));
    /* Nullable through a $ref, or at the point of use. */
    CHECK(enc_matches("{\"$id\": 7, \"$defs\": {\"n\": {\"type\": \"u8\", \"nullable\": true}},"
                      " \"$ref\": \"#/$defs/n\"}", "null", 0x00, "00 00"));
    CHECK(enc_matches("{\"$id\": 7, \"$defs\": {\"n\": {\"type\": \"u8\"}},"
                      " \"$ref\": \"#/$defs/n\", \"nullable\": true}", "9", 0x00, "00 01 01 00 09"));
    CHECK(enc_matches("{\"$id\": 7, \"$defs\": {\"n\": {\"type\": \"u8\"}},"
                      " \"$ref\": \"#/$defs/n\"}", "9", 0x00, "00 09"));
}

static void test_arrays(void) {
    /* Count fixed, packed: no framing at all. */
    CHECK(enc_matches(ROOT("\"type\": \"array\", \"items\": {\"type\": \"u8\"}, \"length\": 3"),
                      "[1, 2, 3]", 0x00, "00 01 02 03"));
    /* Count variable, packed: len, N, elements. */
    CHECK(enc_matches(ROOT("\"type\": \"array\", \"items\": {\"type\": \"u8\"}"),
                      "[1, 2, 3]", 0x00, "00 05 00 03 00 01 02 03"));
    CHECK(enc_matches(ROOT("\"type\": \"array\", \"items\": {\"type\": \"u8\"}"),
                      "[]", 0x00, "00 02 00 00 00"));
    /* Count fixed, unpacked: len, end[], elements without len. */
    CHECK(enc_matches(ROOT("\"type\": \"array\", \"items\": {\"type\": \"string\"}, \"length\": 2"),
                      "[\"a\", \"bc\"]", 0x00, "00 07 00 01 00 03 00 61 62 63"));
    /* Count variable, unpacked: len, N, end[], elements. */
    CHECK(enc_matches(ROOT("\"type\": \"array\", \"items\": {\"type\": \"string\"}"),
                      "[\"a\", \"bc\"]", 0x00, "00 09 00 02 00 01 00 03 00 61 62 63"));
    /* Nullable elements: presence tag, then the payload (no len). */
    CHECK(enc_matches(ROOT("\"type\": \"array\", \"items\": {\"type\": \"string\", \"nullable\": true}"),
                      "[null, \"x\"]", 0x00, "00 09 00 02 00 01 00 03 00 00 01 78"));
    /* prefixItems, mixed fixed and variable: unpacked; fixed elements are bare payloads. */
    CHECK(enc_matches(ROOT("\"type\": \"array\", \"prefixItems\": [{\"type\": \"u8\"}, {\"type\": \"string\"}]"),
                      "[5, \"hi\"]", 0x00, "00 07 00 01 00 03 00 05 68 69"));
    /* prefixItems and items, variable count, fewer elements than the prefix. */
    CHECK(enc_matches(ROOT("\"type\": \"array\", \"prefixItems\": [{\"type\": \"u16\"}],"
                           " \"items\": {\"type\": \"u8\"}"),
                      "[258, 3, 4]", 0x00, "00 06 00 03 00 02 01 03 04"));
    CHECK(enc_matches(ROOT("\"type\": \"array\", \"prefixItems\": [{\"type\": \"u16\"}],"
                           " \"items\": {\"type\": \"u8\"}"),
                      "[]", 0x00, "00 02 00 00 00"));
    /* Nested fixed-size arrays (vec3 of f16) inside a packed array. */
    CHECK(enc_matches(ROOT("\"type\": \"array\", \"items\": {\"type\": \"array\", \"length\": 2,"
                           " \"items\": {\"type\": \"f16\"}}"),
                      "[[1, 2], [-2, 0.5]]", 0x00, "00 0A 00 02 00 00 3C 00 40 00 C0 00 38"));
}

static void test_objects(void) {
    const char *a =
        ROOT("\"type\": \"object\", \"properties\": {"
             "\"a\": {\"type\": \"u8\"},"
             "\"b\": {\"type\": \"string\", \"nullable\": true},"
             "\"c\": {\"type\": \"object\", \"properties\": {\"d\": {\"type\": \"bool\"}}}}");
    /* Absent properties are omitted; present-but-null keeps its key and tag. Key blocks
     * follow almanac order whatever the order in the input. */
    CHECK(enc_matches(a, "{\"c\": {\"d\": true}, \"b\": null}", 0x00,
                      "00 07 00 02 00 03 02 00 04 01"));
    CHECK(enc_matches(a, "{}", 0x00, "00 00 00"));
    CHECK(enc_matches(a, "{\"a\": 1, \"c\": {}}", 0x00, "00 05 00 01 01 03 00 00"));
    /* A repeated JSON key: the last value wins. */
    CHECK(enc_matches(a, "{\"a\": 1, \"a\": 2}", 0x00, "00 02 00 01 02"));

    /* The recursive scene graph (SPEC §4.7, example 3). */
    const char *scene =
        "{\"$id\": 7, \"$defs\": {"
        "\"vec3\": {\"type\": \"array\", \"items\": {\"type\": \"f32\"}, \"length\": 3},"
        "\"node\": {\"type\": \"object\", \"properties\": {"
        "\"name\": {\"type\": \"string\", \"max_length\": 64, \"required\": true},"
        "\"position\": {\"$ref\": \"#/$defs/vec3\", \"required\": true},"
        "\"mesh\": {\"type\": \"string\", \"nullable\": true},"
        "\"children\": {\"type\": \"array\", \"items\": {\"$ref\": \"#/$defs/node\"}}}}},"
        "\"$ref\": \"#/$defs/node\"}";
    CHECK(enc_matches(scene,
                      "{\"name\": \"r\", \"position\": [0, 0, 1], \"mesh\": null,"
                      " \"children\": [{\"name\": \"c\", \"position\": [0, 0, 0]}]}",
                      0x00,
                      "00 2B 00"                               /* root len 43 */
                      "01 01 00 72"                            /* name "r" */
                      "02 00 00 00 00 00 00 00 00 00 00 80 3F" /* position, 12 bytes */
                      "03 00"                                  /* mesh null */
                      "04 15 00 01 00 11 00"                   /* children: len 21, N 1, end[0] 17 */
                      "01 01 00 63"                            /* child name "c" */
                      "02 00 00 00 00 00 00 00 00 00 00 00 00"));
}

static void test_widths(void) {
    /* I = 2 once there are more than 255 keys. */
    bzon_buffer j = { 0 };
    CHECK(bzon_buf_puts(&j, "{\"$id\": 7, \"type\": \"object\", \"properties\": {"));
    for (int i = 1; i <= 300; i++) {
        char p[64];
        snprintf(p, sizeof p, "%s\"p%d\": {\"type\": \"u8\"}", i > 1 ? "," : "", i);
        CHECK(bzon_buf_puts(&j, p));
    }
    CHECK(bzon_buf_puts(&j, "}}"));
    CHECK(bzon_buf_putc(&j, '\0'));
    CHECK(enc_matches((const char *)j.data, "{\"p300\": 9, \"p1\": 1}", 0x08,
                      "00 00 06 00 01 00 01 2C 01 09"));
    bzon_buffer_free(&j);

    /* Enums with more than 256 values use two bytes. */
    CHECK(bzon_buf_puts(&j, "{\"$id\": 7, \"enum\": ["));
    for (int i = 0; i < 300; i++) {
        char p[32];
        snprintf(p, sizeof p, "%s\"v%d\"", i ? "," : "", i);
        CHECK(bzon_buf_puts(&j, p));
    }
    CHECK(bzon_buf_puts(&j, "]}"));
    CHECK(bzon_buf_putc(&j, '\0'));
    CHECK(enc_matches((const char *)j.data, "\"v299\"", 0x00, "00 2B 01"));
    bzon_buffer_free(&j);

    /* W: the smallest width that holds every length, count and offset. The root object's
     * len is 1 (key) + W (blob len) + n, so n = 65532 is the largest blob with W = 2. */
    bzon_almanac *a = alm(ROOT("\"type\": \"object\", \"properties\": {\"b\": {\"type\": \"blob\"}}"));
    CHECK(a);
    static uint8_t big[70000];
    const size_t sizes[] = { 65532, 65533 };
    const uint8_t flags[] = { 0x10, 0x12 };
    for (int k = 0; k < 2; k++) {
        bzon_doc *d = bzon_doc_new(NULL);
        bzon_value *root = bzon_new_object(d);
        CHECK_EQ(bzon_object_set(root, "b", bzon_new_blob(d, big, sizes[k])), BZON_OK);
        bzon_buffer out = { 0 };
        bzon_error e;
        CHECK_EQ(bzon_encode(a, root, NULL, &out, &e), BZON_OK);
        unsigned w = k ? 3 : 2;
        CHECK_EQ(out.data[5], flags[k]);
        CHECK_EQ(out.size, 10 + 1 + w + 1 + w + sizes[k] + 4);
        CHECK_EQ(bzon_get_le(out.data + 11, w), 1 + w + sizes[k]);
        bzon_buffer_free(&out);
        bzon_doc_free(d);
    }
    bzon_almanac_free(a);

    /* Counts count too: zero-size elements make N larger than any length. */
    a = alm(ROOT("\"type\": \"array\", \"items\": {\"type\": \"string\", \"length\": 0}"));
    CHECK(a);
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *arr = bzon_new_array(d);
    for (int i = 0; i < 65536; i++) CHECK_EQ(bzon_array_push(arr, bzon_new_string(d, "", 0)), BZON_OK);
    bzon_buffer out = { 0 };
    CHECK_EQ(bzon_encode(a, arr, NULL, &out, NULL), BZON_OK);
    CHECK_EQ(out.data[5], 0x12);                       /* W = 3 */
    CHECK_EQ(out.size, 10 + 1 + 3 + 3 + 4);             /* root id, len, N, CRC */
    CHECK_EQ(bzon_get_le(out.data + 11, 3), 3);
    CHECK_EQ(bzon_get_le(out.data + 14, 3), 65536);
    bzon_buffer_free(&out);
    bzon_doc_free(d);
    bzon_almanac_free(a);
}

/* ---- Errors ------------------------------------------------------------- */

typedef struct err_case {
    const char *almanac;
    const char *json;
    bzon_status status;
    const char *path;
    const char *message;   /* substring */
    const char *at;        /* the error offset is where this text first occurs in json */
} err_case;

#define NUMS ROOT("\"type\": \"object\", \"properties\": {"                                  \
    "\"u\": {\"type\": \"u8\"}, \"s\": {\"type\": \"s16\"}, \"f\": {\"type\": \"f16\"},"   \
    "\"g\": {\"type\": \"f32\"}, \"b\": {\"type\": \"blob\"},"                              \
    "\"l\": {\"type\": \"array\", \"items\": {\"type\": \"u8\"}, \"length\": 2},"           \
    "\"t\": {\"type\": \"array\", \"prefixItems\": [{\"type\": \"u8\"}]},"                 \
    "\"v\": {\"type\": \"array\", \"items\": {\"type\": \"u8\"}},"                          \
    "\"n\": {\"type\": \"bool\"}, \"e\": {\"enum\": [\"x\"]}, \"x\": {\"type\": \"u64\"},"  \
    "\"a/b\": {\"type\": \"s64\"}}")

static const err_case err_cases[] = {
    { address_almanac, "{\"streetAddress\": \"x\", \"city\": \"y\", \"state\": \"CO\"}",
      BZON_E_TYPE, "", "missing required property \"zip\"", "{" },
    { address_almanac, "{\"streetAddress\": \"x\", \"city\": \"y\", \"state\": \"ZZ\", \"zip\": \"80202\"}",
      BZON_E_TYPE, "/state", "\"ZZ\" is not one of the enum values", "\"ZZ\"" },
    { address_almanac, "{\"streetAddress\": \"x\", \"city\": \"y\", \"state\": \"CO\", \"zip\": \"8020\"}",
      BZON_E_TYPE, "/zip", "string has 4 bytes, but its length must be 5", "\"8020\"" },
    { address_almanac, "{\"streetAddress\": \"x\", \"city\": \"y\", \"state\": \"CO\", \"zip\": \"80202\", \"foo\": 1}",
      BZON_E_TYPE, "/foo", "unknown property \"foo\"", "1}" },
    { address_almanac, "{\"streetAddress\": \"x\", \"city\": 5, \"state\": \"CO\", \"zip\": \"80202\"}",
      BZON_E_TYPE, "/city", "expected string, got integer", "5," },
    { address_almanac, "{\"streetAddress\": null, \"city\": \"y\", \"state\": \"CO\", \"zip\": \"80202\"}",
      BZON_E_TYPE, "/streetAddress", "expected string, got null", "null" },
    { address_almanac, "  []", BZON_E_TYPE, "", "expected object, got array", "[" },
    { NUMS, "{\"u\": 256}", BZON_E_RANGE, "/u", "256 does not fit in u8", "256" },
    { NUMS, "{\"u\": -1}", BZON_E_RANGE, "/u", "-1 does not fit in u8", "-1" },
    { NUMS, "{\"u\": 1.5}", BZON_E_TYPE, "/u", "expected u8, got non-integral number 1.5", "1.5" },
    { NUMS, "{\"u\": 1e300}", BZON_E_RANGE, "/u", "does not fit in u8", "1e300" },
    { NUMS, "{\"u\": \"1\"}", BZON_E_TYPE, "/u", "expected u8, got string", "\"1\"" },
    { NUMS, "{\"s\": -32769}", BZON_E_RANGE, "/s", "-32769 does not fit in s16", "-32769" },
    { NUMS, "{\"s\": 32768}", BZON_E_RANGE, "/s", "32768 does not fit in s16", "32768" },
    { NUMS, "{\"x\": 18446744073709551616}", BZON_E_RANGE, "/x", "does not fit in u64", "1844" },
    { NUMS, "{\"a/b\": 9223372036854775808}", BZON_E_RANGE, "/a~1b",
      "9223372036854775808 does not fit in s64", "9223" },
    { NUMS, "{\"f\": 65520}", BZON_E_RANGE, "/f", "65520 does not fit in f16", "65520" },
    { NUMS, "{\"g\": 1e39}", BZON_E_RANGE, "/g", "does not fit in f32", "1e39" },
    { NUMS, "{\"g\": true}", BZON_E_TYPE, "/g", "expected f32, got boolean", "true" },
    { NUMS, "{\"b\": \"AQJ=\"}", BZON_E_TYPE, "/b", "standard base64 with padding", "\"AQJ=\"" },
    { NUMS, "{\"b\": \"AQI\"}", BZON_E_TYPE, "/b", "base64", "\"AQI\"" },
    { NUMS, "{\"b\": \"AQID\\n\"}", BZON_E_TYPE, "/b", "base64", "\"AQID" },
    { NUMS, "{\"b\": 1}", BZON_E_TYPE, "/b", "expected blob, got integer", "1}" },
    { NUMS, "{\"l\": [1]}", BZON_E_TYPE, "/l", "array has 1 elements, but must have 2", "[1]" },
    { NUMS, "{\"t\": [1, 2]}", BZON_E_TYPE, "/t", "array has 2 elements, but must have 1", "[1, 2]" },
    { NUMS, "{\"v\": [1, 300]}", BZON_E_RANGE, "/v/1", "300 does not fit in u8", "300" },
    { NUMS, "{\"v\": {}}", BZON_E_TYPE, "/v", "expected array, got object", "{}" },
    { NUMS, "{\"n\": \"true\"}", BZON_E_TYPE, "/n", "expected bool, got string", "\"true\"" },
    { NUMS, "{\"e\": 0}", BZON_E_TYPE, "/e", "expected enum, got integer", "0}" },
    { NUMS, "{\"u\": 1, \"q~\": 1}", BZON_E_TYPE, "/q~0", "unknown property \"q~\"", "1}" },
    { NUMS, "{\"u\": 1e400}", BZON_E_RANGE, "", "number 1e400 is out of range", "1e400" },
    { NUMS, "{\"u\": 1,}", BZON_E_JSON, "", "", "}" },
};

static void test_errors(void) {
    for (size_t i = 0; i < sizeof err_cases / sizeof *err_cases; i++) {
        const err_case *t = &err_cases[i];
        bzon_almanac *a = alm(t->almanac);
        CHECK(a);
        bzon_buffer out = { 0 };
        CHECK(bzon_buf_puts(&out, "keep"));
        bzon_error e;
        bzon_status st = bzon_encode_json(a, t->json, strlen(t->json), NULL, &out, &e);
        const char *at = strstr(t->json, t->at);
        size_t offset = at ? (size_t)(at - t->json) : 9999;
        if (st != t->status || strcmp(e.path, t->path) != 0 || !strstr(e.message, t->message) ||
            e.offset != offset || strncmp(e.message, "line 1, column ", 15) != 0 ||
            e.status != st || out.size != 4) {
            fprintf(stderr, "  case %zu (%s): got %s, path \"%s\", offset %llu (want %zu): %s\n",
                    i, t->json, bzon_status_str(st), e.path, (unsigned long long)e.offset,
                    offset, e.message);
            test_current_failed_ = 1;
        }
        bzon_buffer_free(&out);
        bzon_almanac_free(a);
    }
}

static void test_tree_errors(void) {
    bzon_almanac *a = alm(NUMS);
    CHECK(a);
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_buffer out = { 0 };
    bzon_error e;

    /* Invalid UTF-8 can only come from C. */
    bzon_almanac *as = alm(ROOT("\"type\": \"object\", \"properties\": {\"x\": {\"type\": \"string\"}}"));
    CHECK(as);
    bzon_value *o = bzon_new_object(d);
    CHECK_EQ(bzon_object_set(o, "x", bzon_new_string(d, "\xC0\x80", 2)), BZON_OK);
    CHECK_EQ(bzon_encode(as, o, NULL, &out, &e), BZON_E_TYPE);
    CHECK_STR(e.path, "/x");
    CHECK_STR(e.message, "string is not valid UTF-8");
    CHECK_EQ(e.offset, 0);
    bzon_almanac_free(as);

    /* Blobs accept BLOB and base64 STRING; floats accept integers; NaN and infinities
     * are not range errors. */
    o = bzon_new_object(d);
    CHECK_EQ(bzon_object_set(o, "b", bzon_new_blob(d, "\x01", 1)), BZON_OK);
    CHECK_EQ(bzon_object_set(o, "f", bzon_new_float(d, (double)INFINITY)), BZON_OK);
    CHECK_EQ(bzon_object_set(o, "g", bzon_new_float(d, (double)NAN)), BZON_OK);
    CHECK_EQ(bzon_object_set(o, "x", bzon_new_uint(d, UINT64_MAX)), BZON_OK);
    CHECK_EQ(bzon_object_set(o, "s", bzon_new_uint(d, 7)), BZON_OK);
    CHECK_EQ(bzon_encode(a, o, NULL, &out, &e), BZON_OK);
    CHECK_EQ(bzon_object_set(o, "s", bzon_new_int(d, INT64_MIN)), BZON_OK);
    CHECK_EQ(bzon_encode(a, o, NULL, &out, &e), BZON_E_RANGE);
    CHECK_STR(e.path, "/s");
    CHECK_STR(e.message, "-9223372036854775808 does not fit in s16");

    /* Unknown keys can be dropped instead. */
    o = bzon_new_object(d);
    CHECK_EQ(bzon_object_set(o, "zzz", bzon_new_null(d)), BZON_OK);
    CHECK_EQ(bzon_object_set(o, "u", bzon_new_uint(d, 3)), BZON_OK);
    size_t before = out.size;
    CHECK_EQ(bzon_encode(a, o, NULL, &out, &e), BZON_E_TYPE);
    CHECK_EQ(out.size, before);
    bzon_encode_opts ig = { BZON_ENC_IGNORE_UNKNOWN | BZON_ENC_NO_CHECKSUM, -1, 0, 0 };
    CHECK_EQ(bzon_encode(a, o, &ig, &out, &e), BZON_OK);
    uint8_t want[] = { 0x2C, 0xB0, 1, 7, 0, 0, 0, 0, 0, 0, 0, 2, 0, 1, 3 };
    bzon_put_le(want + 6, bzon_almanac_fingerprint(a), 4);
    CHECK_EQ(out.size - before, sizeof want);
    CHECK(memcmp(out.data + before, want, sizeof want) == 0);

    /* Arguments and options. */
    CHECK_EQ(bzon_encode(NULL, o, NULL, &out, &e), BZON_E_ARG);
    CHECK_EQ(bzon_encode(a, NULL, NULL, &out, &e), BZON_E_ARG);
    CHECK_EQ(bzon_encode(a, o, NULL, NULL, &e), BZON_E_ARG);
    bzon_encode_opts bad = { 1u << 7, -1, 0, 0 };
    CHECK_EQ(bzon_encode(a, o, &bad, &out, &e), BZON_E_ARG);
    bad = (bzon_encode_opts){ 0, 10, 0, 0 };
    CHECK_EQ(bzon_encode(a, o, &bad, &out, &e), BZON_E_ARG);
    bad = (bzon_encode_opts){ 0, -1, BZON_MAX_DEPTH_LIMIT + 1, 0 };
    CHECK_EQ(bzon_encode(a, o, &bad, &out, &e), BZON_E_ARG);
    bad = (bzon_encode_opts){ BZON_ENC_COMPRESS, -1, 0, 0 };
#ifdef BZON_HAVE_ZLIB
    CHECK_EQ(bzon_encode(a, o, &bad, &out, &e), BZON_E_TYPE);   /* the unknown key */
#else
    CHECK_EQ(bzon_encode(a, o, &bad, &out, &e), BZON_E_UNSUPPORTED);
#endif
    CHECK_EQ(bzon_encode_json(a, NULL, 3, NULL, &out, &e), BZON_E_ARG);
    CHECK_EQ(bzon_encode(a, o, NULL, &out, NULL), BZON_E_TYPE);   /* err may be NULL */

    bzon_buffer_free(&out);
    bzon_doc_free(d);
    bzon_almanac_free(a);
}

static void test_depth(void) {
    const char *scene =
        "{\"$id\": 7, \"$defs\": {\"node\": {\"type\": \"object\", \"properties\": {"
        "\"children\": {\"type\": \"array\", \"items\": {\"$ref\": \"#/$defs/node\"}}}}},"
        "\"$ref\": \"#/$defs/node\"}";
    bzon_almanac *a = alm(scene);
    CHECK(a);
    /* Each level is an object and an array, plus the innermost object: 127 levels nest
     * 255 containers, 128 levels 257. */
    for (int levels = 127; levels <= 128; levels++) {
        bzon_buffer j = { 0 };
        for (int i = 0; i < levels; i++) CHECK(bzon_buf_puts(&j, "{\"children\": ["));
        CHECK(bzon_buf_puts(&j, "{}"));
        for (int i = 0; i < levels; i++) CHECK(bzon_buf_puts(&j, "]}"));
        bzon_buffer out = { 0 };
        bzon_error e;
        bzon_status st = bzon_encode_json(a, (const char *)j.data, j.size, NULL, &out, &e);
        if (levels == 127) {
            CHECK_EQ(st, BZON_OK);
        } else {
            CHECK_EQ(st, BZON_E_LIMIT);
            CHECK(strstr(e.message, "nesting is deeper than 256"));
            bzon_encode_opts o = { 0, -1, 1000, 0 };
            CHECK_EQ(bzon_encode_json(a, (const char *)j.data, j.size, &o, &out, &e), BZON_OK);
        }
        bzon_buffer_free(&out);
        bzon_buffer_free(&j);
    }

    /* A tree that contains itself is stopped by the depth limit. */
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *o = bzon_new_object(d), *arr = bzon_new_array(d);
    CHECK_EQ(bzon_object_set(o, "children", arr), BZON_OK);
    CHECK_EQ(bzon_array_push(arr, o), BZON_OK);
    bzon_buffer out = { 0 };
    CHECK_EQ(bzon_encode(a, o, NULL, &out, NULL), BZON_E_LIMIT);
    bzon_buffer_free(&out);
    bzon_doc_free(d);
    bzon_almanac_free(a);
}

/* ---- Samples ------------------------------------------------------------ */

static void encode_sample(const char *name, size_t *json_size, size_t *bzon_size) {
    char path[128];
    size_t alen, jlen;
    snprintf(path, sizeof path, "samples/%s.almanac.json", name);
    char *atext = read_file(path, &alen);
    snprintf(path, sizeof path, "samples/%s.json", name);
    char *jtext = read_file(path, &jlen);
    *json_size = *bzon_size = 0;
    if (!atext || !jtext) { free(atext); free(jtext); return; }
    bzon_almanac *a = NULL;
    bzon_error e;
    if (bzon_almanac_from_json(atext, alen, NULL, &a, &e) == BZON_OK) {
        bzon_buffer out = { 0 };
        if (bzon_encode_json(a, jtext, jlen, NULL, &out, &e) == BZON_OK &&
            out.size > 14 && out.data[5] == (0x10 | ((out.data[5] >> 1 & 3) << 1)) &&
            bzon_get_le(out.data + out.size - 4, 4) ==
                bzon_crc32(0, out.data + 10, out.size - 14)) {
            *json_size = jlen;
            *bzon_size = out.size;
        } else {
            fprintf(stderr, "  %s: %s at %s\n", name, e.message, e.path);
        }
        bzon_buffer_free(&out);
        bzon_almanac_free(a);
    }
    free(atext);
    free(jtext);
}

static void test_samples(void) {
    const char *names[] = { "employees", "bios" };
    for (int i = 0; i < 2; i++) {
        size_t js, bs;
        encode_sample(names[i], &js, &bs);
        CHECK(bs > 0);
        CHECK(bs < js);
        printf("     %s: %zu bytes of JSON -> %zu bytes of BZON\n", names[i], js, bs);
    }
}

/* Out of memory at every allocation, through the buffer's allocator. */
static void test_oom(void) {
    size_t alen, jlen;
    char *atext = read_file("samples/employees.almanac.json", &alen);
    char *jtext = read_file("samples/employees.json", &jlen);
    CHECK(atext && jtext);
    bzon_almanac *a = NULL;
    CHECK_EQ(bzon_almanac_from_json(atext, alen, NULL, &a, NULL), BZON_OK);

    bzon_buffer ref = { 0 };
    CHECK_EQ(bzon_encode_json(a, jtext, jlen, NULL, &ref, NULL), BZON_OK);

    bool done = false;
    for (long fail = 0; !done && fail < 100000; fail++) {
        counting cnt = { 0, 0, fail };
        bzon_allocator al = { c_alloc, c_realloc, c_free, &cnt };
        bzon_buffer out = { 0 };
        out.alloc = &al;
        bzon_error e;
        bzon_status st = bzon_encode_json(a, jtext, jlen, NULL, &out, &e);
        if (st == BZON_OK) {
            done = true;
            CHECK(out.size == ref.size && memcmp(out.data, ref.data, ref.size) == 0);
        } else {
            CHECK_EQ(st, BZON_E_NOMEM);
            CHECK_EQ(out.size, 0);
        }
        bzon_buffer_free(&out);
        CHECK_EQ(cnt.live, 0);
    }
    CHECK(done);

    /* A doc that failed to allocate reports it when encoded. */
    counting cnt = { 0, 0, -1 };
    bzon_allocator al = { c_alloc, c_realloc, c_free, &cnt };
    bzon_doc *d = bzon_doc_new(&al);
    bzon_value *o = bzon_new_object(d);
    CHECK(o);
    cnt.fail_at = cnt.calls;
    static char big[20000];
    bzon_value *s = bzon_new_string(d, big, sizeof big);   /* needs its own chunk */
    CHECK(s == NULL);
    CHECK_EQ(bzon_object_set(o, "x", s), BZON_E_NOMEM);
    bzon_buffer out = { 0 };
    bzon_error e;
    CHECK_EQ(bzon_encode(a, o, NULL, &out, &e), BZON_E_NOMEM);
    bzon_doc_free(d);
    CHECK_EQ(cnt.live, 0);

    bzon_buffer_free(&ref);
    bzon_almanac_free(a);
    free(atext);
    free(jtext);
}

/* ---- Value tree ---------------------------------------------------------- */

static void test_tree(void) {
    bzon_doc *d = bzon_doc_new(NULL), *d2 = bzon_doc_new(NULL);
    CHECK(d && d2);
    bzon_value *o = bzon_new_object(d), *arr = bzon_new_array(d);

    /* Objects keep insertion order; set replaces in place; lookups use an index once
     * the object is large. */
    for (int i = 0; i < 100; i++) {
        char k[16];
        snprintf(k, sizeof k, "k%d", i);
        CHECK_EQ(bzon_object_set(o, k, bzon_new_int(d, i)), BZON_OK);
    }
    CHECK_EQ(bzon_object_set(o, "k50", bzon_new_string(d, "x", 1)), BZON_OK);
    CHECK_EQ(bzon_value_count(o), 100);
    for (int i = 0; i < 100; i++) {
        char k[16];
        snprintf(k, sizeof k, "k%d", i);
        const char *key;
        bzon_value *v;
        CHECK(bzon_object_entry(o, (size_t)i, &key, &v));
        CHECK_STR(key, k);
        CHECK(bzon_object_get(o, k) == v);
        if (i != 50) CHECK_EQ(bzon_value_int(v), i);
    }
    CHECK_STR(bzon_value_string(bzon_object_get(o, "k50"), NULL), "x");
    CHECK(bzon_object_get(o, "k100") == NULL);
    CHECK(!bzon_object_entry(o, 100, NULL, NULL));

    /* Arrays. */
    for (int i = 0; i < 1000; i++) CHECK_EQ(bzon_array_push(arr, bzon_new_uint(d, (uint64_t)i)), BZON_OK);
    CHECK_EQ(bzon_value_count(arr), 1000);
    CHECK_EQ(bzon_value_uint(bzon_array_get(arr, 999)), 999);
    CHECK(bzon_array_get(arr, 1000) == NULL);

    /* Misuse. */
    bzon_value *n = bzon_new_null(d);
    CHECK_EQ(bzon_array_push(o, n), BZON_E_TYPE);
    CHECK_EQ(bzon_object_set(arr, "a", n), BZON_E_TYPE);
    CHECK_EQ(bzon_array_push(arr, NULL), BZON_E_ARG);
    CHECK_EQ(bzon_array_push(NULL, n), BZON_E_ARG);
    CHECK_EQ(bzon_array_push(arr, arr), BZON_E_ARG);
    CHECK_EQ(bzon_array_push(arr, bzon_new_null(d2)), BZON_E_ARG);
    CHECK_EQ(bzon_object_set(o, NULL, n), BZON_E_ARG);
    CHECK(bzon_new_string(d, NULL, 1) == NULL);
    CHECK(bzon_new_string(NULL, "a", 1) == NULL);
    CHECK(bzon_new_null(NULL) == NULL);

    /* Accessors across kinds. */
    CHECK_EQ(bzon_value_kind(NULL), BZON_KIND_NULL);
    CHECK_EQ(bzon_value_int(bzon_new_uint(d, UINT64_MAX)), 0);
    CHECK_EQ(bzon_value_int(bzon_new_uint(d, 5)), 5);
    CHECK_EQ(bzon_value_uint(bzon_new_int(d, -5)), 0);
    CHECK_EQ(bzon_value_uint(bzon_new_int(d, 5)), 5);
    CHECK(bzon_value_float(bzon_new_int(d, -5)) == -5.0);
    CHECK(bzon_value_float(bzon_new_float(d, 0.25)) == 0.25);
    CHECK(bzon_value_bool(bzon_new_bool(d, true)));
    CHECK(!bzon_value_bool(bzon_new_int(d, 1)));
    size_t len = 9;
    CHECK(bzon_value_string(bzon_new_int(d, 1), &len) == NULL);
    CHECK_EQ(len, 0);
    bzon_value *b = bzon_new_blob(d, "\0\1", 2);
    CHECK(bzon_value_string(b, NULL) == NULL);
    const uint8_t *bp = (const uint8_t *)bzon_value_blob(b, &len);
    CHECK(bp && len == 2 && bp[0] == 0 && bp[1] == 1);
    bzon_value *s = bzon_new_string(d, "a\0b", 3);
    const char *sp = bzon_value_string(s, &len);
    CHECK(len == 3 && memcmp(sp, "a\0b", 4) == 0);
    bzon_value *empty = bzon_new_string(d, NULL, 0);
    CHECK_STR(bzon_value_string(empty, &len), "");

    bzon_doc_free(d);
    bzon_doc_free(d2);
    bzon_doc_free(NULL);
}

static void test_json_parse(void) {
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *v;
    bzon_error e;
    const char *j = "{\"i\": -3, \"u\": 18446744073709551615, \"big\": 18446744073709551616,"
                    " \"f\": 0.5, \"e\": 1E2, \"s\": \"\\u00e9\", \"a\": [true, null], \"o\": {}}";
    CHECK_EQ(bzon_json_parse(j, strlen(j), d, &v, &e), BZON_OK);
    CHECK_EQ(bzon_value_kind(bzon_object_get(v, "i")), BZON_KIND_INT);
    CHECK_EQ(bzon_value_int(bzon_object_get(v, "i")), (uint64_t)-3);
    CHECK_EQ(bzon_value_kind(bzon_object_get(v, "u")), BZON_KIND_UINT);
    CHECK_EQ(bzon_value_uint(bzon_object_get(v, "u")), UINT64_MAX);
    CHECK_EQ(bzon_value_kind(bzon_object_get(v, "big")), BZON_KIND_FLOAT);
    CHECK(bzon_value_float(bzon_object_get(v, "big")) == 18446744073709551616.0);
    CHECK(bzon_value_float(bzon_object_get(v, "f")) == 0.5);
    CHECK_EQ(bzon_value_kind(bzon_object_get(v, "e")), BZON_KIND_FLOAT);
    CHECK(bzon_value_float(bzon_object_get(v, "e")) == 100.0);
    CHECK_STR(bzon_value_string(bzon_object_get(v, "s"), NULL), "\xC3\xA9");
    bzon_value *a = bzon_object_get(v, "a");
    CHECK_EQ(bzon_value_count(a), 2);
    CHECK_EQ(bzon_value_kind(bzon_array_get(a, 1)), BZON_KIND_NULL);
    CHECK_EQ(bzon_value_kind(bzon_object_get(v, "o")), BZON_KIND_OBJECT);

    CHECK_EQ(bzon_json_parse("[1,\n 2,]", 8, d, &v, &e), BZON_E_JSON);
    CHECK(v == NULL);
    CHECK_EQ(e.offset, 7);
    CHECK(strncmp(e.message, "line 2, column 4: ", 18) == 0);
    CHECK_EQ(bzon_json_parse("-1e999", 6, d, &v, &e), BZON_E_RANGE);
    CHECK_EQ(bzon_json_parse("1e-999", 6, d, &v, &e), BZON_OK);   /* underflow is fine */
    CHECK(bzon_value_float(v) == 0.0);
    CHECK_EQ(bzon_json_parse(NULL, 1, d, &v, &e), BZON_E_ARG);
    CHECK_EQ(bzon_json_parse("1", 1, NULL, &v, &e), BZON_E_ARG);
    bzon_doc_free(d);
}

/* ---- Helpers in util.c -------------------------------------------------- */

static void test_f16(void) {
    /* Every finite half survives a round trip through double. */
    for (uint32_t h = 0; h < 0x10000; h++) {
        if ((h & 0x7C00) == 0x7C00 && (h & 0x3FF)) continue;   /* NaN */
        uint16_t back;
        CHECK(bzon_f64_to_f16(bzon_f16_to_f64((uint16_t)h), &back));
        CHECK_EQ(back, h);
    }
    struct { double in; uint16_t out; } v[] = {
        { 1.0, 0x3C00 }, { -2.0, 0xC000 }, { 65504.0, 0x7BFF }, { 65519.99, 0x7BFF },
        { 0x1p-24, 0x0001 }, { 0x1p-25, 0x0000 }, { 0x1.8p-25, 0x0001 }, { 0x1p-26, 0x0000 },
        { 0x1.ff8p-15, 0x03FF },                /* largest subnormal */
        { 0x1.ffcp-15, 0x0400 },                /* tie above it rounds up to the smallest normal */
        { 1.0 + 0x1p-11, 0x3C00 },              /* tie, to even */
        { 1.0 + 3 * 0x1p-11, 0x3C02 },          /* tie, to even (up) */
        { 1.0 + 0x1p-11 + 0x1p-30, 0x3C01 },
        { 1e-300, 0x0000 }, { -1e-300, 0x8000 }, { 5e-324, 0x0000 },
        { (double)INFINITY, 0x7C00 }, { -(double)INFINITY, 0xFC00 },
    };
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
        uint16_t h;
        CHECK(bzon_f64_to_f16(v[i].in, &h));
        if (h != v[i].out) fprintf(stderr, "  f16(%a) = %04X, want %04X\n", v[i].in, h, v[i].out);
        CHECK_EQ(h, v[i].out);
    }
    uint16_t h;
    CHECK(bzon_f64_to_f16((double)NAN, &h));
    CHECK((h & 0x7C00) == 0x7C00 && (h & 0x3FF));
    CHECK(!bzon_f64_to_f16(65520.0, &h));
    CHECK(!bzon_f64_to_f16(-65520.0, &h));
    CHECK(!bzon_f64_to_f16(1e300, &h));

    float f;
    CHECK(bzon_f64_to_f32(0x1.fffffep127, &f) && f == FLT_MAX);
    CHECK(bzon_f64_to_f32(0x1.fffffefp127, &f) && f == FLT_MAX);
    CHECK(bzon_f64_to_f32(-0x1.fffffefp127, &f) && f == -FLT_MAX);
    CHECK(!bzon_f64_to_f32(0x1.ffffffp127, &f));
    CHECK(!bzon_f64_to_f32(-1e300, &f));
    CHECK(bzon_f64_to_f32((double)INFINITY, &f) && isinf(f));
    CHECK(bzon_f64_to_f32((double)NAN, &f) && isnan(f));
    CHECK(bzon_f64_to_f32(6.1, &f) && f == 6.1f);
}

static void test_base64(void) {
    const char *enc[] = { "", "AA==", "AAE=", "AAEC", "AAECAw==", "AAECAwQ=", "AAECAwQF" };
    uint8_t data[6] = { 0, 1, 2, 3, 4, 5 };
    for (size_t n = 0; n <= 6; n++) {
        char buf[16];
        CHECK_EQ(bzon_base64_encoded_len(n), strlen(enc[n]));
        bzon_base64_encode(data, n, buf);
        CHECK(memcmp(buf, enc[n], strlen(enc[n])) == 0);
        size_t m;
        uint8_t back[8];
        CHECK(bzon_base64_decoded_len(enc[n], strlen(enc[n]), &m));
        CHECK_EQ(m, n);
        bzon_base64_decode(enc[n], strlen(enc[n]), back);
        CHECK(memcmp(back, data, n) == 0);
    }
    uint8_t all[256];
    char text[344];
    uint8_t back[256];
    for (int i = 0; i < 256; i++) all[i] = (uint8_t)i;
    bzon_base64_encode(all, 256, text);
    size_t m;
    CHECK(bzon_base64_decoded_len(text, 344, &m) && m == 256);
    bzon_base64_decode(text, 344, back);
    CHECK(memcmp(all, back, 256) == 0);

    const char *bad[] = { "A", "AA", "AAA", "AA=A", "A===", "====", "AB==", "AAF=", "AA AA",
                          "AA-_", "AAAA\n", "=AAA" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        if (bzon_base64_decoded_len(bad[i], strlen(bad[i]), &m))
            fprintf(stderr, "  accepted \"%s\"\n", bad[i]);
        CHECK(!bzon_base64_decoded_len(bad[i], strlen(bad[i]), &m));
    }
}

int main(void) {
    RUN(test_spec_example);
    RUN(test_scalars);
    RUN(test_nullable);
    RUN(test_arrays);
    RUN(test_objects);
    RUN(test_widths);
    RUN(test_errors);
    RUN(test_tree_errors);
    RUN(test_depth);
    RUN(test_samples);
    RUN(test_oom);
    RUN(test_tree);
    RUN(test_json_parse);
    RUN(test_f16);
    RUN(test_base64);
    return TEST_EXIT();
}
