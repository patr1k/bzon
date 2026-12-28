/* Milestone 2: almanac <-> JSON, almanac -> description, and .bzal save/load. */
#include "almanac.h"
#include "test.h"

/* ------------------------------------------------------------------------ */
/* Almanacs under test                                                       */
/* ------------------------------------------------------------------------ */

static const char ex1_json[] =
    "{\n"
    "  \"$schema\": \"https://patr1k.github.io/bzon/almanac/v0/schema.json\",\n"
    "  \"$id\": 1,\n"
    "  \"description\": \"Address\",\n"
    "  \"type\": \"object\",\n"
    "  \"properties\": {\n"
    "    \"streetAddress\": { \"type\": \"string\", \"max_length\": 100, \"required\": true },\n"
    "    \"city\":          { \"type\": \"string\", \"max_length\": 100, \"required\": true },\n"
    "    \"state\":         { \"enum\": [\"CO\", \"WY\", \"UT\", \"NM\", \"TX\"], \"required\": true },\n"
    "    \"zip\":           { \"type\": \"string\", \"length\": 5, \"required\": true },\n"
    "    \"zip_ext\":       { \"type\": \"string\", \"length\": 4 }\n"
    "  }\n"
    "}\n";

static const char ex2_json[] =
    "{ \"$id\": 2, \"description\": \"Student roster\", \"type\": \"array\", \"max_length\": 60,\n"
    "  \"items\": { \"type\": \"object\", \"properties\": {\n"
    "    \"firstName\": { \"type\": \"string\", \"max_length\": 30, \"required\": true },\n"
    "    \"lastName\":  { \"type\": \"string\", \"max_length\": 30, \"required\": true },\n"
    "    \"dob\": { \"description\": \"[year, month, day]\", \"type\": \"array\",\n"
    "             \"prefixItems\": [ { \"type\": \"u16\" }, { \"type\": \"u8\" }, { \"type\": \"u8\" } ],\n"
    "             \"items\": false, \"required\": true },\n"
    "    \"gender\": { \"enum\": [\"M\", \"F\", \"U\"], \"required\": true },\n"
    "    \"gpa\": { \"type\": \"object\", \"properties\": {\n"
    "        \"weighted\": { \"type\": \"f32\" }, \"unweighted\": { \"type\": \"f32\" } } },\n"
    "    \"photo\": { \"description\": \"JPEG bytes, up to 1 MB\", \"type\": \"blob\",\n"
    "               \"max_length\": 1000000, \"nullable\": true } } } }";

static const char ex3_json[] =
    "{ \"$schema\": \"https://patr1k.github.io/bzon/almanac/v0/schema.json\",\n"
    "  \"$id\": \"game/scene-v1\", \"description\": \"Scene graph\",\n"
    "  \"$defs\": {\n"
    "    \"vec3\": { \"type\": \"array\", \"items\": { \"type\": \"f32\" }, \"length\": 3 },\n"
    "    \"node\": { \"type\": \"object\", \"properties\": {\n"
    "        \"name\":     { \"type\": \"string\", \"max_length\": 64, \"required\": true },\n"
    "        \"position\": { \"$ref\": \"#/$defs/vec3\", \"required\": true },\n"
    "        \"mesh\":     { \"type\": \"string\", \"nullable\": true },\n"
    "        \"children\": { \"type\": \"array\", \"items\": { \"$ref\": \"#/$defs/node\" } } } }\n"
    "  },\n"
    "  \"$ref\": \"#/$defs/node\" }";

/* Every keyword, escapes in names, unknown keywords (ignored) and unusual values. */
static const char features_json[] =
    "{ \"$id\": \"features \\\"\\u00e9\\\"\", \"description\": \"line1\\nline2\\t\\u0001\",\n"
    "  \"title\": \"ignored\", \"$comment\": [1, 2, {\"x\": null}],\n"
    "  \"$defs\": {\n"
    "    \"a/b~c\": { \"type\": \"string\", \"compress\": true, \"max_length\": 18446744073709551615 },\n"
    "    \"maybe\": { \"$ref\": \"#/$defs/a~1b~0c\", \"nullable\": true, \"description\": \"via ref\" },\n"
    "    \"bytes\": { \"type\": \"blob\", \"length\": 0 }\n"
    "  },\n"
    "  \"type\": \"object\", \"required\": true, \"minProperties\": 1,\n"
    "  \"properties\": {\n"
    "    \"\": { \"type\": \"bool\" },\n"
    "    \"caf\\u00e9/~\": { \"type\": \"s64\", \"nullable\": true, \"required\": true, \"minimum\": -5 },\n"
    "    \"tuple\": { \"type\": \"array\", \"prefixItems\": [ { \"type\": \"f16\" }, { \"$ref\": \"#/$defs/maybe\" } ],\n"
    "                 \"items\": { \"type\": \"u32\" }, \"length\": 4, \"max_length\": 4 },\n"
    "    \"list\": { \"type\": \"array\", \"items\": { \"type\": \"object\", \"properties\": {} }, \"nullable\": true },\n"
    "    \"e\": { \"type\": \"enum\", \"enum\": [\"x\", \"\", \"y z\"], \"description\": \"\" },\n"
    "    \"blobs\": { \"type\": \"array\", \"items\": { \"$ref\": \"#/$defs/bytes\" } },\n"
    "    \"all\": { \"type\": \"array\", \"prefixItems\": [\n"
    "      {\"type\":\"u8\"},{\"type\":\"s8\"},{\"type\":\"u16\"},{\"type\":\"s16\"},{\"type\":\"u32\"},{\"type\":\"s32\"},\n"
    "      {\"type\":\"u64\"},{\"type\":\"s64\"},{\"type\":\"f16\"},{\"type\":\"f32\"},{\"type\":\"f64\"},{\"type\":\"bool\"} ] }\n"
    "  } }";

static char *read_file(const char *rel, size_t *len) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", BZON_SOURCE_DIR, rel);
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "  cannot open %s\n", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)n + 1);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); buf = NULL; }
    fclose(f);
    if (buf) { buf[n] = '\0'; *len = (size_t)n; }
    return buf;
}

static bzon_almanac *from_json(const char *text, size_t len) {
    bzon_almanac *a = NULL;
    bzon_error err;
    bzon_status st = bzon_almanac_from_json(text, len, NULL, &a, &err);
    if (st != BZON_OK)
        fprintf(stderr, "  from_json failed: %s: %s (at \"%s\", offset %llu)\n", bzon_status_str(st),
                err.message, err.path, (unsigned long long)err.offset);
    return a;
}

