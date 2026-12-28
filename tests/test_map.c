/* Maps (SPEC §6.6): the almanac type, encoding, cursors, decoding and malformed input. */
#include "almanac.h"
#include "reader.h"
#include "test.h"

/* ---- Helpers ------------------------------------------------------------ */

static bzon_almanac *alm(const char *json) {
    bzon_almanac *a = NULL;
    bzon_error e;
    if (bzon_almanac_from_json(json, strlen(json), NULL, &a, &e) != BZON_OK)
        fprintf(stderr, "  almanac error: %s at %s\n", e.message, e.path);
    return a;
}

/* The error of an almanac that must not compile (static buffer). */
static const bzon_error *alm_error(const char *json) {
    static bzon_error e;
    bzon_almanac *a = NULL;
    if (bzon_almanac_from_json(json, strlen(json), NULL, &a, &e) == BZON_OK) {
        bzon_almanac_free(a);
        snprintf(e.message, sizeof e.message, "(compiled)");
    }
    return &e;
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
    bzon_encode_opts o = { flags, -1, 0, 0 };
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
        bzon_decode_opts o = { 0, 0, false, false, true };
        bzon_status st = bzon_decode_json(a, bin.data, bin.size, &o, 0, &text, &e);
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

/* A container for `a` (W=2, I=1, no checksum) around a data section given in hex. */
static size_t container(const bzon_almanac *a, const char *data_hex, uint8_t *out) {
    out[0] = 0x2C;
    out[1] = 0xB0;
    out[2] = BZON_FORMAT_VERSION;
    bzon_put_le(out + 3, bzon_almanac_id(a), 2);
    out[5] = 0x00;
    bzon_put_le(out + 6, bzon_almanac_fingerprint(a), 4);
    return 10 + unhex(data_hex, out + 10);
}

static void fix_crc(uint8_t *p, size_t n) {
    bzon_put_le(p + n - 4, bzon_crc32(0, p + 10, n - 14), 4);
}

#define STATS_ALM  "{\"$id\": 4, \"type\": \"map\", \"values\": {\"type\": \"u16\"}}"
#define NAMES_ALM  "{\"$id\": 5, \"type\": \"map\", \"values\": {\"type\": \"string\"}}"
#define MAYBE_ALM  "{\"$id\": 6, \"type\": \"map\", \"values\": {\"type\": \"u8\", \"nullable\": true}}"

/* ---- Almanac -------------------------------------------------------------- */

static bool same_block(const bzon_almanac *a, const bzon_almanac *b) {
    return a->block_size == b->block_size && memcmp(a->block, b->block, a->block_size) == 0;
}

static void test_almanac(void) {
    size_t len;
    char *text = read_file("tests/data/atlas.almanac.json", &len);
    CHECK(text);
    bzon_almanac *a = NULL;
    CHECK_EQ(bzon_almanac_from_json(text, len, NULL, &a, NULL), BZON_OK);
    free(text);

    /* SPEC §4.5: a map's values are visited, its keys get no identifiers. */
    CHECK_EQ(bzon_almanac_key_count(a), 8);
    const bzal_node *root = bzal_node_at(a, bzal_header(a)->root);
    const bzal_prop *p = bzal_props(a, root);
    CHECK_STR(bzal_str(a, p[0].name), "stats");
    CHECK_EQ(p[0].id, 1);
    CHECK_EQ(p[3].id, 4);   /* sprites; x = 5 and tags = 6 are inside its values */
    CHECK_EQ(p[4].id, 7);
    CHECK_EQ(p[5].id, 8);
    const bzal_node *stats = bzal_node_at(a, p[0].node), *textures = bzal_node_at(a, p[1].node);
    const bzal_node *sprites = bzal_node_at(a, p[3].node), *tree = bzal_node_at(a, p[4].node);
    CHECK_EQ(stats->type, BZON_MAP);
    CHECK(!bzal_is_fixed(stats) && !(stats->flags & BZAL_F_INNER_FIXED));   /* SPEC §4.3: never */
    CHECK(stats->flags & BZAL_F_PACKED);                /* u16 values */
    CHECK(!(textures->flags & BZAL_F_PACKED));          /* variable-size values */
    CHECK_EQ(textures->max_length, 64);
    CHECK(!(bzal_node_at(a, p[2].node)->flags & BZAL_F_PACKED));   /* nullable values */
    CHECK(bzal_node_at(a, p[5].node)->flags & BZAL_F_PACKED);      /* enum values, nullable map */
    const bzal_node *sprite = bzal_node_at(a, sprites->items);
    CHECK_EQ(sprite->type, BZON_OBJECT);
    CHECK_EQ(bzal_props(a, sprite)[0].id, 5);
    CHECK_EQ(bzal_props(a, sprite)[1].id, 6);
    CHECK_EQ(tree->type, BZON_REF);
    CHECK_EQ(bzal_resolve(a, tree)->type, BZON_MAP);

    /* JSON, description and .bzal forms all give the same block back. */
    bzon_buffer j = { 0 }, file = { 0 };
    CHECK_EQ(bzon_almanac_to_json(a, false, &j), BZON_OK);
    bzon_almanac *b = NULL, *c = NULL, *d = NULL;
    CHECK_EQ(bzon_almanac_from_json((const char *)j.data, j.size, NULL, &b, NULL), BZON_OK);
    CHECK(same_block(a, b));
    bzon_almanac_desc *desc = NULL;
    CHECK_EQ(bzon_almanac_to_desc(a, NULL, &desc), BZON_OK);
    CHECK_EQ(desc->root->properties[0].schema->type, BZON_MAP);
    CHECK_EQ(desc->root->properties[0].schema->values->type, BZON_U16);
    CHECK_EQ(bzon_almanac_compile(desc, NULL, &c, NULL), BZON_OK);
    CHECK(same_block(a, c));
    bzon_almanac_desc_free(desc, NULL);
    CHECK_EQ(bzon_almanac_save(a, &file), BZON_OK);
    bzon_error e;
    CHECK_EQ(bzon_almanac_load(file.data, file.size, 0, NULL, &d, &e), BZON_OK);
    CHECK(same_block(a, d));
    bzon_buffer_free(&j);
    bzon_buffer_free(&file);
    bzon_almanac_free(a);
    bzon_almanac_free(b);
    bzon_almanac_free(c);
    bzon_almanac_free(d);

    /* The canonical JSON form. */
    a = alm("{\"$id\": 9, \"type\": \"map\", \"nullable\": true, \"max_length\": 3, \"description\": \"d\","
            " \"values\": {\"type\": \"map\", \"values\": {\"enum\": [\"x\"]}}}");
    CHECK(a);
    CHECK_EQ(bzon_almanac_to_json(a, false, &j), BZON_OK);
    CHECK(bzon_buf_putc(&j, '\0'));
    CHECK_STR((const char *)j.data,
              "{\"$schema\":\"https://patr1k.github.io/bzon/almanac/v0/schema.json\",\"$id\":9,"
              "\"description\":\"d\",\"type\":\"map\",\"max_length\":3,\"nullable\":true,"
              "\"values\":{\"type\":\"map\",\"values\":{\"enum\":[\"x\"]}}}");
    bzon_buffer_free(&j);
    bzon_almanac_free(a);
}

static void test_c_description(void) {
    static const bzon_schema u16 = { .type = BZON_U16 };
    static const bzon_schema stats = { .type = BZON_MAP, .values = &u16 };
    static const bzon_almanac_desc d = { .id = 4, .root = &stats };
    bzon_almanac *a = NULL, *b = alm(STATS_ALM);
    bzon_error e;
    CHECK_EQ(bzon_almanac_compile(&d, NULL, &a, &e), BZON_OK);
    CHECK(b && same_block(a, b));
    bzon_almanac_free(a);
    bzon_almanac_free(b);

    static const bzon_schema no_values = { .type = BZON_MAP };
    static const bzon_schema with_length = { .type = BZON_MAP, .values = &u16, .has_length = true, .length = 2 };
    static const bzon_schema compressed = { .type = BZON_MAP, .values = &u16, .compress = true };
    static const bzon_schema stray = { .type = BZON_STRING, .values = &u16 };
    static const bzon_schema bad_type = { .type = (bzon_type)(BZON_MAP + 1) };
    const bzon_schema *const bad[] = { &no_values, &with_length, &compressed, &stray, &bad_type };
    const char *const why[] = { "map needs `values`", "`length` does not apply to map", "`compress` applies only",
                                "`values` applies only to map", "unknown type" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        bzon_almanac_desc x = { .id = 1, .root = bad[i] };
        CHECK_EQ(bzon_almanac_compile(&x, NULL, &a, &e), BZON_E_ALMANAC);
        if (!strstr(e.message, why[i])) fprintf(stderr, "  got: %s\n", e.message);
        CHECK(strstr(e.message, why[i]) != NULL);
    }
}

static void test_invalid_almanacs(void) {
    const bzon_error *e = alm_error("{\"$id\": 1, \"type\": \"map\"}");
    CHECK_EQ(e->status, BZON_E_ALMANAC);
    CHECK(strstr(e->message, "map needs `values`"));
    e = alm_error("{\"$id\": 1, \"type\": \"object\", \"properties\": {\"m\": {\"type\": \"map\","
                  " \"values\": {\"type\": \"nope\"}}}}");
    CHECK(strstr(e->message, "unknown type"));
    CHECK_STR(e->path, "/properties/m/values/type");
    e = alm_error("{\"$id\": 1, \"type\": \"map\", \"values\": {\"type\": \"u8\"}, \"length\": 2}");
    CHECK(strstr(e->message, "`length` does not apply to map"));
    e = alm_error("{\"$id\": 1, \"type\": \"map\", \"values\": false}");
    CHECK(strstr(e->message, "a schema must be an object"));
    e = alm_error("{\"$id\": 1, \"type\": \"map\", \"values\": {\"type\": \"u8\"}, \"values\": {\"type\": \"u8\"}}");
    CHECK(strstr(e->message, "duplicate keyword"));

    /* On other types `values` and `keys` stay unknown keywords, which are ignored. */
    bzon_almanac *a = alm("{\"$id\": 1, \"type\": \"u8\", \"values\": 3, \"keys\": [1]}");
    bzon_almanac *b = alm("{\"$id\": 1, \"type\": \"u8\"}");
    CHECK(a && b && same_block(a, b));
    bzon_almanac_free(a);
    bzon_almanac_free(b);

    /* A map can be empty, so it ends a recursion (SPEC §4.4), even a required one. */
    a = alm("{\"$id\": 1, \"$defs\": {\"t\": {\"type\": \"object\", \"properties\": {"
            "\"kids\": {\"type\": \"map\", \"values\": {\"$ref\": \"#/$defs/t\"}, \"required\": true}}}},"
            " \"$ref\": \"#/$defs/t\"}");
    CHECK(a);
    bzon_almanac_free(a);
}

/* SPEC §4.8. The vectors come from an implementation written from the specification
 * alone. */
static uint32_t fp_of(const char *json) {
    bzon_almanac *a = alm(json);
    uint32_t fp = a ? bzon_almanac_fingerprint(a) : 0;
    bzon_almanac_free(a);
    return fp;
}

static void test_fingerprint(void) {
    CHECK_EQ(fp_of(STATS_ALM), 0x837c6d37u);
    CHECK_EQ(fp_of("{\"$id\": \"game/pack-v1\", \"description\": \"Asset pack\", \"type\": \"object\", \"properties\": {"
                   "\"name\": {\"type\": \"string\", \"required\": true},"
                   "\"stats\": {\"type\": \"map\", \"values\": {\"type\": \"u16\"}},"
                   "\"textures\": {\"type\": \"map\", \"max_length\": 4096,"
                   " \"values\": {\"type\": \"blob\", \"compress\": true}}}}"), 0xd296e116u);
    size_t len;
    char *text = read_file("tests/data/atlas.almanac.json", &len);
    CHECK(text);
    CHECK_EQ(fp_of(text), 0x6db21b17u);
    free(text);

    const uint32_t base = fp_of(STATS_ALM);
    CHECK_EQ(fp_of("{\"$id\": 77, \"type\": \"map\", \"max_length\": 9, \"description\": \"x\","
                   " \"values\": {\"type\": \"u16\", \"description\": \"y\"}}"), base);
    const char *const differ[] = {
        "{\"$id\": 4, \"type\": \"map\", \"values\": {\"type\": \"s16\"}}",
        "{\"$id\": 4, \"type\": \"map\", \"nullable\": true, \"values\": {\"type\": \"u16\"}}",
        "{\"$id\": 4, \"type\": \"map\", \"values\": {\"type\": \"u16\", \"nullable\": true}}",
        "{\"$id\": 4, \"type\": \"array\", \"items\": {\"type\": \"u16\"}}",
        "{\"$id\": 4, \"type\": \"map\", \"values\": {\"type\": \"map\", \"values\": {\"type\": \"u16\"}}}",
    };
    uint32_t seen[8];
    for (size_t i = 0; i < sizeof differ / sizeof *differ; i++) {
        seen[i] = fp_of(differ[i]);
        CHECK(seen[i] != 0 && seen[i] != base);
        for (size_t k = 0; k < i; k++) CHECK(seen[k] != seen[i]);
    }
}

/* ---- Encoding --------------------------------------------------------------- */

/* SPEC §8, the map example, byte for byte. */
static void test_spec_example(void) {
    static const char hex[] =
        "2C B0 01 04 00 10 37 6D 7C 83"
        "00 0E 00"
        "02 00"
        "02 00 04 00"
        "68 70 6D 70"
        "64 00 1E 00"
        "BB 35 08 2F";
    uint8_t want[64];
    size_t n = unhex(hex, want);
    bzon_almanac *a = alm(STATS_ALM);
    CHECK(a);
    bzon_buffer bin = { 0 };
    CHECK_EQ(encode(a, "{\"mp\": 30, \"hp\": 100}", 0, &bin), BZON_OK);   /* keys get sorted */
    CHECK_EQ(bin.size, n);
    CHECK(memcmp(bin.data, want, n) == 0);
    bzon_buffer_free(&bin);

    /* Variable-size values add a value table. */
    bzon_almanac *b = alm(NAMES_ALM);
    CHECK(b);
    uint8_t c[64];
    size_t cn = container(b, "00 0D 00  02 00  01 00 02 00  01 00 01 00  61 62  78", c);
    bzon_encode_opts o = { BZON_ENC_NO_CHECKSUM, -1, 0, 0 };
    static const char names[] = "{\"b\": \"\", \"a\": \"x\"}";
    CHECK_EQ(bzon_encode_json(b, names, strlen(names), &o, &bin, NULL), BZON_OK);
    CHECK_EQ(bin.size, cn);
    CHECK(memcmp(bin.data, c, cn) == 0);
    bzon_buffer_free(&bin);

    /* An empty map is its count alone. */
    cn = container(b, "00 02 00  00 00", c);
    CHECK_EQ(bzon_encode_json(b, "{}", 2, &o, &bin, NULL), BZON_OK);
    CHECK_EQ(bin.size, cn);
    CHECK(memcmp(bin.data, c, cn) == 0);
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);
    bzon_almanac_free(b);
}

static void test_round_trips(void) {
    /* Order is bytewise: a prefix first, upper case before lower, UTF-8 after ASCII. */
    CHECK_STR(round_trip(STATS_ALM, "{\"b\": 1, \"ab\": 2, \"a\": 3, \"\": 4, \"B\": 5, \"\\u00e9\": 6, \"~\": 7}"),
              "{\"\":4,\"B\":5,\"a\":3,\"ab\":2,\"b\":1,\"~\":7,\"\xC3\xA9\":6}");
    CHECK_STR(round_trip(STATS_ALM, "{}"), "{}");
    CHECK_STR(round_trip(STATS_ALM, "{\"a\\u0000b\": 1, \"a\": 2, \"a\\u0000\": 3}"),
              "{\"a\":2,\"a\\u0000\":3,\"a\\u0000b\":1}");
    /* A repeated key in JSON replaces the earlier value, as for objects. */
    CHECK_STR(round_trip(STATS_ALM, "{\"a\": 1, \"b\": 2, \"a\": 3}"), "{\"a\":3,\"b\":2}");
    CHECK_STR(round_trip(MAYBE_ALM, "{\"y\": null, \"x\": 0, \"z\": 255}"), "{\"x\":0,\"y\":null,\"z\":255}");
    CHECK_STR(round_trip(NAMES_ALM, "{\"k/1\": \"v\\n\", \"k~0\": \"\"}"), "{\"k/1\":\"v\\n\",\"k~0\":\"\"}");
    CHECK_STR(round_trip("{\"$id\": 1, \"type\": \"map\", \"nullable\": true, \"values\": {\"type\": \"bool\"}}", "null"),
              "null");
    /* Maps of maps, of arrays and of objects; arrays of maps. */
    CHECK_STR(round_trip("{\"$id\": 1, \"type\": \"map\", \"values\": {\"type\": \"map\", \"values\": {\"type\": \"f32\"}}}",
                         "{\"b\": {\"y\": 1.5, \"x\": -2}, \"a\": {}}"),
              "{\"a\":{},\"b\":{\"x\":-2.0,\"y\":1.5}}");
    CHECK_STR(round_trip("{\"$id\": 1, \"type\": \"map\", \"values\": {\"type\": \"array\", \"items\": {\"type\": \"u8\"}, \"length\": 2}}",
                         "{\"q\": [1, 2], \"p\": [3, 4]}"),
              "{\"p\":[3,4],\"q\":[1,2]}");
    CHECK_STR(round_trip("{\"$id\": 1, \"type\": \"array\", \"items\": {\"type\": \"map\", \"values\": {\"enum\": [\"n\", \"y\"]}}}",
                         "[{\"b\": \"y\", \"a\": \"n\"}, {}, {\"c\": \"y\"}]"),
              "[{\"a\":\"n\",\"b\":\"y\"},{},{\"c\":\"y\"}]");
    CHECK_STR(round_trip("{\"$id\": 1, \"type\": \"map\", \"values\": {\"type\": \"object\", \"properties\": {"
                         "\"n\": {\"type\": \"u8\", \"required\": true}, \"m\": {\"type\": \"map\", \"values\": {\"type\": \"s8\"}}}}}",
                         "{\"two\": {\"n\": 2, \"m\": {\"z\": -1, \"a\": 1}}, \"one\": {\"n\": 1}}"),
              "{\"one\":{\"n\":1},\"two\":{\"n\":2,\"m\":{\"a\":1,\"z\":-1}}}");
    /* Zero-size values: the value region is empty. */
    CHECK_STR(round_trip("{\"$id\": 1, \"type\": \"map\", \"values\": {\"type\": \"string\", \"length\": 0}}",
                         "{\"b\": \"\", \"a\": \"\"}"),
              "{\"a\":\"\",\"b\":\"\"}");
}

static void test_atlas(void) {
    size_t alen, jlen;
    char *atext = read_file("tests/data/atlas.almanac.json", &alen);
    char *jtext = read_file("tests/data/atlas.json", &jlen);
    CHECK(atext && jtext);
    bzon_almanac *a = NULL;
    CHECK_EQ(bzon_almanac_from_json(atext, alen, NULL, &a, NULL), BZON_OK);
    for (int z = 0; z < 2; z++) {
        bzon_encode_opts eo = { z ? BZON_ENC_COMPRESS : 0u, -1, 0, 0 };
        bzon_buffer bin = { 0 }, text = { 0 }, again = { 0 };
        bzon_error e;
        bzon_status st = bzon_encode_json(a, jtext, jlen, &eo, &bin, &e);
        if (z && st == BZON_E_UNSUPPORTED) continue;   /* a build without zlib */
        CHECK_EQ(st, BZON_OK);
        bzon_decode_opts o = { 0, 0, false, false, true };
        CHECK_EQ(bzon_decode_json(a, bin.data, bin.size, &o, 0, &text, &e), BZON_OK);
        /* The decoded JSON has its keys in order, so encoding it changes nothing. */
        CHECK_EQ(bzon_encode_json(a, (const char *)text.data, text.size, &eo, &again, &e), BZON_OK);
        CHECK(again.size == bin.size && memcmp(again.data, bin.data, bin.size) == 0);

        bzon_reader *r;
        CHECK_EQ(bzon_reader_open(a, bin.data, bin.size, &o, NULL, &r, &e), BZON_OK);
        bzon_cursor c;
        uint64_t u;
        int64_t i;
        CHECK_EQ(bzon_cursor_path(bzon_root(r), "/stats/hp", &c), BZON_OK);
        CHECK_EQ(bzon_cursor_uint(c, &u), BZON_OK);
        CHECK_EQ(u, 100);
        CHECK_EQ(bzon_cursor_path(bzon_root(r), "/stats/", &c), BZON_OK);   /* the empty key */
        CHECK_EQ(bzon_cursor_uint(c, &u), BZON_OK);
        CHECK_EQ(u, 7);
        CHECK_EQ(bzon_cursor_path(bzon_root(r), "/sprites/hero/x", &c), BZON_OK);
        CHECK_EQ(bzon_cursor_int(c, &i), BZON_OK);
        CHECK_EQ(i, -5);
        CHECK_EQ(bzon_cursor_path(bzon_root(r), "/sprites/hero/tags/1", &c), BZON_OK);
        CHECK_EQ(bzon_cursor_path(bzon_root(r), "/textures/ui~1button", &c), BZON_OK);   /* "ui/button" */
        CHECK_EQ(bzon_cursor_data_size(c, &u), BZON_OK);
        CHECK_EQ(u, 70);
        CHECK_EQ(bzon_cursor_path(bzon_root(r), "/textures/noise~01", &c), BZON_OK);     /* "noise~1" */
        CHECK_EQ(bzon_cursor_data_size(c, &u), BZON_OK);
        CHECK_EQ(u, 72);
        if (!z && eo.flags == 0 && bzon_cursor_is_compressed(c)) {   /* with zlib: stored deflated */
            void *m;
            size_t n;
            CHECK_EQ(bzon_cursor_data_alloc(c, &m, &n), BZON_OK);
            CHECK_EQ(n, 72);
            bzon_free(r, m, n);
        }
        CHECK_EQ(bzon_cursor_path(bzon_root(r), "/textures/ui", &c), BZON_E_NOT_FOUND);
        CHECK_EQ(bzon_cursor_path(bzon_root(r), "/textures/bad~2", &c), BZON_E_ARG);
        CHECK_EQ(bzon_cursor_path(bzon_root(r), "/labels/z", &c), BZON_OK);
        CHECK(bzon_cursor_is_null(c));
        CHECK_EQ(bzon_cursor_path(bzon_root(r), "/labels/z/x", &c), BZON_E_TYPE);
        CHECK_EQ(bzon_cursor_path(bzon_root(r), "/tree/r/k/deep", &c), BZON_OK);
        CHECK_EQ(bzon_cursor_type(c), BZON_MAP);
        CHECK_EQ(bzon_cursor_count(c), 0);
        CHECK_EQ(bzon_cursor_path(bzon_root(r), "/tree/r/k/deep/er", &c), BZON_E_NOT_FOUND);
        bzon_reader_close(r);
        bzon_buffer_free(&bin);
        bzon_buffer_free(&text);
        bzon_buffer_free(&again);
    }
    bzon_almanac_free(a);
    free(atext);
    free(jtext);
}