static bool same_block(const bzon_almanac *a, const bzon_almanac *b) {
    return a->block_size == b->block_size && memcmp(a->block, b->block, a->block_size) == 0;
}

/* to_json as a NUL-terminated malloc'd string. */
static char *to_json(const bzon_almanac *a, bool pretty) {
    bzon_buffer buf = { 0 };
    if (bzon_almanac_to_json(a, pretty, &buf) != BZON_OK || !bzon_buf_putc(&buf, '\0')) {
        bzon_buffer_free(&buf);
        return NULL;
    }
    return (char *)buf.data;   /* default allocator: free() is fine */
}

static unsigned id_of(const bzon_almanac *a, const bzal_node *obj, const char *name) {
    long i = bzal_find_prop(a, obj, name, strlen(name));
    return i < 0 ? 0 : bzal_props(a, bzal_resolve(a, obj))[i].id;
}

/* ------------------------------------------------------------------------ */
/* JSON -> almanac                                                           */
/* ------------------------------------------------------------------------ */

static void test_spec_examples(void) {
    bzon_almanac *a = from_json(ex1_json, sizeof ex1_json - 1);
    CHECK(a);
    const bzal_node *root = bzal_node_at(a, bzal_header(a)->root);
    CHECK_EQ(bzon_almanac_id(a), 1);
    CHECK_EQ(id_of(a, root, "streetAddress"), 1);
    CHECK_EQ(id_of(a, root, "zip_ext"), 5);
    CHECK_STR(bzal_str(a, bzal_header(a)->description), "Address");
    CHECK_EQ(root->description, 0);                 /* the almanac's, not the node's */
    bzon_almanac_free(a);

    a = from_json(ex2_json, sizeof ex2_json - 1);
    CHECK(a);
    root = bzal_node_at(a, bzal_header(a)->root);
    const bzal_node *item = bzal_node_at(a, root->items);
    CHECK_EQ(id_of(a, item, "dob"), 3);
    CHECK_EQ(id_of(a, item, "unweighted"), 0);      /* nested, not on the item itself */
    CHECK_EQ(bzon_almanac_key_count(a), 8);
    const bzal_node *dob = bzal_node_at(a, bzal_props(a, item)[2].node);
    CHECK(bzal_is_fixed(dob) && dob->size == 4 && (dob->flags & BZAL_F_PACKED));
    bzon_almanac_free(a);

    a = from_json(ex3_json, sizeof ex3_json - 1);
    CHECK(a);
    CHECK_EQ(bzon_almanac_id(a), 0x6d93);
    CHECK_STR(bzal_str(a, bzal_header(a)->id_string), "game/scene-v1");
    root = bzal_node_at(a, bzal_header(a)->root);
    CHECK_EQ(root->type, BZON_REF);
    CHECK_EQ(id_of(a, root, "children"), 4);
    CHECK(bzal_is_fixed(bzal_find_def(a, "vec3", 4)));
    bzon_almanac_free(a);
}

/* The same almanac built from C structs gives the identical block. */
static void test_json_matches_c_description(void) {
    static const char *const states[] = { "CO", "WY", "UT", "NM", "TX" };
    static const bzon_schema street = { .type = BZON_STRING, .max_length = 100 };
    static const bzon_schema state  = { .type = BZON_ENUM, .enum_values = states, .enum_count = 5 };
    static const bzon_schema zip    = { .type = BZON_STRING, .has_length = true, .length = 5 };
    static const bzon_schema zipx   = { .type = BZON_STRING, .has_length = true, .length = 4 };
    static const bzon_property props[] = {
        { "streetAddress", &street, true }, { "city", &street, true }, { "state", &state, true },
        { "zip", &zip, true }, { "zip_ext", &zipx, false },
    };
    static const bzon_schema root = { .type = BZON_OBJECT, .properties = props, .property_count = 5 };
    bzon_almanac_desc d = { .id = 1, .description = "Address", .root = &root };

    bzon_almanac *c = NULL, *j = from_json(ex1_json, sizeof ex1_json - 1);
    CHECK(j);
    CHECK_EQ(bzon_almanac_compile(&d, NULL, &c, NULL), BZON_OK);
    CHECK(same_block(c, j));
    bzon_almanac_free(c);

    /* The description may sit on the root schema instead: same almanac. */
    static const bzon_schema root2 = { .type = BZON_OBJECT, .properties = props, .property_count = 5,
                                       .description = "Address" };
    d.root = &root2;
    d.description = NULL;
    CHECK_EQ(bzon_almanac_compile(&d, NULL, &c, NULL), BZON_OK);
    CHECK(same_block(c, j));
    bzon_almanac_free(c);
    d.description = "Address";                      /* both, but equal: fine */
    CHECK_EQ(bzon_almanac_compile(&d, NULL, &c, NULL), BZON_OK);
    CHECK(same_block(c, j));
    bzon_almanac_free(c);

    bzon_error err;
    d.description = "Other";                        /* both, different: rejected */
    CHECK_EQ(bzon_almanac_compile(&d, NULL, &c, &err), BZON_E_ALMANAC);
    CHECK_STR(err.path, "/description");
    bzon_almanac_free(j);
}

static void test_features(void) {
    bzon_almanac *a = from_json(features_json, sizeof features_json - 1);
    CHECK(a);
    const bzal_block *h = bzal_header(a);
    CHECK_STR(bzal_str(a, h->id_string), "features \"\xC3\xA9\"");
    CHECK_EQ(h->def_count, 3);
    CHECK_STR(bzal_str(a, bzal_defs(a)[0].name), "a/b~c");
    const bzal_node *root = bzal_node_at(a, h->root);
    CHECK_EQ(id_of(a, root, ""), 1);
    CHECK_EQ(id_of(a, root, "caf\xC3\xA9/~"), 2);
    const bzal_node *maybe = bzal_find_def(a, "maybe", 5);
    CHECK(maybe && maybe->type == BZON_REF && bzal_is_nullable(maybe));
    CHECK_STR(bzal_str(a, maybe->ref_name), "a/b~c");
    const bzal_node *s = bzal_find_def(a, "a/b~c", 5);
    CHECK(s->max_length == UINT64_MAX && (s->flags & BZAL_F_COMPRESS) && !bzal_is_fixed(s));
    long e = bzal_find_prop(a, root, "e", 1);
    const bzal_node *en = bzal_node_at(a, bzal_props(a, root)[e].node);
    CHECK_EQ(bzal_find_enum(a, en, "", 0), 1);
    CHECK(en->description != 0 && bzal_str_len(a, en->description) == 0);   /* "" is kept */
    bzon_almanac_free(a);
}