/* ---- Cursors ------------------------------------------------------------------ */

static void test_cursor(void) {
    bzon_almanac *a = alm("{\"$id\": 1, \"type\": \"object\", \"properties\": {"
                          "\"m\": {\"type\": \"map\", \"values\": {\"type\": \"string\"}, \"required\": true},"
                          "\"n\": {\"type\": \"map\", \"values\": {\"type\": \"u8\"}, \"nullable\": true},"
                          "\"s\": {\"type\": \"string\"}}}");
    CHECK(a);
    bzon_buffer bin = { 0 };
    CHECK_EQ(encode(a, "{\"m\": {\"b\": \"two\", \"a\\u0000c\": \"nul\", \"a\": \"one\", \"c\": \"\"},"
                       " \"n\": null, \"s\": \"x\"}", 0, &bin), BZON_OK);
    bzon_reader *r;
    CHECK_EQ(bzon_reader_open(a, bin.data, bin.size, NULL, NULL, &r, NULL), BZON_OK);
    bzon_cursor m, n, s, v;
    CHECK_EQ(bzon_cursor_key(bzon_root(r), "m", &m), BZON_OK);
    CHECK_EQ(bzon_cursor_key(bzon_root(r), "n", &n), BZON_OK);
    CHECK_EQ(bzon_cursor_key(bzon_root(r), "s", &s), BZON_OK);
    CHECK_EQ(bzon_cursor_type(m), BZON_MAP);
    CHECK_EQ(bzon_cursor_count(m), 4);

    const char *p;
    size_t len;
    CHECK_EQ(bzon_cursor_key(m, "b", &v), BZON_OK);
    CHECK_EQ(bzon_cursor_string(v, &p, &len), BZON_OK);
    CHECK(len == 3 && memcmp(p, "two", 3) == 0);
    CHECK_EQ(bzon_cursor_map_get(m, "a\0c", 3, &v), BZON_OK);
    CHECK_EQ(bzon_cursor_string(v, &p, &len), BZON_OK);
    CHECK(len == 3 && memcmp(p, "nul", 3) == 0);
    CHECK_EQ(bzon_cursor_map_get(m, "a\0c", 1, &v), BZON_OK);   /* just "a" */
    CHECK_EQ(bzon_cursor_string(v, &p, &len), BZON_OK);
    CHECK(len == 3 && memcmp(p, "one", 3) == 0);
    CHECK_EQ(bzon_cursor_map_get(m, "c", 1, &m), BZON_OK);      /* out may be the map itself */
    CHECK_EQ(bzon_cursor_string(m, &p, &len), BZON_OK);
    CHECK_EQ(len, 0);
    CHECK_EQ(bzon_cursor_key(bzon_root(r), "m", &m), BZON_OK);
    CHECK_EQ(bzon_cursor_map_get(m, "", 0, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_map_get(m, NULL, 0, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_map_get(m, "ab", 2, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_map_get(m, "d", 1, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_key(m, "B", &v), BZON_E_NOT_FOUND);

    /* Entries come in key order, each in O(1). */
    static const char *const keys[] = { "a", "a\0c", "b", "c" };
    static const size_t key_lens[] = { 1, 3, 1, 1 };
    static const char *const vals[] = { "one", "nul", "two", "" };
    for (uint64_t i = 0; i < 4; i++) {
        const char *k;
        size_t klen;
        CHECK_EQ(bzon_cursor_map_entry(m, i, &k, &klen, &v), BZON_OK);
        CHECK(klen == key_lens[i] && memcmp(k, keys[i], klen) == 0);
        CHECK(k >= (const char *)bin.data && k < (const char *)bin.data + bin.size);   /* zero-copy */
        CHECK_EQ(bzon_cursor_string(v, &p, &len), BZON_OK);
        CHECK(len == strlen(vals[i]) && memcmp(p, vals[i], len) == 0);
    }
    CHECK_EQ(bzon_cursor_map_entry(m, 1, NULL, NULL, NULL), BZON_OK);
    CHECK_EQ(bzon_cursor_map_entry(m, 4, NULL, NULL, NULL), BZON_E_RANGE);

    /* Wrong types, null and bad arguments. */
    bzon_cursor none;
    memset(&none, 0, sizeof none);
    CHECK_EQ(bzon_cursor_map_get(none, "a", 1, &v), BZON_E_ARG);
    CHECK_EQ(bzon_cursor_map_entry(none, 0, NULL, NULL, &v), BZON_E_ARG);
    CHECK_EQ(bzon_cursor_map_get(m, "a", 1, NULL), BZON_E_ARG);
    CHECK_EQ(bzon_cursor_map_get(m, NULL, 1, &v), BZON_E_ARG);
    CHECK_EQ(bzon_cursor_key(m, NULL, &v), BZON_E_ARG);
    CHECK_EQ(bzon_cursor_map_get(s, "a", 1, &v), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_map_get(bzon_root(r), "m", 1, &v), BZON_E_TYPE);   /* an object */
    CHECK_EQ(bzon_cursor_map_entry(s, 0, NULL, NULL, &v), BZON_E_TYPE);
    CHECK(bzon_cursor_is_null(n));
    CHECK_EQ(bzon_cursor_type(n), BZON_MAP);
    CHECK_EQ(bzon_cursor_map_get(n, "a", 1, &v), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_key(n, "a", &v), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_count(n), 0);
    CHECK_EQ(bzon_cursor_index(m, 0, &v), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_key_id(m, 1, &v), BZON_E_TYPE);
    bzon_iter it = bzon_iter_begin(m);
    CHECK(!bzon_iter_next(&it, NULL, &v));
    CHECK_EQ(bzon_iter_status(&it), BZON_E_TYPE);

    /* As a tree, a map is an object with its members in key order. */
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *t;
    CHECK_EQ(bzon_cursor_to_value(m, d, &t), BZON_OK);
    CHECK_EQ(bzon_value_kind(t), BZON_KIND_OBJECT);
    CHECK_EQ(bzon_value_count(t), 4);
    const char *k0;
    bzon_value *v0;
    CHECK(bzon_object_entry(t, 2, &k0, &v0));
    CHECK_STR(k0, "b");
    CHECK_STR(bzon_value_string(v0, NULL), "two");
    CHECK_STR(bzon_value_string(bzon_object_get(t, "a"), NULL), "one");
    bzon_doc_free(d);
    bzon_reader_close(r);
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);
}

/* A map too large for W = 2, built as a tree in scrambled order. */
static void test_large(void) {
    enum { N = 5000 };
    bzon_almanac *a = alm(NAMES_ALM);
    CHECK(a);
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *m = bzon_new_object(d);
    char key[32], val[32];
    for (unsigned i = 0; i < N; i++) {
        unsigned k = (i * 1777u) % N;   /* 1777 and 5000 are coprime: every k once */
        snprintf(key, sizeof key, "key/%04u", k);
        snprintf(val, sizeof val, "value %u", k);
        CHECK_EQ(bzon_object_set(m, key, bzon_new_string(d, val, strlen(val))), BZON_OK);
    }
    bzon_buffer bin = { 0 };
    bzon_error e;
    CHECK_EQ(bzon_encode(a, m, NULL, &bin, &e), BZON_OK);
    CHECK_EQ((bin.data[5] >> 1) & 3, 1);   /* W = 3 */
    bzon_decode_opts o = { 0, 0, false, true, false };
    bzon_reader *r;
    CHECK_EQ(bzon_reader_open(a, bin.data, bin.size, &o, NULL, &r, &e), BZON_OK);
    bzon_cursor root = bzon_root(r), v;
    CHECK_EQ(bzon_cursor_count(root), N);
    const char *p;
    size_t len;
    for (unsigned k = 0; k < N; k++) {
        snprintf(key, sizeof key, "key/%04u", k);
        snprintf(val, sizeof val, "value %u", k);
        CHECK_EQ(bzon_cursor_map_get(root, key, strlen(key), &v), BZON_OK);
        CHECK_EQ(bzon_cursor_string(v, &p, &len), BZON_OK);
        CHECK(len == strlen(val) && memcmp(p, val, len) == 0);
        const char *ek;
        size_t eklen;
        CHECK_EQ(bzon_cursor_map_entry(root, k, &ek, &eklen, &v), BZON_OK);   /* entry k is key k */
        CHECK(eklen == strlen(key) && memcmp(ek, key, eklen) == 0);
        snprintf(key, sizeof key, "key/%04u!", k);
        CHECK_EQ(bzon_cursor_map_get(root, key, strlen(key), &v), BZON_E_NOT_FOUND);
    }
    CHECK_EQ(bzon_cursor_path(root, "/key~14999", &v), BZON_OK);
    CHECK_EQ(bzon_cursor_map_get(root, "key/", 4, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_map_get(root, "zzz", 3, &v), BZON_E_NOT_FOUND);
    bzon_reader_close(r);

    /* Decoding gives the same container back, now from members that are in order. */
    bzon_doc *d2;
    bzon_value *m2;
    bzon_buffer again = { 0 };
    CHECK_EQ(bzon_decode(a, bin.data, bin.size, NULL, NULL, &d2, &m2, &e), BZON_OK);
    CHECK_EQ(bzon_encode(a, m2, NULL, &again, &e), BZON_OK);
    CHECK(again.size == bin.size && memcmp(again.data, bin.data, bin.size) == 0);
    bzon_doc_free(d2);
    bzon_doc_free(d);
    bzon_buffer_free(&bin);
    bzon_buffer_free(&again);
    bzon_almanac_free(a);
}

/* ---- Encoder errors -------------------------------------------------------- */

static void test_encode_errors(void) {
    bzon_almanac *a = alm("{\"$id\": 1, \"type\": \"object\", \"properties\": {"
                          "\"stats\": {\"type\": \"map\", \"values\": {\"type\": \"u16\"}}}}");
    CHECK(a);
    bzon_buffer bin = { 0 };
    bzon_error e;
#define ENC(json) bzon_encode_json(a, json, strlen(json), NULL, &bin, &e)
    CHECK_EQ(ENC("{\"stats\": [1, 2]}"), BZON_E_TYPE);
    CHECK(strstr(e.message, "expected map, got array"));
    CHECK_STR(e.path, "/stats");
    CHECK_EQ(ENC("{\"stats\": null}"), BZON_E_TYPE);
    CHECK(strstr(e.message, "expected map, got null"));
    CHECK_EQ(ENC("{\"stats\": {\"mp\": 1,\n \"h/p\": 70000}}"), BZON_E_RANGE);
    CHECK_STR(e.path, "/stats/h~1p");
    CHECK(strstr(e.message, "line 2, column 9: 70000 does not fit in u16"));
    CHECK_EQ(ENC("{\"stats\": {\"a\": \"x\"}}"), BZON_E_TYPE);
    CHECK_STR(e.path, "/stats/a");
    CHECK_EQ(bin.size, 0);
#undef ENC

    /* Keys are strings: they must be UTF-8. */
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *root = bzon_new_object(d), *m = bzon_new_object(d);
    CHECK_EQ(bzon_object_set(root, "stats", m), BZON_OK);
    CHECK_EQ(bzon_object_set(m, "ok", bzon_new_uint(d, 1)), BZON_OK);
    CHECK_EQ(bzon_object_set(m, "bad\xFF", bzon_new_uint(d, 2)), BZON_OK);
    CHECK_EQ(bzon_encode(a, root, NULL, &bin, &e), BZON_E_TYPE);
    CHECK(strstr(e.message, "map key is not valid UTF-8"));
    bzon_doc_free(d);
    bzon_almanac_free(a);

    /* Maps count towards the nesting limit. */
    a = alm("{\"$id\": 1, \"$defs\": {\"t\": {\"type\": \"map\", \"values\": {\"$ref\": \"#/$defs/t\"}}},"
            " \"$ref\": \"#/$defs/t\"}");
    CHECK(a);
    bzon_buffer j = { 0 }, text = { 0 };
    for (int i = 0; i < 300; i++) CHECK(bzon_buf_puts(&j, "{\"k\":"));
    CHECK(bzon_buf_puts(&j, "{}"));
    for (int i = 0; i < 300; i++) CHECK(bzon_buf_putc(&j, '}'));
    CHECK_EQ(bzon_encode_json(a, (const char *)j.data, j.size, NULL, &bin, &e), BZON_E_LIMIT);
    bzon_encode_opts eo = { 0, -1, 400, 0 };
    CHECK_EQ(bzon_encode_json(a, (const char *)j.data, j.size, &eo, &bin, &e), BZON_OK);
    CHECK_EQ(bzon_decode_json(a, bin.data, bin.size, NULL, 0, &text, &e), BZON_E_LIMIT);
    bzon_decode_opts o = { 0, 400, false, false, false };
    CHECK_EQ(bzon_decode_json(a, bin.data, bin.size, &o, 0, &text, &e), BZON_OK);
    CHECK(text.size == j.size && memcmp(text.data, j.data, j.size) == 0);
    bzon_buffer_free(&j);
    bzon_buffer_free(&text);
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);
}

/* ---- Malformed containers (SPEC §10) ------------------------------------------ */

typedef struct bad_case {
    const char *data;     /* data section, in hex */
    const char *why;      /* part of the validation message; NULL = valid */
    bool        opens;    /* a lazy open succeeds (only the root's bounds are checked) */
} bad_case;

static void run_cases(const char *alm_json, const bad_case *cases, size_t n, bool utf8) {
    bzon_almanac *a = alm(alm_json);
    CHECK(a);
    for (size_t i = 0; i < n; i++) {
        uint8_t c[128];
        size_t cn = container(a, cases[i].data, c);
        bzon_error e;
        bzon_reader *r = NULL;
        bzon_status st = bzon_reader_open(a, c, cn, NULL, NULL, &r, &e);
        if ((st == BZON_OK) != cases[i].opens) fprintf(stderr, "  case %zu: lazy open: %s\n", i, e.message);
        CHECK_EQ(st == BZON_OK, cases[i].opens);
        if (r) {
            /* Whatever is wrong, the lazy API stays in bounds (the sanitizers check). */
            bzon_cursor root = bzon_root(r), v;
            uint64_t count = bzon_cursor_count(root);
            for (uint64_t k = 0; k < count + 2; k++) {
                const char *key;
                size_t klen;
                if (bzon_cursor_map_entry(root, k, &key, &klen, &v) == BZON_OK && klen) {
                    volatile char first = key[0], last = key[klen - 1];
                    (void)first;
                    (void)last;
                }
            }
            (void)bzon_cursor_map_get(root, "hp", 2, &v);
            (void)bzon_cursor_map_get(root, "", 0, &v);
            (void)bzon_cursor_map_get(root, "zz", 2, &v);
            bzon_reader_close(r);
        }
        bzon_decode_opts o = { 0, 0, false, true, utf8 };
        st = bzon_reader_open(a, c, cn, &o, NULL, &r, &e);
        if (cases[i].why) {
            if (st != BZON_E_FORMAT || !strstr(e.message, cases[i].why))
                fprintf(stderr, "  case %zu: %s: %s\n", i, bzon_status_str(st), e.message);
            CHECK_EQ(st, BZON_E_FORMAT);
            CHECK(strstr(e.message, cases[i].why) != NULL);
        } else {
            if (st != BZON_OK) fprintf(stderr, "  case %zu: %s\n", i, e.message);
            CHECK_EQ(st, BZON_OK);
            bzon_reader_close(r);
        }
    }
    bzon_almanac_free(a);
}

static void test_malformed(void) {
    static const bad_case packed[] = {
        { "00 0E 00  02 00  02 00 04 00  68 70 6D 70  64 00 1E 00", NULL, true },
        { "00 02 00  00 00", NULL, true },
        { "00 0E 00  02 00  02 00 04 00  6D 70 68 70  64 00 1E 00", "map keys are out of order", true },
        { "00 0E 00  02 00  02 00 04 00  68 70 68 70  64 00 1E 00", "map keys are repeated", true },
        { "00 0D 00  02 00  02 00 03 00  68 70 68     64 00 1E 00", "map keys are out of order", true },   /* "hp", "h" */
        { "00 0A 00  02 00  00 00 00 00               64 00 1E 00", "map keys are repeated", true },      /* "", "" */
        { "00 12 00  03 00  02 00 01 00 04 00  68 70 6D 70  01 00 02 00 03 00", "key table is not non-decreasing", true },
        { "00 0A 00  01 00  FF 00  68 70  64 00  00 00", "keys extend past the map", true },
        { "00 0D 00  02 00  02 00 04 00  68 70 6D 70  64 00 1E", "map size does not match its entry count", true },
        { "00 0F 00  02 00  02 00 04 00  68 70 6D 70  64 00 1E 00 00", "map size does not match its entry count", true },
        { "00 0E 00  FF FF  02 00 04 00  68 70 6D 70  64 00 1E 00", "offset tables extend past the map", true },
        { "00 03 00  01 00  00", "offset tables extend past the map", true },
        { "00 01 00  00", "map is truncated", true },
        { "00 00 00", "map is truncated", true },
        { "00 0E 00  02 00  02 00 04 00  68 70 6D 70  64 00 1E", "value extends past its container", false },
        { "00 02 00  00 00 00", "trailing bytes after the root value", false },
    };
    run_cases(STATS_ALM, packed, sizeof packed / sizeof *packed, false);

    static const bad_case tabled[] = {
        { "00 0D 00  02 00  01 00 02 00  01 00 01 00  61 62  78", NULL, true },
        { "00 0D 00  02 00  01 00 02 00  01 00 02 00  61 62  78", "last value-table entry does not match", true },
        { "00 0D 00  02 00  01 00 02 00  00 00 00 00  61 62  78", "last value-table entry does not match", true },
        { "00 12 00  03 00  01 00 02 00 03 00  01 00 00 00 01 00  61 62 63  78", "value table is not non-decreasing", true },
        { "00 12 00  03 00  01 00 02 00 03 00  09 00 00 00 01 00  61 62 63  78", "value table is not non-decreasing", true },
        { "00 05 00  01 00  00 00 00", "offset tables extend past the map", true },   /* no room for vend */
        { "00 09 00  01 00  02 00  01 00  61 FF  78", NULL, true },                   /* UTF-8 is not checked */
    };
    run_cases(NAMES_ALM, tabled, sizeof tabled / sizeof *tabled, false);

    static const bad_case utf8[] = {
        { "00 09 00  01 00  02 00  01 00  C3 A9  78", NULL, true },
        { "00 09 00  01 00  02 00  01 00  61 FF  78", "map key is not valid UTF-8", true },
        { "00 09 00  01 00  02 00  01 00  61 62  FF", "string is not valid UTF-8", true },
    };
    run_cases(NAMES_ALM, utf8, sizeof utf8 / sizeof *utf8, true);

    static const bad_case nullable[] = {
        { "00 0F 00  02 00  01 00 02 00  01 00 03 00  61 62  00  01 07", NULL, true },
        { "00 0F 00  02 00  01 00 02 00  01 00 03 00  61 62  02  01 07", "invalid presence tag", true },
        { "00 0F 00  02 00  01 00 02 00  02 00 03 00  61 62  00 07  01", "null element has trailing bytes", true },
        { "00 0E 00  02 00  01 00 02 00  01 00 02 00  61 62  00  01", "value size does not match its schema", true },
        { "00 0E 00  02 00  01 00 02 00  00 00 02 00  61 62  01 07", "value is truncated", true },
    };
    run_cases(MAYBE_ALM, nullable, sizeof nullable / sizeof *nullable, false);

    /* The error names the key and points at it. */
    bzon_almanac *a = alm(STATS_ALM);
    uint8_t c[64];
    size_t cn = container(a, "00 10 00  02 00  03 00 06 00  62 2F 7E 61 2F 7E  64 00 1E 00", c);   /* "b/~", "a/~" */
    bzon_error e;
    bzon_doc *doc;
    bzon_value *v;
    CHECK_EQ(bzon_decode(a, c, cn, NULL, NULL, &doc, &v, &e), BZON_E_FORMAT);
    CHECK_STR(e.path, "/a~1~0");
    CHECK_EQ(e.offset, 10 + 1 + 2 + 2 + 4 + 3);
    bzon_buffer text = { 0 };
    CHECK_EQ(bzon_decode_json(a, c, cn, NULL, 0, &text, &e), BZON_E_FORMAT);
    CHECK_EQ(text.size, 0);
    bzon_buffer_free(&text);
    bzon_almanac_free(a);
}

/* Every single-byte corruption and every truncation of a container full of maps is
 * rejected, or decodes to something that encodes to exactly those bytes. */
static void walk_lazily(bzon_cursor c, int depth) {
    if (depth > 64) return;
    bzon_type t = bzon_cursor_type(c);
    const char *s;
    size_t n;
    uint64_t u;
    bzon_cursor v;
    (void)bzon_cursor_string(c, &s, &n);
    (void)bzon_cursor_uint(c, &u);
    (void)bzon_cursor_data_size(c, &u);
    if (t == BZON_MAP) {
        uint64_t count = bzon_cursor_count(c);
        for (uint64_t i = 0; i < count && i < 64; i++) {
            bzon_cursor again, key;
            int64_t ki;
            uint32_t ke;
            if (bzon_cursor_map_entry(c, i, &s, &n, &v) == BZON_OK) (void)bzon_cursor_map_get(c, s, n, &again);
            if (bzon_cursor_map_entry_at(c, i, &key, &v) != BZON_OK) continue;
            if (bzon_cursor_int(key, &ki) == BZON_OK) (void)bzon_cursor_map_get_int(c, ki, &again);
            if (bzon_cursor_uint(key, &u) == BZON_OK) (void)bzon_cursor_map_get_uint(c, u, &again);
            if (bzon_cursor_enum(key, &ke, &s) == BZON_OK) (void)bzon_cursor_map_get(c, s, strlen(s), &again);
            (void)bzon_cursor_string(key, &s, &n);
            walk_lazily(v, depth + 1);
        }
        (void)bzon_cursor_key(c, "hp", &v);
        (void)bzon_cursor_key(c, "-1", &v);
        (void)bzon_cursor_map_get_uint(c, 300, &v);
    } else if (t == BZON_ARRAY || t == BZON_OBJECT) {
        bzon_iter it = bzon_iter_begin(c);
        while (bzon_iter_next(&it, &s, &v)) walk_lazily(v, depth + 1);
    }
}

static void corruption(const char *alm_file, const char *doc_file) {
    size_t alen, jlen;
    char *atext = read_file(alm_file, &alen);
    char *jtext = read_file(doc_file, &jlen);
    CHECK(atext && jtext);
    bzon_almanac *a = NULL;
    CHECK_EQ(bzon_almanac_from_json(atext, alen, NULL, &a, NULL), BZON_OK);
    bzon_buffer bin = { 0 };
    bzon_encode_opts eo = { BZON_ENC_NO_VALUE_COMPRESSION, -1, 0, 0 };
    CHECK_EQ(bzon_encode_json(a, jtext, jlen, &eo, &bin, NULL), BZON_OK);
    uint8_t *b = (uint8_t *)malloc(bin.size);
    CHECK(b);
    long rejected = 0, accepted = 0;
    const uint8_t masks[] = { 0x01, 0x02, 0x10, 0x80, 0xFF };
    for (size_t off = 0; off < bin.size - 4; off++) {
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
                bzon_buffer re = { 0 };
                CHECK_EQ(bzon_encode(a, v, &eo, &re, &e), BZON_OK);
                if (!(re.size == bin.size && memcmp(re.data, b, re.size) == 0))
                    fprintf(stderr, "  offset %zu mask %02X: accepted, but encodes differently\n", off, masks[m]);
                CHECK(re.size == bin.size && memcmp(re.data, b, re.size) == 0);
                bzon_buffer_free(&re);
                bzon_doc_free(doc);
            } else {
                rejected++;
                /* BZON_E_ZLIB: a stored blob's codec tag became "zlib". */
                if (st != BZON_E_FORMAT && st != BZON_E_VERSION && st != BZON_E_ALMANAC_MISMATCH &&
                    st != BZON_E_UNSUPPORTED && st != BZON_E_ZLIB) {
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
    for (size_t len = 0; len < bin.size; len++) {
        bzon_reader *r;
        if (bzon_reader_open(a, bin.data, len, NULL, NULL, &r, NULL) == BZON_OK) {
            walk_lazily(bzon_root(r), 0);
            bzon_reader_close(r);
        }
    }
    printf("     corruptions: %ld rejected, %ld accepted\n", rejected, accepted);
    CHECK(rejected > 0 && accepted > 0);
    free(b);
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);
    free(atext);
    free(jtext);
}

static void test_corruption(void) { corruption("tests/data/atlas.almanac.json", "tests/data/atlas.json"); }

static void oom(const char *alm_file, const char *doc_file) {
    size_t alen, jlen;
    char *atext = read_file(alm_file, &alen);
    char *jtext = read_file(doc_file, &jlen);
    CHECK(atext && jtext);
    bzon_almanac *a = NULL;
    CHECK_EQ(bzon_almanac_from_json(atext, alen, NULL, &a, NULL), BZON_OK);
    bzon_buffer bin = { 0 }, ref = { 0 };
    CHECK_EQ(bzon_encode_json(a, jtext, jlen, NULL, &bin, NULL), BZON_OK);
    CHECK_EQ(bzon_decode_json(a, bin.data, bin.size, NULL, 0, &ref, NULL), BZON_OK);
    for (int which = 0; which < 4; which++) {
        bool done = false;
        for (long fail = 0; !done && fail < 100000; fail++) {
            counting cnt = { 0, 0, fail };
            bzon_allocator al = { c_alloc, c_realloc, c_free, &cnt };
            bzon_status st;
            if (which == 0) {
                bzon_buffer out = { 0 };
                out.alloc = &al;
                st = bzon_encode_json(a, jtext, jlen, NULL, &out, NULL);
                if (st == BZON_OK) CHECK(out.size == bin.size && memcmp(out.data, bin.data, bin.size) == 0);
                else CHECK_EQ(out.size, 0);
                bzon_buffer_free(&out);
            } else if (which == 1) {
                bzon_doc *doc;
                bzon_value *v;
                st = bzon_decode(a, bin.data, bin.size, NULL, &al, &doc, &v, NULL);
                if (st == BZON_OK) bzon_doc_free(doc);
            } else if (which == 2) {
                bzon_buffer out = { 0 };
                out.alloc = &al;
                st = bzon_decode_json(a, bin.data, bin.size, NULL, 0, &out, NULL);
                if (st == BZON_OK) CHECK(out.size == ref.size && memcmp(out.data, ref.data, ref.size) == 0);
                else CHECK_EQ(out.size, 0);
                bzon_buffer_free(&out);
            } else {
                bzon_almanac *x = NULL;
                st = bzon_almanac_from_json(atext, alen, &al, &x, NULL);
                bzon_almanac_free(x);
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

static void test_oom(void) { oom("tests/data/atlas.almanac.json", "tests/data/atlas.json"); }

/* ---- Typed keys: integers and enums (SPEC §6.6) --------------------------------- */

#define IDS_ALM   "{\"$id\": 7, \"type\": \"map\", \"keys\": {\"type\": \"u32\"}, \"values\": {\"type\": \"u16\"}}"
#define TEMPS_ALM "{\"$id\": 8, \"type\": \"map\", \"keys\": {\"type\": \"s16\"}, \"values\": {\"type\": \"string\"}}"
#define ELEMS_ALM "{\"$id\": 9, \"type\": \"map\", \"keys\": {\"enum\": [\"fire\", \"ice\", \"poison\"]}," \
                  " \"values\": {\"type\": \"u8\"}}"

static bool buf_has(const bzon_buffer *b, const char *text) {
    size_t n = strlen(text);
    for (size_t i = 0; i + n <= b->size; i++)
        if (memcmp((const char *)b->data + i, text, n) == 0) return true;
    return false;
}

static void test_typed_almanac(void) {
    size_t len;
    char *text = read_file("tests/data/registry.almanac.json", &len);
    CHECK(text);
    bzon_almanac *a = NULL, *b = NULL;
    CHECK_EQ(bzon_almanac_from_json(text, len, NULL, &a, NULL), BZON_OK);
    free(text);

    /* Keys get no identifiers, whatever their type. */
    CHECK_EQ(bzon_almanac_key_count(a), 10);
    const bzal_node *root = bzal_node_at(a, bzal_header(a)->root);
    const bzal_prop *p = bzal_props(a, root);
    const bzal_node *entities = bzal_node_at(a, p[0].node), *resist = bzal_node_at(a, p[2].node);
    const bzal_node *slots = bzal_node_at(a, p[4].node), *names = bzal_node_at(a, p[7].node);
    CHECK_EQ(bzal_map_key(a, entities)->type, BZON_U32);
    CHECK_EQ(bzal_map_key(a, entities)->size, 4);
    CHECK(!(entities->flags & BZAL_F_PACKED) && !bzal_is_fixed(entities));
    CHECK_EQ(bzal_node_at(a, resist->list)->type, BZON_REF);
    CHECK_EQ(bzal_map_key(a, resist)->type, BZON_ENUM);
    CHECK_EQ(bzal_map_key(a, resist)->count, 3);
    CHECK(resist->flags & BZAL_F_PACKED);
    CHECK_EQ(bzal_map_key(a, slots)->type, BZON_ENUM);
    CHECK_EQ(bzal_map_key(a, names)->type, BZON_STRING);

    /* JSON, the binary form and a C description all give the same block back. */
    bzon_buffer out = { 0 };
    CHECK_EQ(bzon_almanac_to_json(a, false, &out), BZON_OK);
    CHECK(buf_has(&out, "\"keys\":{\"$ref\":\"#/$defs/element\"}"));
    CHECK(buf_has(&out, "\"keys\":{\"description\":\"Equipment slot\",\"enum\":[\"head\""));
    CHECK(buf_has(&out, "\"names\":{\"type\":\"map\",\"values\""));   /* string keys: no `keys` */
    CHECK_EQ(bzon_almanac_from_json((const char *)out.data, out.size, NULL, &b, NULL), BZON_OK);
    CHECK(b && same_block(a, b));
    bzon_almanac_free(b);
    out.size = 0;
    CHECK_EQ(bzon_almanac_save(a, &out), BZON_OK);
    CHECK_EQ(bzon_almanac_load(out.data, out.size, 0, NULL, &b, NULL), BZON_OK);
    CHECK(b && same_block(a, b));
    bzon_almanac_free(b);
    bzon_buffer_free(&out);
    bzon_almanac_desc *d = NULL;
    CHECK_EQ(bzal_block_to_desc(a->block, a->block_size, bzon_allocator_or_default(NULL), &d, NULL), BZON_OK);
    CHECK_EQ(bzon_almanac_compile(d, NULL, &b, NULL), BZON_OK);
    CHECK(b && same_block(a, b));
    bzon_almanac_free(b);
    bzon_almanac_desc_free(d, NULL);
    bzon_almanac_free(a);

    /* String keys can be spelled out; that is the same almanac. */
    a = alm(STATS_ALM);
    b = alm("{\"$id\": 4, \"type\": \"map\", \"keys\": {\"type\": \"string\"}, \"values\": {\"type\": \"u16\"}}");
    CHECK(a && b && same_block(a, b));
    bzon_almanac_free(a);
    bzon_almanac_free(b);

    /* In C. */
    static const bzon_schema u16 = { .type = BZON_U16 }, u32 = { .type = BZON_U32 };
    static const bzon_schema ids = { .type = BZON_MAP, .keys = &u32, .values = &u16 };
    static const bzon_almanac_desc dd = { .id = 7, .root = &ids };
    bzon_error e;
    b = alm(IDS_ALM);
    CHECK_EQ(bzon_almanac_compile(&dd, NULL, &a, &e), BZON_OK);
    CHECK(b && same_block(a, b));
    bzon_almanac_free(a);
    bzon_almanac_free(b);
    static const bzon_schema stray = { .type = BZON_U16, .keys = &u32 };
    static const bzon_almanac_desc sd = { .id = 1, .root = &stray };
    CHECK_EQ(bzon_almanac_compile(&sd, NULL, &a, &e), BZON_E_ALMANAC);
    CHECK(strstr(e.message, "`keys` applies only to map"));
}

static void test_typed_invalid_almanacs(void) {
    static const struct { const char *keys, *why; } bad[] = {
        { "{\"type\": \"bool\"}", "map keys must be strings, integers or an enum, not bool" },
        { "{\"type\": \"f32\"}", "not f32" },
        { "{\"type\": \"blob\"}", "not blob" },
        { "{\"type\": \"array\", \"items\": {\"type\": \"u8\"}}", "not array" },
        { "{\"type\": \"object\", \"properties\": {}}", "not object" },
        { "{\"type\": \"map\", \"values\": {\"type\": \"u8\"}}", "not map" },
        { "{\"type\": \"u32\", \"nullable\": true}", "map keys cannot be nullable" },
        { "{\"type\": \"string\", \"length\": 4}", "do not apply to map keys" },
        { "{\"type\": \"string\", \"max_length\": 4}", "do not apply to map keys" },
        { "{\"type\": \"string\", \"compress\": true}", "do not apply to map keys" },
        { "{\"$ref\": \"#/$defs/f\"}", "but \"f\" is f64" },
        { "{\"$ref\": \"#/$defs/via\"}", "but \"via\" is f64" },
        { "{\"$ref\": \"#/$defs/maybe\"}", "map keys cannot be nullable" },
        { "{\"$ref\": \"#/$defs/e\", \"nullable\": true}", "map keys cannot be nullable" },
        { "{\"$ref\": \"#/$defs/nope\"}", "does not match any entry in $defs" },
        { "{\"enum\": []}", "enum needs at least one value" },
        { "3", "a schema must be an object" },
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        char json[512];
        snprintf(json, sizeof json,
                 "{\"$id\": 1, \"$defs\": {\"f\": {\"type\": \"f64\"}, \"via\": {\"$ref\": \"#/$defs/f\"},"
                 " \"e\": {\"enum\": [\"a\"]}, \"maybe\": {\"$ref\": \"#/$defs/e\", \"nullable\": true}},"
                 " \"type\": \"object\", \"properties\": {\"m\": {\"type\": \"map\", \"keys\": %s,"
                 " \"values\": {\"type\": \"u8\"}}}}", bad[i].keys);
        const bzon_error *e = alm_error(json);
        if (!strstr(e->message, bad[i].why)) fprintf(stderr, "  case %zu: %s at %s\n", i, e->message, e->path);
        CHECK(strstr(e->message, bad[i].why) != NULL);
        CHECK(strncmp(e->path, "/properties/m/keys", 18) == 0);
    }
    /* A key may refer to an enum or an integer through any number of definitions. */
    bzon_almanac *a = alm("{\"$id\": 1, \"$defs\": {\"id\": {\"type\": \"s64\"}, \"via\": {\"$ref\": \"#/$defs/id\"}},"
                          " \"type\": \"map\", \"keys\": {\"$ref\": \"#/$defs/via\"}, \"values\": {\"type\": \"u8\"}}");
    CHECK(a);
    bzon_almanac_free(a);
}

/* The vectors come from an implementation written from the specification alone. */
static void test_typed_fingerprint(void) {
    CHECK_EQ(fp_of(IDS_ALM), 0xb0932350u);
    size_t len;
    char *text = read_file("tests/data/registry.almanac.json", &len);
    CHECK(text);
    CHECK_EQ(fp_of(text), 0x66b801a5u);
    free(text);
    CHECK_EQ(fp_of("{\"$id\": \"game/world-v1\", \"description\": \"World state\","
                   " \"$defs\": {\"element\": {\"enum\": [\"fire\", \"ice\", \"poison\"]}},"
                   " \"type\": \"object\", \"properties\": {"
                   "\"entities\": {\"type\": \"map\", \"keys\": {\"type\": \"u32\"}, \"values\": {\"type\": \"object\","
                   " \"properties\": {\"name\": {\"type\": \"string\", \"required\": true},"
                   " \"weak\": {\"$ref\": \"#/$defs/element\"}}}},"
                   "\"resist\": {\"type\": \"map\", \"keys\": {\"$ref\": \"#/$defs/element\"},"
                   " \"values\": {\"type\": \"f32\"}}}}"), 0xacbe0332u);

    /* The key type is part of the schema; how it is written is not. */
    const uint32_t ids = fp_of(IDS_ALM), elems = fp_of(ELEMS_ALM);
    CHECK(ids != fp_of("{\"$id\": 7, \"type\": \"map\", \"values\": {\"type\": \"u16\"}}"));
    CHECK(ids != fp_of("{\"$id\": 7, \"type\": \"map\", \"keys\": {\"type\": \"s32\"}, \"values\": {\"type\": \"u16\"}}"));
    CHECK_EQ(fp_of("{\"$id\": 7, \"type\": \"map\", \"keys\": {\"type\": \"u32\", \"description\": \"id\"},"
                   " \"values\": {\"type\": \"u16\"}}"), ids);
    CHECK(elems != fp_of("{\"$id\": 9, \"type\": \"map\", \"keys\": {\"enum\": [\"fire\", \"ice\"]},"
                         " \"values\": {\"type\": \"u8\"}}"));
    CHECK(elems != fp_of("{\"$id\": 9, \"type\": \"map\", \"keys\": {\"enum\": [\"ice\", \"fire\", \"poison\"]},"
                         " \"values\": {\"type\": \"u8\"}}"));
    /* An enum key hashes the same inline and through $ref (the $defs list itself differs). */
    const char *inl = "{\"$id\": 9, \"$defs\": {\"e\": {\"enum\": [\"fire\", \"ice\", \"poison\"]}}, \"type\": \"map\","
                      " \"keys\": {\"enum\": [\"fire\", \"ice\", \"poison\"]}, \"values\": {\"type\": \"u8\"}}";
    const char *ref = "{\"$id\": 9, \"$defs\": {\"e\": {\"enum\": [\"fire\", \"ice\", \"poison\"]}}, \"type\": \"map\","
                      " \"keys\": {\"$ref\": \"#/$defs/e\"}, \"values\": {\"type\": \"u8\"}}";
    CHECK_EQ(fp_of(inl), fp_of(ref));
}

/* SPEC §8, the map with integer keys, byte for byte. */
static void test_typed_spec_example(void) {
    bzon_almanac *a = alm(IDS_ALM);
    CHECK(a);
    bzon_buffer bin = { 0 };
    CHECK_EQ(encode(a, "{\"300\": 30, \"7\": 100}", 0, &bin), BZON_OK);
    uint8_t want[64];
    size_t n = unhex("2C B0 01 07 00 10 50 23 93 B0"
                     "00 0E 00  02 00  07 00 00 00 2C 01 00 00  64 00 1E 00"
                     "12 09 30 14", want);
    CHECK_EQ(n, 31);
    CHECK(bin.size == n && memcmp(bin.data, want, n) == 0);
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);
}

static void test_typed_round_trips(void) {
    /* Integers sort by value, not as text; enums in the order of their list. */
    CHECK_STR(round_trip(IDS_ALM, "{\"10\": 1, \"9\": 2, \"100\": 3, \"0\": 4, \"4294967295\": 5}"),
              "{\"0\":4,\"9\":2,\"10\":1,\"100\":3,\"4294967295\":5}");
    CHECK_STR(round_trip(TEMPS_ALM, "{\"5\": \"e\", \"-32768\": \"a\", \"0\": \"d\", \"-1\": \"c\", \"32767\": \"f\", \"-10\": \"b\"}"),
              "{\"-32768\":\"a\",\"-10\":\"b\",\"-1\":\"c\",\"0\":\"d\",\"5\":\"e\",\"32767\":\"f\"}");
    CHECK_STR(round_trip(ELEMS_ALM, "{\"poison\": 3, \"fire\": 1, \"ice\": 2}"), "{\"fire\":1,\"ice\":2,\"poison\":3}");
    CHECK_STR(round_trip(IDS_ALM, "{}"), "{}");
    CHECK_STR(round_trip(ELEMS_ALM, "{\"ice\": 0}"), "{\"ice\":0}");
    /* A repeated key keeps its last value, as in any JSON object here. */
    CHECK_STR(round_trip(IDS_ALM, "{\"7\": 1, \"7\": 2}"), "{\"7\":2}");

    /* Sizes: no key table, K bytes a key. */
    bzon_almanac *a = alm(ELEMS_ALM);
    bzon_buffer bin = { 0 };
    CHECK_EQ(encode(a, "{\"poison\": 3, \"fire\": 1}", BZON_ENC_NO_CHECKSUM, &bin), BZON_OK);
    uint8_t want[32];
    size_t n = unhex("00 06 00  02 00  00 02  01 03", want);
    CHECK(bin.size == 10 + n && memcmp((const uint8_t *)bin.data + 10, want, n) == 0);
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);
    a = alm(TEMPS_ALM);
    CHECK_EQ(encode(a, "{\"-2\": \"no\", \"258\": \"\"}", BZON_ENC_NO_CHECKSUM, &bin), BZON_OK);
    n = unhex("00 0C 00  02 00  02 00 02 00  FE FF 02 01  6E 6F", want);   /* N, vend, keys, values */
    CHECK(bin.size == 10 + n && memcmp((const uint8_t *)bin.data + 10, want, n) == 0);
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);

    /* The registry: every key type, nested, compressed values, plain and zlib. */
    size_t alen, jlen;
    char *atext = read_file("tests/data/registry.almanac.json", &alen);
    char *jtext = read_file("tests/data/registry.json", &jlen);
    CHECK(atext && jtext);
    CHECK_EQ(bzon_almanac_from_json(atext, alen, NULL, &a, NULL), BZON_OK);
    for (int z = 0; z < 2; z++) {
        bzon_encode_opts eo = { z ? BZON_ENC_COMPRESS : 0u, -1, 0, 0 };
        bzon_buffer text = { 0 }, again = { 0 };
        bzon_error e;
        bzon_status est = bzon_encode_json(a, jtext, jlen, &eo, &bin, &e);
        if (z && est == BZON_E_UNSUPPORTED) break;   /* a build without zlib */
        CHECK_EQ(est, BZON_OK);
        bzon_decode_opts o = { 0, 0, false, false, true };
        CHECK_EQ(bzon_decode_json(a, bin.data, bin.size, &o, 0, &text, &e), BZON_OK);
        const char *want_json =
            "{\"entities\":{\"0\":{\"name\":\"zero\"},\"7\":{\"name\":\"hero\"},\"300\":{\"name\":\"bat\",\"hp\":7},"
            "\"4294967295\":{\"name\":\"last\",\"hp\":65535}},"
            "\"offsets\":{\"-128\":\"min\",\"-1\":\"neg\",\"0\":\"zero\",\"5\":\"five\",\"127\":\"max\"},"
            "\"resist\":{\"fire\":1.5,\"poison\":0.5},\"weak\":\"ice\",\"slots\":{\"head\":\"iron\",\"feet\":\"cloth\"},"
            "\"big\":{\"0\":{},\"18446744073709551615\":{\"-9223372036854775808\":true,\"-1\":false,"
            "\"9223372036854775807\":null}},\"wide\":{\"255\":\"/w==\",\"256\":\"\",\"65535\":\"AAEC\"},"
            "\"names\":{\"a\":1,\"b\":2}}";
        CHECK(text.size == strlen(want_json) && memcmp(text.data, want_json, text.size) == 0);
        CHECK_EQ(bzon_encode_json(a, (const char *)text.data, text.size, &eo, &again, &e), BZON_OK);
        CHECK(again.size == bin.size && memcmp(again.data, bin.data, bin.size) == 0);
        /* Through a tree as well. */
        bzon_doc *doc;
        bzon_value *v;
        CHECK_EQ(bzon_decode(a, bin.data, bin.size, &o, NULL, &doc, &v, &e), BZON_OK);
        again.size = 0;
        CHECK_EQ(bzon_encode(a, v, &eo, &again, &e), BZON_OK);
        CHECK(again.size == bin.size && memcmp(again.data, bin.data, bin.size) == 0);
        bzon_doc_free(doc);
        bzon_buffer_free(&text);
        bzon_buffer_free(&again);
        bin.size = 0;
    }
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);
    free(atext);
    free(jtext);
}

static void test_typed_cursor(void) {
    size_t alen, jlen;
    char *atext = read_file("tests/data/registry.almanac.json", &alen);
    char *jtext = read_file("tests/data/registry.json", &jlen);
    CHECK(atext && jtext);
    bzon_almanac *a = NULL;
    CHECK_EQ(bzon_almanac_from_json(atext, alen, NULL, &a, NULL), BZON_OK);
    bzon_buffer bin = { 0 };
    CHECK_EQ(bzon_encode_json(a, jtext, jlen, NULL, &bin, NULL), BZON_OK);
    bzon_reader *r;
    CHECK_EQ(bzon_reader_open(a, bin.data, bin.size, NULL, NULL, &r, NULL), BZON_OK);
    bzon_cursor root = bzon_root(r), m, v, k;
    const char *s;
    size_t n;
    uint64_t u;
    int64_t i;
    uint32_t ix;

    /* Unsigned keys: by number, by text, by path. */
    CHECK_EQ(bzon_cursor_key(root, "entities", &m), BZON_OK);
    CHECK_EQ(bzon_cursor_count(m), 4);
    CHECK_EQ(bzon_cursor_map_get_uint(m, 300, &v), BZON_OK);
    CHECK_EQ(bzon_cursor_key(v, "name", &v), BZON_OK);
    CHECK(bzon_cursor_string(v, &s, &n) == BZON_OK && n == 3 && memcmp(s, "bat", 3) == 0);
    CHECK_EQ(bzon_cursor_map_get_int(m, 7, &v), BZON_OK);
    CHECK_EQ(bzon_cursor_map_get_uint(m, 0, &v), BZON_OK);
    CHECK_EQ(bzon_cursor_map_get_uint(m, UINT32_MAX, &v), BZON_OK);
    CHECK_EQ(bzon_cursor_map_get_uint(m, 8, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_map_get_uint(m, (uint64_t)UINT32_MAX + 1, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_map_get_uint(m, ((uint64_t)1 << 32) + 7, &v), BZON_E_NOT_FOUND);   /* not 7 */
    CHECK_EQ(bzon_cursor_map_get_int(m, -1, &v), BZON_E_NOT_FOUND);                        /* not 0xFFFFFFFF */
    CHECK_EQ(bzon_cursor_map_get(m, "300", 3, &v), BZON_OK);
    CHECK_EQ(bzon_cursor_key(m, "4294967295", &v), BZON_OK);
    static const char *const not_keys[] = { "0300", "+300", "300 ", " 300", "3e2", "300.0", "-0", "", "0x7", "4294967296",
                                            "99999999999999999999999", "-7", "seven" };
    for (size_t q = 0; q < sizeof not_keys / sizeof *not_keys; q++)
        CHECK_EQ(bzon_cursor_map_get(m, not_keys[q], strlen(not_keys[q]), &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_path(root, "/entities/300/hp", &v), BZON_OK);
    CHECK(bzon_cursor_uint(v, &u) == BZON_OK && u == 7);
    CHECK_EQ(bzon_cursor_path(root, "/entities/0300/hp", &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_path(root, "/entities/7/hp", &v), BZON_E_NOT_FOUND);   /* the entry has no hp */

    /* Entries come in numeric order, with the key as a cursor of the key type. */
    static const uint64_t ids[] = { 0, 7, 300, UINT32_MAX };
    for (uint64_t e = 0; e < 4; e++) {
        CHECK_EQ(bzon_cursor_map_entry_at(m, e, &k, &v), BZON_OK);
        CHECK_EQ(bzon_cursor_type(k), BZON_U32);
        CHECK(bzon_cursor_uint(k, &u) == BZON_OK && u == ids[e]);
        CHECK_EQ(bzon_cursor_type(v), BZON_OBJECT);
        CHECK_EQ(bzon_cursor_string(k, &s, &n), BZON_E_TYPE);
    }
    CHECK_EQ(bzon_cursor_map_entry_at(m, 4, &k, &v), BZON_E_RANGE);
    CHECK_EQ(bzon_cursor_map_entry_at(m, 1, NULL, NULL), BZON_OK);
    CHECK_EQ(bzon_cursor_map_entry(m, 0, &s, &n, &v), BZON_E_TYPE);   /* the string-key shortcut */

    /* Signed keys. */
    CHECK_EQ(bzon_cursor_key(root, "offsets", &m), BZON_OK);
    static const int64_t offs[] = { -128, -1, 0, 5, 127 };
    static const char *const names[] = { "min", "neg", "zero", "five", "max" };
    for (uint64_t e = 0; e < 5; e++) {
        CHECK_EQ(bzon_cursor_map_entry_at(m, e, &k, &v), BZON_OK);
        CHECK(bzon_cursor_int(k, &i) == BZON_OK && i == offs[e]);
        CHECK_EQ(bzon_cursor_map_get_int(m, offs[e], &v), BZON_OK);
        CHECK(bzon_cursor_string(v, &s, &n) == BZON_OK && n == strlen(names[e]) && memcmp(s, names[e], n) == 0);
    }
    CHECK_EQ(bzon_cursor_map_get_uint(m, 127, &v), BZON_OK);
    CHECK_EQ(bzon_cursor_map_get_uint(m, 255, &v), BZON_E_NOT_FOUND);   /* not -1 */
    CHECK_EQ(bzon_cursor_map_get_uint(m, UINT64_MAX, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_map_get_int(m, -129, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_map_get_int(m, 128, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_map_get_int(m, INT64_MIN, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_path(root, "/offsets/-128", &v), BZON_OK);
    CHECK_EQ(bzon_cursor_path(root, "/offsets/-0", &v), BZON_E_NOT_FOUND);

    /* Enum keys: by index (a generated constant) or by name. */
    CHECK_EQ(bzon_cursor_key(root, "resist", &m), BZON_OK);
    double d;
    CHECK_EQ(bzon_cursor_map_get_uint(m, 2, &v), BZON_OK);
    CHECK(bzon_cursor_double(v, &d) == BZON_OK && d == 0.5);
    CHECK_EQ(bzon_cursor_map_get(m, "fire", 4, &v), BZON_OK);
    CHECK(bzon_cursor_double(v, &d) == BZON_OK && d == 1.5);
    CHECK_EQ(bzon_cursor_map_get_uint(m, 1, &v), BZON_E_NOT_FOUND);       /* ice: not in this map */
    CHECK_EQ(bzon_cursor_map_get(m, "ice", 3, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_map_get_uint(m, 3, &v), BZON_E_NOT_FOUND);       /* not in the enum */
    CHECK_EQ(bzon_cursor_map_get(m, "acid", 4, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_map_get(m, "2", 1, &v), BZON_E_NOT_FOUND);       /* names, not numbers */
    CHECK_EQ(bzon_cursor_map_entry_at(m, 1, &k, &v), BZON_OK);
    CHECK(bzon_cursor_enum(k, &ix, &s) == BZON_OK && ix == 2 && strcmp(s, "poison") == 0);
    CHECK_EQ(bzon_cursor_path(root, "/slots/feet", &v), BZON_OK);
    CHECK(bzon_cursor_enum(v, &ix, &s) == BZON_OK && strcmp(s, "cloth") == 0);

    /* 64-bit keys at both ends, and a map in a map. */
    CHECK_EQ(bzon_cursor_key(root, "big", &m), BZON_OK);
    CHECK_EQ(bzon_cursor_map_get_uint(m, UINT64_MAX, &m), BZON_OK);   /* `out` may be the map */
    CHECK_EQ(bzon_cursor_count(m), 3);
    bool b;
    CHECK_EQ(bzon_cursor_map_get_int(m, INT64_MIN, &v), BZON_OK);
    CHECK(bzon_cursor_bool(v, &b) == BZON_OK && b);
    CHECK_EQ(bzon_cursor_map_get_int(m, INT64_MAX, &v), BZON_OK);
    CHECK(bzon_cursor_is_null(v));
    CHECK_EQ(bzon_cursor_map_get_uint(m, (uint64_t)INT64_MAX + 1, &v), BZON_E_NOT_FOUND);   /* not INT64_MIN */
    CHECK_EQ(bzon_cursor_path(root, "/big/18446744073709551615/-1", &v), BZON_OK);
    CHECK(bzon_cursor_bool(v, &b) == BZON_OK && !b);
    CHECK_EQ(bzon_cursor_path(root, "/big/0", &m), BZON_OK);
    CHECK_EQ(bzon_cursor_count(m), 0);
    CHECK_EQ(bzon_cursor_map_get_int(m, 0, &v), BZON_E_NOT_FOUND);
    CHECK_EQ(bzon_cursor_map_entry_at(m, 0, &k, &v), BZON_E_RANGE);

    /* A string-keyed map: the number lookups do not apply; the key cursor is a string. */
    CHECK_EQ(bzon_cursor_key(root, "names", &m), BZON_OK);
    CHECK_EQ(bzon_cursor_map_get_uint(m, 1, &v), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_map_get_int(m, 1, &v), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_map_entry_at(m, 1, &k, &v), BZON_OK);
    CHECK_EQ(bzon_cursor_type(k), BZON_STRING);
    CHECK(bzon_cursor_string(k, &s, &n) == BZON_OK && n == 1 && s[0] == 'b');
    CHECK(bzon_cursor_uint(v, &u) == BZON_OK && u == 2);
    CHECK_EQ(bzon_cursor_map_entry(m, 1, &s, &n, &v), BZON_OK);

    /* Wrong types and arguments. */
    CHECK_EQ(bzon_cursor_map_get_uint(root, 1, &v), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_map_entry_at(root, 0, &k, &v), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_key(root, "entities", &m), BZON_OK);
    CHECK_EQ(bzon_cursor_map_get_uint(m, 7, NULL), BZON_E_ARG);
    bzon_cursor none;
    memset(&none, 0, sizeof none);
    CHECK_EQ(bzon_cursor_map_get_int(none, 7, &v), BZON_E_ARG);
    CHECK_EQ(bzon_cursor_map_entry_at(none, 0, &k, &v), BZON_E_ARG);

    /* Compressed values behind integer keys. */
    CHECK_EQ(bzon_cursor_path(root, "/wide/65535", &v), BZON_OK);
    CHECK(bzon_cursor_data_size(v, &u) == BZON_OK && u == 3);
    bzon_reader_close(r);
    bzon_buffer_free(&bin);

    /* A null map. */
    CHECK_EQ(encode(a, "{\"entities\": {}, \"wide\": null}", 0, &bin), BZON_OK);
    CHECK_EQ(bzon_reader_open(a, bin.data, bin.size, NULL, NULL, &r, NULL), BZON_OK);
    CHECK_EQ(bzon_cursor_key(bzon_root(r), "wide", &m), BZON_OK);
    CHECK(bzon_cursor_is_null(m));
    CHECK_EQ(bzon_cursor_map_get_uint(m, 1, &v), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_map_entry_at(m, 0, &k, &v), BZON_E_TYPE);
    CHECK_EQ(bzon_cursor_count(m), 0);
    bzon_reader_close(r);
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);
    free(atext);
    free(jtext);
}

/* Many entries, unsorted input, W=3: every key is found, and no other. */
static void test_typed_large(void) {
    bzon_almanac *a = alm("{\"$id\": 7, \"type\": \"map\", \"keys\": {\"type\": \"s32\"}, \"values\": {\"type\": \"string\"}}");
    CHECK(a);
    enum { N = 20000 };
    bzon_doc *doc = bzon_doc_new(NULL);
    bzon_value *obj = bzon_new_object(doc);
    char key[32], val[32];
    for (long i = 0; i < N; i++) {
        long id = (i * 7919L) % N * 3 - N;   /* multiples of 3 from -N, in a scrambled order */
        snprintf(key, sizeof key, "%ld", id);
        int vn = snprintf(val, sizeof val, "v%ld", id);
        CHECK_EQ(bzon_object_set(obj, key, bzon_new_string(doc, val, (size_t)vn)), BZON_OK);
    }
    bzon_buffer bin = { 0 };
    bzon_error e;
    CHECK_EQ(bzon_encode(a, obj, NULL, &bin, &e), BZON_OK);
    bzon_doc_free(doc);
    CHECK_EQ(((const uint8_t *)bin.data)[5] & 0x06, 0x02);   /* W=3 */
    bzon_reader *r;
    bzon_decode_opts o = { 0, 0, false, true, true };
    CHECK_EQ(bzon_reader_open(a, bin.data, bin.size, &o, NULL, &r, &e), BZON_OK);
    bzon_cursor m = bzon_root(r), k, v;
    CHECK_EQ(bzon_cursor_count(m), N);
    long bad = 0;
    for (long i = 0; i < N; i++) {
        long id = i * 3 - N;
        const char *s;
        size_t n;
        int64_t got;
        int vn = snprintf(val, sizeof val, "v%ld", id);
        if (bzon_cursor_map_get_int(m, id, &v) != BZON_OK || bzon_cursor_string(v, &s, &n) != BZON_OK ||
            n != (size_t)vn || memcmp(s, val, n) != 0)
            bad++;
        if (bzon_cursor_map_get_int(m, id + 1, &v) != BZON_E_NOT_FOUND) bad++;
        if (bzon_cursor_map_entry_at(m, (uint64_t)i, &k, NULL) != BZON_OK || bzon_cursor_int(k, &got) != BZON_OK ||
            got != id)
            bad++;
    }
    CHECK_EQ(bad, 0);
    bzon_reader_close(r);
    bzon_buffer_free(&bin);
    bzon_almanac_free(a);
}

static void test_typed_encode_errors(void) {
    static const struct { const char *alm, *json; bzon_status st; const char *why, *path; } bad[] = {
        { IDS_ALM, "{\"07\": 1}", BZON_E_TYPE, "map key is not an unsigned integer in plain decimal", "/07" },
        { IDS_ALM, "{\"+7\": 1}", BZON_E_TYPE, "not an unsigned integer", "/+7" },
        { IDS_ALM, "{\"7.0\": 1}", BZON_E_TYPE, "not an unsigned integer", "/7.0" },
        { IDS_ALM, "{\"\": 1}", BZON_E_TYPE, "not an unsigned integer", "/" },
        { IDS_ALM, "{\"1e3\": 1}", BZON_E_TYPE, "not an unsigned integer", "/1e3" },
        { IDS_ALM, "{\" 7\": 1}", BZON_E_TYPE, "not an unsigned integer", "/ 7" },
        { IDS_ALM, "{\"a/b\": 1}", BZON_E_TYPE, "not an unsigned integer", "/a~1b" },
        { IDS_ALM, "{\"-1\": 1}", BZON_E_RANGE, "map key does not fit in u32", "/-1" },
        { IDS_ALM, "{\"4294967296\": 1}", BZON_E_RANGE, "map key does not fit in u32", "/4294967296" },
        { IDS_ALM, "{\"99999999999999999999999999\": 1}", BZON_E_RANGE, "does not fit in u32", "/99999999999999999999999999" },
        { IDS_ALM, "{\"7\": 70000}", BZON_E_RANGE, "70000 does not fit in u16", "/7" },
        { IDS_ALM, "[1]", BZON_E_TYPE, "expected map", "" },
        { TEMPS_ALM, "{\"-0\": \"x\"}", BZON_E_TYPE, "map key is not an integer in plain decimal", "/-0" },
        { TEMPS_ALM, "{\"-\": \"x\"}", BZON_E_TYPE, "not an integer", "/-" },
        { TEMPS_ALM, "{\"--1\": \"x\"}", BZON_E_TYPE, "not an integer", "/--1" },
        { TEMPS_ALM, "{\"-01\": \"x\"}", BZON_E_TYPE, "not an integer", "/-01" },
        { TEMPS_ALM, "{\"32768\": \"x\"}", BZON_E_RANGE, "does not fit in s16", "/32768" },
        { TEMPS_ALM, "{\"-32769\": \"x\"}", BZON_E_RANGE, "does not fit in s16", "/-32769" },
        { TEMPS_ALM, "{\"-9223372036854775809\": \"x\"}", BZON_E_RANGE, "does not fit in s16", "/-9223372036854775809" },
        { ELEMS_ALM, "{\"acid\": 1}", BZON_E_TYPE, "map key is not one of the enum values", "/acid" },
        { ELEMS_ALM, "{\"Fire\": 1}", BZON_E_TYPE, "not one of the enum values", "/Fire" },
        { ELEMS_ALM, "{\"0\": 1}", BZON_E_TYPE, "not one of the enum values", "/0" },
        { ELEMS_ALM, "{\"fire\": 1, \"\": 2}", BZON_E_TYPE, "not one of the enum values", "/" },
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        bzon_almanac *a = alm(bad[i].alm);
        bzon_buffer bin = { 0 };
        bzon_error e;
        bzon_status st = bzon_encode_json(a, bad[i].json, strlen(bad[i].json), NULL, &bin, &e);
        if (st != bad[i].st || !strstr(e.message, bad[i].why) || strcmp(e.path, bad[i].path) != 0)
            fprintf(stderr, "  case %zu: %s: %s at \"%s\"\n", i, bzon_status_str(st), e.message, e.path);
        CHECK_EQ(st, bad[i].st);
        CHECK(strstr(e.message, bad[i].why) != NULL);
        CHECK_STR(e.path, bad[i].path);
        CHECK_EQ(bin.size, 0);
        bzon_buffer_free(&bin);
        bzon_almanac_free(a);
    }
    /* The extremes of each width are keys. */
    CHECK_STR(round_trip("{\"$id\": 1, \"type\": \"map\", \"keys\": {\"type\": \"u8\"}, \"values\": {\"type\": \"bool\"}}",
                         "{\"255\": true, \"0\": false}"), "{\"0\":false,\"255\":true}");
    CHECK_STR(round_trip("{\"$id\": 1, \"type\": \"map\", \"keys\": {\"type\": \"s64\"}, \"values\": {\"type\": \"bool\"}}",
                         "{\"9223372036854775807\": true, \"-9223372036854775808\": false}"),
              "{\"-9223372036854775808\":false,\"9223372036854775807\":true}");
    CHECK_STR(round_trip("{\"$id\": 1, \"type\": \"map\", \"keys\": {\"type\": \"u64\"}, \"values\": {\"type\": \"bool\"}}",
                         "{\"18446744073709551615\": true, \"9223372036854775808\": false}"),
              "{\"9223372036854775808\":false,\"18446744073709551615\":true}");
}

/* Containers by hand: what validation rejects, and that lazy reads stay in bounds. */
static void typed_cases(const char *alm_json, const bad_case *cases, size_t n) {
    bzon_almanac *a = alm(alm_json);
    CHECK(a);
    for (size_t i = 0; i < n; i++) {
        uint8_t c[128];
        size_t cn = container(a, cases[i].data, c);
        bzon_error e;
        bzon_reader *r = NULL;
        bzon_status st = bzon_reader_open(a, c, cn, NULL, NULL, &r, &e);
        CHECK_EQ(st == BZON_OK, cases[i].opens);
        if (r) {
            bzon_cursor root = bzon_root(r), k, v;
            uint64_t count = bzon_cursor_count(root), u;
            int64_t s;
            uint32_t ix;
            const char *name;
            for (uint64_t q = 0; q < count + 2; q++) {
                if (bzon_cursor_map_entry_at(root, q, &k, &v) != BZON_OK) continue;
                (void)bzon_cursor_uint(k, &u);
                (void)bzon_cursor_int(k, &s);
                (void)bzon_cursor_enum(k, &ix, &name);
                (void)bzon_cursor_uint(v, &u);
            }
            for (int64_t q = -3; q < 600; q += 7) (void)bzon_cursor_map_get_int(root, q, &v);
            (void)bzon_cursor_map_get(root, "fire", 4, &v);
            (void)bzon_cursor_map_get(root, "7", 1, &v);
            bzon_reader_close(r);
        }
        bzon_decode_opts o = { 0, 0, false, true, true };
        st = bzon_reader_open(a, c, cn, &o, NULL, &r, &e);
        if (cases[i].why) {
            if (st != BZON_E_FORMAT || !strstr(e.message, cases[i].why))
                fprintf(stderr, "  case %zu: %s: %s\n", i, bzon_status_str(st), e.message);
            CHECK_EQ(st, BZON_E_FORMAT);
            CHECK(strstr(e.message, cases[i].why) != NULL);
        } else {
            if (st != BZON_OK) fprintf(stderr, "  case %zu: %s\n", i, e.message);
            CHECK_EQ(st, BZON_OK);
            bzon_reader_close(r);
        }
    }
    bzon_almanac_free(a);
}

static void test_typed_malformed(void) {
    static const bad_case ids[] = {
        { "00 0E 00  02 00  07 00 00 00 2C 01 00 00  64 00 1E 00", NULL, true },
        { "00 02 00  00 00", NULL, true },
        { "00 0E 00  02 00  2C 01 00 00 07 00 00 00  64 00 1E 00", "map keys are out of order", true },
        { "00 0E 00  02 00  07 00 00 00 07 00 00 00  64 00 1E 00", "map keys are repeated", true },
        { "00 0E 00  02 00  00 00 00 01 FF FF FF 00  64 00 1E 00", "map keys are out of order", true },   /* not bytewise */
        { "00 0D 00  02 00  07 00 00 00 2C 01 00 00  64 00 1E", "map size does not match its entry count", true },
        { "00 0F 00  02 00  07 00 00 00 2C 01 00 00  64 00 1E 00 00", "map size does not match its entry count", true },
        { "00 0E 00  03 00  07 00 00 00 2C 01 00 00  64 00 1E 00", "map size does not match its entry count", true },
        { "00 0E 00  FF FF  07 00 00 00 2C 01 00 00  64 00 1E 00", "keys extend past the map", true },
        { "00 05 00  01 00  07 00 00", "keys extend past the map", true },
        { "00 01 00  00", "map is truncated", true },
    };
    typed_cases(IDS_ALM, ids, sizeof ids / sizeof *ids);
    static const bad_case temps[] = {
        { "00 0C 00  02 00  02 00 02 00  FE FF 02 01  6E 6F", NULL, true },
        { "00 0C 00  02 00  02 00 02 00  02 01 FE FF  6E 6F", "map keys are out of order", true },   /* 258, -2 */
        { "00 0C 00  02 00  02 00 02 00  00 80 FF 7F  6E 6F", NULL, true },                          /* min, max */
        { "00 0C 00  02 00  02 00 02 00  FF 7F 00 80  6E 6F", "map keys are out of order", true },
        { "00 0C 00  02 00  03 00 02 00  FE FF 02 01  6E 6F", "value table is not non-decreasing", true },
        { "00 0C 00  02 00  02 00 03 00  FE FF 02 01  6E 6F", "last value-table entry does not match the values", true },
        { "00 07 00  02 00  00 00 00 00  FE", "keys extend past the map", true },
    };
    typed_cases(TEMPS_ALM, temps, sizeof temps / sizeof *temps);
    static const bad_case elems[] = {
        { "00 06 00  02 00  00 02  01 03", NULL, true },
        { "00 06 00  02 00  02 00  01 03", "map keys are out of order", true },
        { "00 06 00  02 00  02 02  01 03", "map keys are repeated", true },
        { "00 06 00  02 00  00 03  01 03", "map key 3 is not a value of its enum", true },
        { "00 04 00  01 00  FF  01", "map key 255 is not a value of its enum", true },
        { "00 0A 00  04 00  00 01 02 02  01 02 03 04", "map keys are repeated", true },
    };
    typed_cases(ELEMS_ALM, elems, sizeof elems / sizeof *elems);

    /* The error names the key as its text and points at its bytes. */
    bzon_almanac *a = alm(IDS_ALM);
    uint8_t c[64];
    size_t cn = container(a, "00 0E 00  02 00  2C 01 00 00 07 00 00 00  64 00 1E 00", c);
    bzon_error e;
    bzon_doc *doc;
    bzon_value *v;
    CHECK_EQ(bzon_decode(a, c, cn, NULL, NULL, &doc, &v, &e), BZON_E_FORMAT);
    CHECK_STR(e.path, "/7");
    CHECK_EQ(e.offset, 10 + 1 + 2 + 2 + 4);
    bzon_almanac_free(a);
    a = alm(ELEMS_ALM);
    cn = container(a, "00 06 00  02 00  00 03  01 03", c);
    CHECK_EQ(bzon_decode(a, c, cn, NULL, NULL, &doc, &v, &e), BZON_E_FORMAT);
    CHECK_STR(e.path, "/1");   /* no name to give: the entry's position */
    CHECK_EQ(e.offset, 10 + 1 + 2 + 2 + 1);
    bzon_almanac_free(a);
}

static void test_typed_corruption(void) { corruption("tests/data/registry.almanac.json", "tests/data/registry.json"); }
static void test_typed_oom(void) { oom("tests/data/registry.almanac.json", "tests/data/registry.json"); }

int main(void) {
    RUN(test_almanac);
    RUN(test_c_description);
    RUN(test_invalid_almanacs);
    RUN(test_fingerprint);
    RUN(test_spec_example);
    RUN(test_round_trips);
    RUN(test_atlas);
    RUN(test_cursor);
    RUN(test_large);
    RUN(test_encode_errors);
    RUN(test_malformed);
    RUN(test_corruption);
    RUN(test_oom);
    RUN(test_typed_almanac);
    RUN(test_typed_invalid_almanacs);
    RUN(test_typed_fingerprint);
    RUN(test_typed_spec_example);
    RUN(test_typed_round_trips);
    RUN(test_typed_cursor);
    RUN(test_typed_large);
    RUN(test_typed_encode_errors);
    RUN(test_typed_malformed);
    RUN(test_typed_corruption);
    RUN(test_typed_oom);
    return TEST_EXIT();
}