/* Round trip through every path: to_json (pretty and compact), to_desc, save/load. */
static void round_trip(const char *text, size_t len) {
    bzon_almanac *a = from_json(text, len);
    CHECK(a);
    char *pretty = to_json(a, true), *compact = to_json(a, false);
    CHECK(pretty && compact);
    CHECK(strchr(compact, '\n') == NULL);

    bzon_almanac *b = from_json(pretty, strlen(pretty));
    bzon_almanac *c = from_json(compact, strlen(compact));
    CHECK(b && c);
    CHECK(same_block(a, b));
    CHECK(same_block(a, c));
    char *pretty2 = to_json(b, true);
    CHECK_STR(pretty2, pretty);                     /* to_json is a fixed point */

    bzon_almanac_desc *d = NULL;
    CHECK_EQ(bzon_almanac_to_desc(a, NULL, &d), BZON_OK);
    bzon_almanac *e = NULL;
    CHECK_EQ(bzon_almanac_compile(d, NULL, &e, NULL), BZON_OK);
    CHECK(same_block(a, e));
    bzon_almanac_desc_free(d, NULL);

    bzon_buffer file = { 0 };
    CHECK_EQ(bzon_almanac_save(a, &file), BZON_OK);
    CHECK_EQ(file.size, 32 + a->block_size);
    static const uint32_t modes[] = { 0, BZON_ALM_LOAD_TRUSTED, BZON_ALM_LOAD_IN_PLACE,
                                      BZON_ALM_LOAD_IN_PLACE | BZON_ALM_LOAD_TRUSTED };
    for (size_t m = 0; m < 4; m++) {
        bzon_almanac *l = NULL;
        bzon_error err;
        bzon_status st = bzon_almanac_load(file.data, file.size, modes[m], NULL, &l, &err);
        if (st != BZON_OK) fprintf(stderr, "  load: %s\n", err.message);
        CHECK_EQ(st, BZON_OK);
        CHECK(same_block(a, l));
        CHECK((l->block == file.data + 32) == ((modes[m] & BZON_ALM_LOAD_IN_PLACE) != 0));
        char *lj = to_json(l, true);
        CHECK_STR(lj, pretty);
        free(lj);
        bzon_almanac_free(l);
    }
    bzon_buffer_free(&file);
    free(pretty);
    free(pretty2);
    free(compact);
    bzon_almanac_free(a);
    bzon_almanac_free(b);
    bzon_almanac_free(c);
    bzon_almanac_free(e);
}

static void test_round_trips(void) {
    round_trip(ex1_json, sizeof ex1_json - 1);
    round_trip(ex2_json, sizeof ex2_json - 1);
    round_trip(ex3_json, sizeof ex3_json - 1);
    round_trip(features_json, sizeof features_json - 1);
    static const char *const samples[] = { "samples/bios.almanac.json", "samples/employees.almanac.json",
                                           "tests/data/atlas.almanac.json", "tests/data/registry.almanac.json" };
    for (size_t i = 0; i < 4; i++) {
        size_t len = 0;
        char *text = read_file(samples[i], &len);
        CHECK(text);
        round_trip(text, len);
        free(text);
    }
}

static void test_samples(void) {
    size_t len;
    char *text = read_file("samples/employees.almanac.json", &len);
    CHECK(text);
    bzon_almanac *a = from_json(text, len);
    free(text);
    CHECK(a);
    CHECK_EQ(bzon_almanac_id(a), bzon_almanac_id_from_string("samples/employees", 17));
    CHECK_EQ(bzon_almanac_key_count(a), 26);
    CHECK_EQ(bzon_almanac_id_width(a), 1);
    const bzal_node *item = bzal_node_at(a, bzal_node_at(a, bzal_header(a)->root)->items);
    CHECK_EQ(id_of(a, item, "employee"), 1);
    bzon_almanac_free(a);

    text = read_file("samples/bios.almanac.json", &len);
    CHECK(text);
    a = from_json(text, len);
    free(text);
    CHECK(a);
    CHECK_EQ(bzon_almanac_key_count(a), 5);
    bzon_almanac_free(a);
}

/* The canonical JSON form, byte for byte. */
static void test_canonical_output(void) {
    bzon_almanac *a = from_json(ex1_json, sizeof ex1_json - 1);
    CHECK(a);
    char *j = to_json(a, false);
    CHECK_STR(j,
        "{\"$schema\":\"https://patr1k.github.io/bzon/almanac/v0/schema.json\",\"$id\":1,"
        "\"description\":\"Address\",\"type\":\"object\",\"properties\":{"
        "\"streetAddress\":{\"type\":\"string\",\"max_length\":100,\"required\":true},"
        "\"city\":{\"type\":\"string\",\"max_length\":100,\"required\":true},"
        "\"state\":{\"enum\":[\"CO\",\"WY\",\"UT\",\"NM\",\"TX\"],\"required\":true},"
        "\"zip\":{\"type\":\"string\",\"length\":5,\"required\":true},"
        "\"zip_ext\":{\"type\":\"string\",\"length\":4}}}");
    free(j);
    bzon_almanac_free(a);

    a = from_json(ex3_json, sizeof ex3_json - 1);
    CHECK(a);
    j = to_json(a, true);
    CHECK_STR(j,
        "{\n"
        "  \"$schema\": \"https://patr1k.github.io/bzon/almanac/v0/schema.json\",\n"
        "  \"$id\": \"game/scene-v1\",\n"
        "  \"description\": \"Scene graph\",\n"
        "  \"$defs\": {\n"
        "    \"vec3\": {\n"
        "      \"type\": \"array\",\n"
        "      \"length\": 3,\n"
        "      \"items\": {\n"
        "        \"type\": \"f32\"\n"
        "      }\n"
        "    },\n"
        "    \"node\": {\n"
        "      \"type\": \"object\",\n"
        "      \"properties\": {\n"
        "        \"name\": {\n"
        "          \"type\": \"string\",\n"
        "          \"max_length\": 64,\n"
        "          \"required\": true\n"
        "        },\n"
        "        \"position\": {\n"
        "          \"$ref\": \"#/$defs/vec3\",\n"
        "          \"required\": true\n"
        "        },\n"
        "        \"mesh\": {\n"
        "          \"type\": \"string\",\n"
        "          \"nullable\": true\n"
        "        },\n"
        "        \"children\": {\n"
        "          \"type\": \"array\",\n"
        "          \"items\": {\n"
        "            \"$ref\": \"#/$defs/node\"\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "  },\n"
        "  \"$ref\": \"#/$defs/node\"\n"
        "}\n");
    free(j);

    /* Output is appended to what the buffer already holds. */
    bzon_buffer buf = { 0 };
    CHECK(bzon_buf_puts(&buf, "X"));
    CHECK_EQ(bzon_almanac_to_json(a, false, &buf), BZON_OK);
    CHECK(buf.data[0] == 'X' && buf.data[1] == '{');
    bzon_buffer_free(&buf);
    bzon_almanac_free(a);
}

/* ------------------------------------------------------------------------ */
/* Errors                                                                    */
/* ------------------------------------------------------------------------ */

typedef struct bad_case {
    const char *json;
    bzon_status status;
    const char *path;
    const char *needle;        /* substring of the message */
    const char *at;            /* err.offset must point at the first occurrence of this */
} bad_case;

static void test_invalid_almanacs(void) {
    static const bad_case cases[] = {
        { "[1]", BZON_E_ALMANAC, "", "must be a JSON object", "[" },
        { "{}", BZON_E_ALMANAC, "", "needs an `$id`", "{" },
        { "{\"$id\": 65536, \"type\": \"u8\"}", BZON_E_ALMANAC, "/$id", "0-65535", "65536" },
        { "{\"$id\": -1, \"type\": \"u8\"}", BZON_E_ALMANAC, "/$id", "0-65535", "-1" },
        { "{\"$id\": 1.0, \"type\": \"u8\"}", BZON_E_ALMANAC, "/$id", "0-65535", "1.0" },
        { "{\"$id\": true, \"type\": \"u8\"}", BZON_E_ALMANAC, "/$id", "0-65535", "true" },
        { "{\"$id\": \"a\\u0000b\", \"type\": \"u8\"}", BZON_E_ALMANAC, "/$id", "U+0000", "\"a" },
        { "{\"$id\": 1}", BZON_E_ALMANAC, "", "needs `type`, `enum` or `$ref`", "{" },
        { "{\"$id\": 1, \"type\": \"int\"}", BZON_E_ALMANAC, "/type", "unknown type \"int\"", "\"int\"" },
        { "{\"$id\": 1, \"type\": 3}", BZON_E_ALMANAC, "/type", "must be a string", "3" },
        { "{\"$id\": 1, \"type\": \"string\", \"enum\": [\"a\"]}", BZON_E_ALMANAC, "/type", "must be \"enum\"", "\"string\"" },
        { "{\"$id\": 1, \"type\": \"enum\"}", BZON_E_ALMANAC, "", "at least one value", "{" },
        { "{\"$id\": 1, \"enum\": []}", BZON_E_ALMANAC, "", "at least one value", "{" },
        { "{\"$id\": 1, \"enum\": [\"a\", 2]}", BZON_E_ALMANAC, "/enum/1", "must be a string", "2" },
        { "{\"$id\": 1, \"enum\": \"a\"}", BZON_E_ALMANAC, "/enum", "array of strings", "\"a\"" },
        { "{\"$id\": 1, \"enum\": [\"a\", \"b\", \"a\"]}", BZON_E_ALMANAC, "/enum/2", "duplicate enum value", "\"a\"]" },
        { "{\"$id\": 1, \"type\": \"u8\", \"type\": \"u16\"}", BZON_E_ALMANAC, "/type", "duplicate keyword", "\"u16\"" },
        { "{\"$id\": 1, \"type\": \"u8\", \"nullable\": 1}", BZON_E_ALMANAC, "/nullable", "true or false", "1}" },
        { "{\"$id\": 1, \"type\": \"u8\", \"length\": 2}", BZON_E_ALMANAC, "", "apply only to string, blob and array", "{" },
        { "{\"$id\": 1, \"type\": \"string\", \"length\": -1}", BZON_E_ALMANAC, "/length", "non-negative integer", "-1" },
        { "{\"$id\": 1, \"type\": \"string\", \"length\": 1.5}", BZON_E_ALMANAC, "/length", "non-negative integer", "1.5" },
        { "{\"$id\": 1, \"type\": \"string\", \"length\": 18446744073709551616}", BZON_E_ALMANAC, "/length", "2^64", "18446" },
        { "{\"$id\": 1, \"type\": \"string\", \"length\": 5, \"max_length\": 4}", BZON_E_ALMANAC, "", "less than `length`", "{" },
        { "{\"$id\": 1, \"type\": \"u8\", \"compress\": true}", BZON_E_ALMANAC, "", "`compress` applies only", "{" },
        { "{\"$id\": 1, \"type\": \"u8\", \"description\": 5}", BZON_E_ALMANAC, "/description", "must be a string", "5" },
        { "{\"$id\": 1, \"type\": \"array\"}", BZON_E_ALMANAC, "", "needs `items` or `prefixItems`", "{" },
        { "{\"$id\": 1, \"type\": \"array\", \"items\": false}", BZON_E_ALMANAC, "", "needs `items` or `prefixItems`", "{" },
        { "{\"$id\": 1, \"type\": \"array\", \"items\": true}", BZON_E_ALMANAC, "/items", "`items: true`", "true" },
        { "{\"$id\": 1, \"type\": \"array\", \"items\": 4}", BZON_E_ALMANAC, "/items", "must be an object", "4" },
        { "{\"$id\": 1, \"type\": \"array\", \"prefixItems\": {}}", BZON_E_ALMANAC, "/prefixItems", "array of schemas", "{}" },
        { "{\"$id\": 1, \"type\": \"array\", \"prefixItems\": [{\"type\": \"u8\"}, false]}",
          BZON_E_ALMANAC, "/prefixItems/1", "only `items` accepts false", "false" },
        { "{\"$id\": 1, \"type\": \"array\", \"prefixItems\": [{\"type\": \"u8\"}], \"length\": 2}",
          BZON_E_ALMANAC, "", "must equal the number of prefixItems", "{" },
        { "{\"$id\": 1, \"type\": \"object\", \"properties\": []}", BZON_E_ALMANAC, "/properties", "must be an object", "[]" },
        { "{\"$id\": 1, \"type\": \"object\", \"properties\": {\"a\": {\"type\": \"u8\"}, \"a\": {\"type\": \"u16\"}}}",
          BZON_E_ALMANAC, "/properties/a", "duplicate property name", "{\"type\": \"u16\"}" },
        { "{\"$id\": 1, \"type\": \"object\", \"properties\": {\"a\\u0000\": {\"type\": \"u8\"}}}",
          BZON_E_ALMANAC, "/properties/a", "U+0000", "{\"type\": \"u8\"}" },
        { "{\"$id\": 1, \"type\": \"object\", \"properties\": {\"p\": {\"type\": \"u8\", \"$defs\": {}}}}",
          BZON_E_ALMANAC, "/properties/p/$defs", "only allowed at the top level", "{}" },
        { "{\"$id\": 1, \"type\": \"object\", \"properties\": {\"p\": {\"type\": \"u8\", \"$id\": 2}}}",
          BZON_E_ALMANAC, "/properties/p/$id", "only allowed at the top level", "2}" },
        { "{\"$id\": 1, \"type\": \"object\", \"properties\": {\"p\": {\"$ref\": \"#/$defs/nope\"}}}",
          BZON_E_ALMANAC, "/properties/p", "does not match any entry", "{\"$ref\"" },
        { "{\"$id\": 1, \"$defs\": {\"x\": {\"type\": \"u8\"}}, \"$ref\": \"#/$defs/x\", \"type\": \"u16\"}",
          BZON_E_ALMANAC, "/type", "cannot be combined with `$ref`", "\"u16\"" },
        { "{\"$id\": 1, \"$ref\": \"#/defs/x\"}", BZON_E_ALMANAC, "/$ref", "#/$defs/<name>", "\"#" },
        { "{\"$id\": 1, \"$ref\": \"#/$defs/\"}", BZON_E_ALMANAC, "/$ref", "#/$defs/<name>", "\"#" },
        { "{\"$id\": 1, \"$ref\": \"#/$defs/a/b\"}", BZON_E_ALMANAC, "/$ref", "~1", "\"#" },
        { "{\"$id\": 1, \"$ref\": \"#/$defs/a~2\"}", BZON_E_ALMANAC, "/$ref", "invalid '~' escape", "\"#" },
        { "{\"$id\": 1, \"$ref\": 7}", BZON_E_ALMANAC, "/$ref", "must be a string", "7" },
        { "{\"$id\": 1, \"$defs\": [], \"type\": \"u8\"}", BZON_E_ALMANAC, "/$defs", "must be an object", "[]" },
        { "{\"$id\": 1, \"$defs\": {\"a\": {\"type\": \"u8\"}, \"a\": {\"type\": \"u16\"}}, \"type\": \"u8\"}",
          BZON_E_ALMANAC, "/$defs/a", "duplicate $defs name", "{\"type\": \"u16\"}" },
        { "{\"$id\": 1, \"$defs\": {\"a\": {\"$ref\": \"#/$defs/a\"}}, \"type\": \"u8\"}",
          BZON_E_ALMANAC, "/$defs/a", "loops without reaching a type", "{\"$ref\"" },
        { "{\"$id\": 1, \"$defs\": {\"a\": {\"type\": \"object\", \"properties\": {\"me\": {\"$ref\": \"#/$defs/a\", \"required\": true}}}},"
          " \"type\": \"u8\"}", BZON_E_ALMANAC, "/$defs/a", "could never end", "{\"type\": \"object\"" },
        { "{\"$id\": 1, \"type\": \"u8\",}", BZON_E_JSON, "", "line 1, column 25", "}" },
        { "{\"$id\": 1,\n \"type\":\n \"u9\"}", BZON_E_ALMANAC, "/type", "line 3, column 2: unknown type", "\"u9\"" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const bad_case *t = &cases[i];
        bzon_almanac *a = (bzon_almanac *)1;
        bzon_error err;
        bzon_status st = bzon_almanac_from_json(t->json, strlen(t->json), NULL, &a, &err);
        const char *at = strstr(t->json, t->at);
        uint64_t want_off = at ? (uint64_t)(at - t->json) : UINT64_MAX;
        bool ok = st == t->status && a == NULL && err.status == t->status && strcmp(err.path, t->path) == 0 &&
                  strstr(err.message, t->needle) != NULL && err.offset == want_off;
        if (!ok) {
            fprintf(stderr, "  case %zu: %s\n    expected %s at \"%s\" offset %llu containing \"%s\"\n"
                            "    got      %s at \"%s\" offset %llu: %s\n",
                    i, t->json, bzon_status_str(t->status), t->path, (unsigned long long)want_off, t->needle,
                    bzon_status_str(st), err.path, (unsigned long long)err.offset, err.message);
            if (st == BZON_OK) bzon_almanac_free(a);
        }
        CHECK(ok);
    }
}

static void test_lenient_parts(void) {
    /* Unknown keywords, `required` outside properties and nested $schema are ignored. */
    static const char json[] =
        "{\"$id\": 0, \"$schema\": \"whatever\", \"type\": \"array\", \"required\": true, \"minItems\": 1,"
        " \"items\": {\"type\": \"u8\", \"required\": false, \"$schema\": 5, \"maximum\": 9}}";
    bzon_almanac *a = from_json(json, sizeof json - 1);
    CHECK(a);
    CHECK_EQ(bzon_almanac_id(a), 0);
    bzon_almanac_free(a);
}

static void test_invalid_arguments(void) {
    bzon_almanac *a = NULL;
    CHECK_EQ(bzon_almanac_from_json("{}", 2, NULL, NULL, NULL), BZON_E_ARG);
    CHECK_EQ(bzon_almanac_from_json(NULL, 5, NULL, &a, NULL), BZON_E_ARG);
    CHECK_EQ(bzon_almanac_from_json(NULL, 0, NULL, &a, NULL), BZON_E_JSON);   /* empty input */
    bzon_allocator partial = { c_alloc, NULL, c_free, NULL };
    CHECK_EQ(bzon_almanac_from_json("{}", 2, &partial, &a, NULL), BZON_E_ARG);
    CHECK(a == NULL);

    a = from_json(ex1_json, sizeof ex1_json - 1);
    CHECK(a);
    bzon_buffer buf = { 0 };
    CHECK_EQ(bzon_almanac_to_json(NULL, false, &buf), BZON_E_ARG);
    CHECK_EQ(bzon_almanac_to_json(a, false, NULL), BZON_E_ARG);
    CHECK_EQ(bzon_almanac_save(a, NULL), BZON_E_ARG);
    CHECK_EQ(bzon_almanac_save(NULL, &buf), BZON_E_ARG);
    CHECK_EQ(bzon_almanac_to_desc(a, NULL, NULL), BZON_E_ARG);
    bzon_almanac_desc *d = (bzon_almanac_desc *)1;
    CHECK_EQ(bzon_almanac_to_desc(NULL, NULL, &d), BZON_E_ARG);
    CHECK(d == NULL);
    bzon_almanac_desc_free(NULL, NULL);
    CHECK_EQ(bzon_almanac_load(NULL, 0, 0, NULL, NULL, NULL), BZON_E_ARG);
    bzon_almanac_free(a);
    CHECK_EQ(bzon_almanac_load(NULL, 4, 0, NULL, &a, NULL), BZON_E_ARG);
    CHECK(a == NULL);
}

/* A C description with invalid UTF-8 is rejected, so to_json can always emit valid JSON. */
static void test_utf8_in_descriptions(void) {
    static const bzon_schema u8s = { .type = BZON_U8 };
    static const bzon_property props[] = { { "bad\xFFname", &u8s, false } };
    static const bzon_schema root = { .type = BZON_OBJECT, .properties = props, .property_count = 1 };
    bzon_almanac_desc d = { .id = 1, .root = &root };
    bzon_almanac *a = NULL;
    bzon_error err;
    CHECK_EQ(bzon_almanac_compile(&d, NULL, &a, &err), BZON_E_ALMANAC);
    CHECK(strstr(err.message, "UTF-8") != NULL);
    d.root = &u8s;
    d.id_string = "\xC0\x80";
    CHECK_EQ(bzon_almanac_compile(&d, NULL, &a, &err), BZON_E_ALMANAC);
    CHECK_STR(err.path, "/$id");
    d.id_string = NULL;
    d.description = "\xE2\x82";
    CHECK_EQ(bzon_almanac_compile(&d, NULL, &a, &err), BZON_E_ALMANAC);
    CHECK_STR(err.path, "/description");
}

/* ------------------------------------------------------------------------ */
/* to_desc                                                                   */
/* ------------------------------------------------------------------------ */

static void test_to_desc(void) {
    bzon_almanac *a = from_json(ex2_json, sizeof ex2_json - 1);
    CHECK(a);
    counting c = { 0, 0, -1 };
    bzon_allocator al = { c_alloc, c_realloc, c_free, &c };
    bzon_almanac_desc *d = NULL;
    CHECK_EQ(bzon_almanac_to_desc(a, &al, &d), BZON_OK);
    CHECK_EQ(d->id, 2);
    CHECK(d->id_string == NULL);
    CHECK_STR(d->description, "Student roster");
    CHECK(d->root->description == NULL);
    CHECK_EQ(d->root->type, BZON_ARRAY);
    CHECK_EQ(d->root->max_length, 60);
    const bzon_schema *item = d->root->items;
    CHECK_EQ(item->property_count, 6);
    CHECK_STR(item->properties[2].name, "dob");
    CHECK(item->properties[2].required);
    const bzon_schema *dob = item->properties[2].schema;
    CHECK_STR(dob->description, "[year, month, day]");
    CHECK(dob->prefix_count == 3 && dob->items == NULL && dob->prefix_items[0]->type == BZON_U16);
    CHECK_EQ(item->properties[3].schema->enum_count, 3);
    CHECK_STR(item->properties[3].schema->enum_values[2], "U");
    CHECK(item->properties[5].schema->nullable && !item->properties[5].required);
    bzon_almanac_free(a);                           /* the desc does not depend on it */
    CHECK_STR(item->properties[0].name, "firstName");
    bzon_almanac_desc_free(d, &al);
    CHECK_EQ(c.live, 0);
}

/* ------------------------------------------------------------------------ */
/* .bzal files                                                               */
/* ------------------------------------------------------------------------ */

static void put_le32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static void fix_crc(uint8_t *file, size_t size) {
    put_le32(file + 12, bzon_crc32(0, file + 32, size - 32));
}

static bzon_status load_status(const uint8_t *data, size_t size, uint32_t flags) {
    bzon_almanac *a = NULL;
    bzon_error err;
    bzon_status st = bzon_almanac_load(data, size, flags, NULL, &a, &err);
    if (st == BZON_OK) {
        /* Whatever loads must be usable. */
        char *j = to_json(a, false);
        if (!j) st = BZON_E_NOMEM;
        free(j);
        bzon_almanac_free(a);
    } else if (a != NULL || err.status != st || err.message[0] == '\0') {
        st = BZON_E_ARG;   /* report as a mismatch */
    }
    return st;
}

static void test_bzal_header(void) {
    bzon_almanac *a = from_json(ex3_json, sizeof ex3_json - 1);
    CHECK(a);
    bzon_buffer file = { 0 };
    CHECK_EQ(bzon_almanac_save(a, &file), BZON_OK);
    uint8_t *f = file.data;
    size_t n = file.size;
    CHECK(memcmp(f, "BZAL", 4) == 0);
    CHECK(f[4] == BZON_ALMANAC_LAYOUT_VERSION && f[5] == 0);
    CHECK(f[8] == 0x93 && f[9] == 0x6d);              /* almanac ID, little-endian */
    CHECK_EQ(load_status(f, n, 0), BZON_OK);

    uint8_t *copy = (uint8_t *)malloc(n + 8);
    CHECK(copy);
#define MUTATE(stmt, want) do {                                     \
        memcpy(copy, f, n);                                         \
        stmt;                                                       \
        CHECK_EQ(load_status(copy, n, 0), want);                    \
    } while (0)
    MUTATE(copy[0] = 'X', BZON_E_FORMAT);
    MUTATE(copy[4] ^= 0xFF, BZON_E_UNSUPPORTED);                   /* layout version */
    MUTATE(copy[6] = copy[6] == 1 ? 2 : 1, BZON_E_UNSUPPORTED);    /* other byte order */
    MUTATE(copy[6] = 7, BZON_E_FORMAT);
    MUTATE(copy[7] = 1, BZON_E_FORMAT);                            /* reserved */
    MUTATE(copy[30] = 1, BZON_E_FORMAT);                           /* reserved */
    MUTATE(copy[8] ^= 1, BZON_E_FORMAT);                           /* ID differs from block */
    MUTATE(copy[12] ^= 1, BZON_E_CHECKSUM);
    MUTATE(copy[40] ^= 1, BZON_E_CHECKSUM);                        /* block byte, stale CRC */
    MUTATE(copy[16] ^= 1, BZON_E_FORMAT);                          /* block size */

    /* TRUSTED skips the CRC. */
    memcpy(copy, f, n);
    copy[12] ^= 1;
    CHECK_EQ(load_status(copy, n, BZON_ALM_LOAD_TRUSTED), BZON_OK);

    /* Every truncation fails cleanly; so does trailing data. */
    for (size_t len = 0; len < n; len++) {
        bzon_status st = load_status(f, len, 0);
        CHECK(st == BZON_E_FORMAT);
    }
    memcpy(copy, f, n);
    copy[n] = 0;
    CHECK_EQ(load_status(copy, n + 1, 0), BZON_E_FORMAT);

    /* In-place loading needs alignment; unknown flags are rejected. */
    memcpy(copy + 1, f, n);
    CHECK_EQ(load_status(copy + 1, n, BZON_ALM_LOAD_IN_PLACE), BZON_E_ARG);
    CHECK_EQ(load_status(copy + 1, n, 0), BZON_OK);                /* copying is fine */
    CHECK_EQ(load_status(f, n, 1u << 7), BZON_E_ARG);
#undef MUTATE
    free(copy);
    bzon_buffer_free(&file);
    bzon_almanac_free(a);
}

/* Corrupt every byte of the block (with a valid CRC): loading must either fail with
 * BZON_E_FORMAT or produce a usable almanac. Run under ASan to catch bad reads. */
static void test_bzal_corruption(void) {
    const char *texts[] = { ex2_json, ex3_json, features_json };
    size_t lens[] = { sizeof ex2_json - 1, sizeof ex3_json - 1, sizeof features_json - 1 };
    static const uint8_t xors[] = { 0x01, 0x08, 0x80, 0xFF };
    for (size_t t = 0; t < 3; t++) {
        bzon_almanac *a = from_json(texts[t], lens[t]);
        CHECK(a);
        bzon_buffer file = { 0 };
        CHECK_EQ(bzon_almanac_save(a, &file), BZON_OK);
        uint8_t *copy = (uint8_t *)malloc(file.size);
        CHECK(copy);
        size_t accepted = 0, rejected = 0;
        for (size_t i = 32; i < file.size; i++) {
            for (size_t x = 0; x < sizeof xors; x++) {
                memcpy(copy, file.data, file.size);
                copy[i] ^= xors[x];
                fix_crc(copy, file.size);
                bzon_status st = load_status(copy, file.size, 0);
                if (st == BZON_OK) accepted++;
                else if (st == BZON_E_FORMAT) rejected++;
                else {
                    fprintf(stderr, "  byte %zu ^ %02x: unexpected %s\n", i, xors[x], bzon_status_str(st));
                    CHECK(0);
                }
            }
        }
        /* Some flips are legitimate edits (a max_length hint, a description character). */
        CHECK(rejected > accepted);
        free(copy);
        bzon_buffer_free(&file);
        bzon_almanac_free(a);
    }
}

/* ------------------------------------------------------------------------ */
/* Out of memory                                                             */
/* ------------------------------------------------------------------------ */

static void test_out_of_memory(void) {
    bzon_almanac *ref = from_json(features_json, sizeof features_json - 1);
    CHECK(ref);
    bzon_buffer file = { 0 };
    CHECK_EQ(bzon_almanac_save(ref, &file), BZON_OK);

    for (int op = 0; op < 4; op++) {
        for (long n = 0;; n++) {
            counting c = { 0, 0, n };
            bzon_allocator al = { c_alloc, c_realloc, c_free, &c };
            bzon_status st;
            if (op == 0) {
                bzon_almanac *a = NULL;
                st = bzon_almanac_from_json(features_json, sizeof features_json - 1, &al, &a, NULL);
                if (st == BZON_OK) { CHECK(same_block(a, ref)); bzon_almanac_free(a); }
            } else if (op == 1) {
                bzon_buffer buf = { 0 };
                buf.alloc = &al;
                st = bzon_almanac_to_json(ref, true, &buf);
                CHECK(st == BZON_OK || buf.size == 0);
                bzon_buffer_free(&buf);
            } else if (op == 2) {
                bzon_almanac_desc *d = NULL;
                st = bzon_almanac_to_desc(ref, &al, &d);
                bzon_almanac_desc_free(d, &al);
            } else {
                bzon_almanac *a = NULL;
                st = bzon_almanac_load(file.data, file.size, 0, &al, &a, NULL);
                bzon_almanac_free(a);
            }
            CHECK_EQ(c.live, 0);
            if (st == BZON_OK && n >= c.calls) break;   /* no allocation was failed */
            CHECK(st == BZON_OK || st == BZON_E_NOMEM);
            CHECK(n < 100000);
        }
    }
    bzon_buffer_free(&file);
    bzon_almanac_free(ref);
}

/* ---- Byte order --------------------------------------------------------------- */

typedef struct cover {
    uint32_t *start;      /* per byte: 1 + offset of the field that covers it, 0 = none */
    uint8_t  *width;      /* per field start: its integer width (1 = bytes) */
    size_t    size;
    int       bad;
} cover;

static void cover_field(void *ctx, uint32_t off, uint32_t len, unsigned width) {
    cover *c = (cover *)ctx;
    if ((uint64_t)off + len > c->size || len == 0 || (width > 1 && (len != width || off % width))) {
        c->bad = 1;
        return;
    }
    for (uint32_t i = 0; i < len; i++) {
        if (c->start[off + i] && c->start[off + i] != off + 1) c->bad = 1;   /* overlaps another field */
        c->start[off + i] = off + 1;
    }
    c->width[off] = (uint8_t)width;
}

static void check_coverage(const char *text, size_t len) {
    bzon_almanac *a = from_json(text, len);
    CHECK(a);
    size_t n = a->block_size;
    cover c = { (uint32_t *)calloc(n, sizeof(uint32_t)), (uint8_t *)calloc(n, 1), n, 0 };
    CHECK(c.start && c.width);
    bzal_block_fields(a->block, cover_field, &c);
    CHECK(!c.bad);
    for (size_t i = 0; i < n; i++)
        if (!c.start[i]) CHECK_EQ(a->block[i], 0);   /* only zero padding is left over */

    /* The two byte orders differ exactly by reversing each integer field. */
    bzon_buffer le = { 0 }, be = { 0 };
    CHECK_EQ(bzal_save(a, false, &le), BZON_OK);
    CHECK_EQ(bzal_save(a, true, &be), BZON_OK);
    CHECK_EQ(le.size, be.size);
    CHECK_EQ(le.data[6], 1);
    CHECK_EQ(be.data[6], 2);
    CHECK(memcmp(le.data + 32, a->block, n) == 0);          /* this test runs little-endian */
    const uint8_t *lb = le.data + 32, *bb = be.data + 32;
    for (size_t i = 0; i < n; i++) {
        unsigned w = c.start[i] == i + 1 ? c.width[i] : 0;
        if (w > 1) {
            for (unsigned k = 0; k < w; k++) CHECK_EQ(bb[i + k], lb[i + w - 1 - k]);
            i += w - 1;
        } else if (!c.start[i] || c.width[c.start[i] - 1] == 1) {
            CHECK_EQ(bb[i], lb[i]);
        }
    }
    CHECK_EQ(bb[0], 0);   /* the block size field is big-endian: its high byte is first */
    /* Our own loader refuses the other byte order. */
    bzon_almanac *x = NULL;
    bzon_error e;
    CHECK_EQ(bzon_almanac_load(be.data, be.size, 0, NULL, &x, &e), BZON_E_UNSUPPORTED);
    CHECK_EQ(bzon_almanac_load(le.data, le.size, 0, NULL, &x, &e), BZON_OK);
    bzon_almanac_free(x);
    bzon_buffer_free(&le);
    bzon_buffer_free(&be);
    free(c.start);
    free(c.width);
    bzon_almanac_free(a);
}

static void test_byte_order(void) {
    check_coverage(ex1_json, sizeof ex1_json - 1);
    check_coverage(ex2_json, sizeof ex2_json - 1);
    check_coverage(ex3_json, sizeof ex3_json - 1);
    check_coverage(features_json, sizeof features_json - 1);
    const char *names[] = { "samples/employees.almanac.json", "samples/bios.almanac.json",
                            "tests/data/atlas.almanac.json", "tests/data/registry.almanac.json" };
    for (int k = 0; k < 4; k++) {
        size_t n;
        char *t = read_file(names[k], &n);
        CHECK(t);
        check_coverage(t, n);
        free(t);
    }
}

/* SPEC §4.8: the vectors, what changes the fingerprint and what does not. The vectors
 * were also computed by an implementation written from the specification alone. */
static uint32_t fp_of(const char *json) {
    bzon_almanac *a = from_json(json, strlen(json));
    uint32_t fp = a ? bzon_almanac_fingerprint(a) : 0;
    bzon_almanac_free(a);
    return fp;
}

static void test_fingerprint(void) {
    CHECK_EQ(fp_of(ex1_json), 0xadbf41fcu);
    CHECK_EQ(fp_of(ex2_json), 0xbb4362deu);
    CHECK_EQ(fp_of(ex3_json), 0x9feb1d32u);
#define FP(id, extra, props) "{\"$id\": " id ", " extra "\"$defs\": {\"d\": {\"type\": \"u8\"}, \"e\": {\"type\": \"s8\"}}," \
                             " \"type\": \"object\", \"properties\": {" props "}}"
#define BASE "\"a\": {\"type\": \"string\"}, \"b\": {\"enum\": [\"x\", \"y\"]}, \"c\": {\"$ref\": \"#/$defs/d\"}"
#define REST ", \"b\": {\"enum\": [\"x\", \"y\"]}, \"c\": {\"$ref\": \"#/$defs/d\"}"
    const uint32_t base = fp_of(FP("1", "", BASE));
    const char *const same[] = {
        FP("\"other\"", "\"description\": \"text\", ", BASE),
        FP("1", "", "\"a\": {\"type\": \"string\", \"required\": true, \"max_length\": 9, \"description\": \"t\"}" REST),
    };
    const char *const differ[] = {
        FP("1", "", "\"z\": {\"type\": \"string\"}" REST),
        FP("1", "", "\"a\": {\"type\": \"blob\"}" REST),
        FP("1", "", "\"a\": {\"type\": \"string\", \"nullable\": true}" REST),
        FP("1", "", "\"a\": {\"type\": \"string\", \"compress\": true}" REST),
        FP("1", "", "\"a\": {\"type\": \"string\", \"length\": 0}" REST),
        FP("1", "", "\"a\": {\"type\": \"string\", \"length\": 1}" REST),
        FP("1", "", "\"a\": {\"type\": \"array\", \"items\": {\"type\": \"string\"}}" REST),
        FP("1", "", "\"a\": {\"type\": \"array\", \"prefixItems\": [{\"type\": \"string\"}]}" REST),
        FP("1", "", "\"a\": {\"type\": \"string\"}, \"b\": {\"enum\": [\"y\", \"x\"]}, \"c\": {\"$ref\": \"#/$defs/d\"}"),
        FP("1", "", "\"a\": {\"type\": \"string\"}, \"b\": {\"enum\": [\"x\", \"y\"]}, \"c\": {\"$ref\": \"#/$defs/e\"}"),
        FP("1", "", "\"a\": {\"type\": \"string\"}, \"b\": {\"enum\": [\"x\", \"y\"]}"),
    };
#undef FP
#undef BASE
#undef REST
    CHECK(base != 0);
    for (size_t i = 0; i < sizeof same / sizeof *same; i++) CHECK_EQ(fp_of(same[i]), base);
    const size_t n = sizeof differ / sizeof *differ;
    uint32_t seen[16];
    for (size_t i = 0; i < n; i++) {
        seen[i] = fp_of(differ[i]);
        CHECK(seen[i] != 0 && seen[i] != base);
        for (size_t k = 0; k < i; k++) CHECK(seen[k] != seen[i]);
    }
}

int main(void) {
    RUN(test_spec_examples);
    RUN(test_json_matches_c_description);
    RUN(test_features);
    RUN(test_fingerprint);
    RUN(test_round_trips);
    RUN(test_samples);
    RUN(test_canonical_output);
    RUN(test_invalid_almanacs);
    RUN(test_lenient_parts);
    RUN(test_invalid_arguments);
    RUN(test_utf8_in_descriptions);
    RUN(test_to_desc);
    RUN(test_bzal_header);
    RUN(test_bzal_corruption);
    RUN(test_out_of_memory);
    RUN(test_byte_order);
    return TEST_EXIT();
}
