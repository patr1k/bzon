/* Milestone 1: almanac compilation, key identifiers, fixed sizes, $ref, error handling. */
#include "almanac.h"
#include "test.h"

#include <stdlib.h>

/* ------------------------------------------------------------------------ */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------ */

static bzon_almanac *compile_ok(const bzon_almanac_desc *d) {
    bzon_almanac *a = NULL;
    bzon_error err;
    bzon_status st = bzon_almanac_compile(d, NULL, &a, &err);
    if (st != BZON_OK)
        fprintf(stderr, "  compile failed: %s: %s (at \"%s\")\n", bzon_status_str(st), err.message, err.path);
    return a;
}

/* Compile expecting failure; checks status, path, and that the message contains `needle`. */
static int expect_fail(const bzon_almanac_desc *d, bzon_status want, const char *path, const char *needle) {
    bzon_almanac *a = (bzon_almanac *)1;
    bzon_error err;
    bzon_status st = bzon_almanac_compile(d, NULL, &a, &err);
    int ok = st == want && a == NULL && err.status == want && strcmp(err.path, path) == 0 &&
             strstr(err.message, needle) != NULL;
    if (!ok) {
        fprintf(stderr, "  expected %s at \"%s\" containing \"%s\"\n  got      %s at \"%s\": %s\n",
                bzon_status_str(want), path, needle, bzon_status_str(st), err.path, err.message);
        if (st == BZON_OK) bzon_almanac_free(a);
    }
    return ok;
}

static const bzal_node *root_node(const bzon_almanac *a) {
    return bzal_node_at(a, bzal_header(a)->root);
}

/* Property `name` of object node `obj` (following refs); NULL if absent. */
static const bzal_prop *prop(const bzon_almanac *a, const bzal_node *obj, const char *name) {
    long i = bzal_find_prop(a, obj, name, strlen(name));
    return i < 0 ? NULL : &bzal_props(a, bzal_resolve(a, obj))[i];
}

static const bzal_node *prop_node(const bzon_almanac *a, const bzal_node *obj, const char *name) {
    const bzal_prop *p = prop(a, obj, name);
    return p ? bzal_node_at(a, p->node) : NULL;
}

static unsigned prop_id(const bzon_almanac *a, const bzal_node *obj, const char *name) {
    const bzal_prop *p = prop(a, obj, name);
    return p ? p->id : 0;
}

/* ------------------------------------------------------------------------ */
/* SPEC §4.7 Example 1: Address                                              */
/* ------------------------------------------------------------------------ */

static const char *const ex1_states[] = { "CO", "WY", "UT", "NM", "TX" };
static const bzon_schema ex1_street  = { .type = BZON_STRING, .max_length = 100 };
static const bzon_schema ex1_city    = { .type = BZON_STRING, .max_length = 100 };
static const bzon_schema ex1_state   = { .type = BZON_ENUM, .enum_values = ex1_states, .enum_count = 5 };
static const bzon_schema ex1_zip     = { .type = BZON_STRING, .has_length = true, .length = 5 };
static const bzon_schema ex1_zip_ext = { .type = BZON_STRING, .has_length = true, .length = 4 };
static const bzon_property ex1_props[] = {
    { "streetAddress", &ex1_street,  true },
    { "city",          &ex1_city,    true },
    { "state",         &ex1_state,   true },
    { "zip",           &ex1_zip,     true },
    { "zip_ext",       &ex1_zip_ext, false },
};
static const bzon_schema ex1_root = { .type = BZON_OBJECT, .properties = ex1_props, .property_count = 5 };
static const bzon_almanac_desc ex1 = { .id = 1, .description = "Address", .root = &ex1_root };

static void test_example1_address(void) {
    bzon_almanac *a = compile_ok(&ex1);
    CHECK(a);
    const bzal_node *r = root_node(a);
    CHECK_EQ(bzon_almanac_id(a), 1);
    CHECK_EQ(bzon_almanac_id_width(a), 1);
    CHECK_EQ(bzon_almanac_key_count(a), 5);
    CHECK_EQ(prop_id(a, r, "streetAddress"), 1);
    CHECK_EQ(prop_id(a, r, "city"), 2);
    CHECK_EQ(prop_id(a, r, "state"), 3);
    CHECK_EQ(prop_id(a, r, "zip"), 4);
    CHECK_EQ(prop_id(a, r, "zip_ext"), 5);
    CHECK(prop(a, r, "zip")->required);
    CHECK(!prop(a, r, "zip_ext")->required);
    CHECK(prop(a, r, "nope") == NULL);

    CHECK(!bzal_is_fixed(r));                                   /* objects never are */
    CHECK(!bzal_is_fixed(prop_node(a, r, "streetAddress")));
    CHECK(bzal_is_fixed(prop_node(a, r, "state")));
    CHECK_EQ(prop_node(a, r, "state")->size, 1);
    CHECK(bzal_is_fixed(prop_node(a, r, "zip")));
    CHECK_EQ(prop_node(a, r, "zip")->size, 5);
    CHECK_EQ(prop_node(a, r, "zip_ext")->size, 4);
    CHECK_EQ(prop_node(a, r, "streetAddress")->max_length, 100);

    const bzal_node *st = prop_node(a, r, "state");
    CHECK_EQ(bzal_find_enum(a, st, "CO", 2), 0);
    CHECK_EQ(bzal_find_enum(a, st, "TX", 2), 4);
    CHECK_EQ(bzal_find_enum(a, st, "CA", 2), -1);

    /* The global key table maps ids back to declaring object and property. */
    const bzal_key *k = &bzal_keys(a)[4];
    CHECK_EQ(k->object, bzal_header(a)->root);
    CHECK_STR(bzal_str(a, ((const bzal_prop *)(const void *)(a->block + k->prop))->name), "zip");

    CHECK_STR(bzal_str(a, bzal_header(a)->description), "Address");
    bzon_almanac_free(a);
}

/* ------------------------------------------------------------------------ */
/* SPEC §4.7 Example 2: Student roster                                       */
/* ------------------------------------------------------------------------ */

static const bzon_schema ex2_name = { .type = BZON_STRING, .max_length = 30 };
static const bzon_schema ex2_u16 = { .type = BZON_U16 };
static const bzon_schema ex2_u8 = { .type = BZON_U8 };
static const bzon_schema *const ex2_dob_items[] = { &ex2_u16, &ex2_u8, &ex2_u8 };
static const bzon_schema ex2_dob = { .type = BZON_ARRAY, .prefix_items = ex2_dob_items, .prefix_count = 3 };
static const char *const ex2_genders[] = { "M", "F", "U" };
static const bzon_schema ex2_gender = { .type = BZON_ENUM, .enum_values = ex2_genders, .enum_count = 3 };
static const bzon_schema ex2_f32 = { .type = BZON_F32 };
static const bzon_property ex2_gpa_props[] = { { "weighted", &ex2_f32, false }, { "unweighted", &ex2_f32, false } };
static const bzon_schema ex2_gpa = { .type = BZON_OBJECT, .properties = ex2_gpa_props, .property_count = 2 };
static const bzon_schema ex2_photo = { .type = BZON_BLOB, .max_length = 1000000, .nullable = true };
static const bzon_property ex2_student_props[] = {
    { "firstName", &ex2_name,   true },
    { "lastName",  &ex2_name,   true },
    { "dob",       &ex2_dob,    true },
    { "gender",    &ex2_gender, true },
    { "gpa",       &ex2_gpa,    false },
    { "photo",     &ex2_photo,  false },
};
static const bzon_schema ex2_student = { .type = BZON_OBJECT, .properties = ex2_student_props, .property_count = 6 };
static const bzon_schema ex2_root = { .type = BZON_ARRAY, .max_length = 60, .items = &ex2_student };
static const bzon_almanac_desc ex2 = { .id = 2, .description = "Student roster", .root = &ex2_root };

static void test_example2_roster(void) {
    bzon_almanac *a = compile_ok(&ex2);
    CHECK(a);
    const bzal_node *r = root_node(a);
    const bzal_node *student = bzal_node_at(a, r->items);
    CHECK_EQ(bzon_almanac_key_count(a), 8);
    CHECK_EQ(prop_id(a, student, "firstName"), 1);
    CHECK_EQ(prop_id(a, student, "lastName"), 2);
    CHECK_EQ(prop_id(a, student, "dob"), 3);
    CHECK_EQ(prop_id(a, student, "gender"), 4);
    CHECK_EQ(prop_id(a, student, "gpa"), 5);
    CHECK_EQ(prop_id(a, prop_node(a, student, "gpa"), "weighted"), 6);
    CHECK_EQ(prop_id(a, prop_node(a, student, "gpa"), "unweighted"), 7);
    CHECK_EQ(prop_id(a, student, "photo"), 8);

    /* dob is a 4-byte packed tuple (SPEC §4.7). */
    const bzal_node *dob = prop_node(a, student, "dob");
    CHECK(bzal_is_fixed(dob));
    CHECK_EQ(dob->size, 4);
    CHECK(dob->flags & BZAL_F_PACKED);
    CHECK_EQ(dob->items, 0);                                     /* items: false */

    /* The roster itself: variable count, elements are objects -> not packed. */
    CHECK(!bzal_is_fixed(r));
    CHECK(!(r->flags & BZAL_F_PACKED));
    CHECK_EQ(r->max_length, 60);

    const bzal_node *photo = prop_node(a, student, "photo");
    CHECK(bzal_is_nullable(photo));
    CHECK(!bzal_is_fixed(photo));

    /* firstName and lastName share one C schema but get separate nodes. */
    CHECK(prop(a, student, "firstName")->node != prop(a, student, "lastName")->node);
    bzon_almanac_free(a);
}

/* ------------------------------------------------------------------------ */
/* SPEC §4.7 Example 3: recursive scene graph                                */
/* ------------------------------------------------------------------------ */

static const bzon_schema ex3_f32 = { .type = BZON_F32 };
static const bzon_schema ex3_vec3 = { .type = BZON_ARRAY, .items = &ex3_f32, .has_length = true, .length = 3 };
static const bzon_schema ex3_name = { .type = BZON_STRING, .max_length = 64 };
static const bzon_schema ex3_pos = { .type = BZON_REF, .ref = "vec3" };
static const bzon_schema ex3_mesh = { .type = BZON_STRING, .nullable = true };
static const bzon_schema ex3_node_ref = { .type = BZON_REF, .ref = "node" };
static const bzon_schema ex3_children = { .type = BZON_ARRAY, .items = &ex3_node_ref };
static const bzon_property ex3_node_props[] = {
    { "name",     &ex3_name,     true },
    { "position", &ex3_pos,      true },
    { "mesh",     &ex3_mesh,     false },
    { "children", &ex3_children, false },
};
static const bzon_schema ex3_node = { .type = BZON_OBJECT, .properties = ex3_node_props, .property_count = 4 };
static const bzon_def ex3_defs[] = { { "vec3", &ex3_vec3 }, { "node", &ex3_node } };
static const bzon_schema ex3_root = { .type = BZON_REF, .ref = "node" };
static const bzon_almanac_desc ex3 = {
    .id_string = "game/scene-v1", .description = "Scene graph",
    .root = &ex3_root, .defs = ex3_defs, .def_count = 2
};

static void test_example3_scene(void) {
    bzon_almanac *a = compile_ok(&ex3);
    CHECK(a);
    CHECK_EQ(bzon_almanac_id(a), 0x6d93);
    CHECK_EQ(bzon_almanac_key_count(a), 4);

    const bzal_node *r = root_node(a);
    CHECK_EQ(r->type, BZON_REF);
    const bzal_node *node = bzal_find_def(a, "node", 4);
    CHECK(node);
    CHECK(bzal_resolve(a, r) == node);

    /* Lookups through the root $ref land on the def's properties. */
    CHECK_EQ(prop_id(a, r, "name"), 1);
    CHECK_EQ(prop_id(a, r, "position"), 2);
    CHECK_EQ(prop_id(a, r, "mesh"), 3);
    CHECK_EQ(prop_id(a, r, "children"), 4);

    const bzal_node *vec3 = bzal_find_def(a, "vec3", 4);
    CHECK(bzal_is_fixed(vec3));
    CHECK_EQ(vec3->size, 12);
    CHECK(vec3->flags & BZAL_F_PACKED);

    const bzal_node *pos = prop_node(a, node, "position");
    CHECK(bzal_is_fixed(pos));
    CHECK_EQ(pos->size, 12);

    CHECK(bzal_is_nullable(prop_node(a, node, "mesh")));
    const bzal_node *children = prop_node(a, node, "children");
    CHECK(!bzal_is_fixed(children));
    CHECK(!(children->flags & BZAL_F_PACKED));
    CHECK(bzal_resolve(a, bzal_node_at(a, children->items)) == node);
    CHECK(bzal_find_def(a, "nope", 4) == NULL);
    bzon_almanac_free(a);
}

/* ------------------------------------------------------------------------ */
/* IDs, sizes and other rules                                                */
/* ------------------------------------------------------------------------ */

static void test_fnv_vectors(void) {
    CHECK_EQ(bzon_almanac_id_from_string("", 0), 0x1cd9);
    CHECK_EQ(bzon_almanac_id_from_string("Address", 7), 0x10f6);
    CHECK_EQ(bzon_almanac_id_from_string("game/scene-v1", 13), 0x6d93);
}

static void test_scalar_root(void) {
    static const bzon_schema root = { .type = BZON_U32 };
    static const bzon_almanac_desc d = { .id = 7, .root = &root };
    bzon_almanac *a = compile_ok(&d);
    CHECK(a);
    CHECK(bzal_is_fixed(root_node(a)));
    CHECK_EQ(root_node(a)->size, 4);
    CHECK_EQ(bzon_almanac_key_count(a), 0);
    CHECK_EQ(bzon_almanac_id_width(a), 1);
    bzon_almanac_free(a);
}

static void test_shared_schema_gets_separate_ids(void) {
    static const bzon_schema u8 = { .type = BZON_U8 };
    static const bzon_property inner_props[] = { { "x", &u8, false } };
    static const bzon_schema inner = { .type = BZON_OBJECT, .properties = inner_props, .property_count = 1 };
    static const bzon_property props[] = { { "a", &inner, false }, { "b", &inner, false } };
    static const bzon_schema root = { .type = BZON_OBJECT, .properties = props, .property_count = 2 };
    static const bzon_almanac_desc d = { .root = &root };
    bzon_almanac *a = compile_ok(&d);
    CHECK(a);
    const bzal_node *r = root_node(a);
    CHECK_EQ(prop_id(a, r, "a"), 1);
    CHECK_EQ(prop_id(a, prop_node(a, r, "a"), "x"), 2);
    CHECK_EQ(prop_id(a, r, "b"), 3);
    CHECK_EQ(prop_id(a, prop_node(a, r, "b"), "x"), 4);
    bzon_almanac_free(a);
}

static void test_enum_index_width(void) {
    static char names[65537][8];
    static const char *ptrs[65537];
    for (int i = 0; i < 65537; i++) {
        snprintf(names[i], sizeof names[i], "v%d", i);
        ptrs[i] = names[i];
    }
    bzon_schema en = { .type = BZON_ENUM, .enum_values = ptrs };
    bzon_almanac_desc d = { .root = &en };
    size_t counts[] = { 1, 256, 257, 65536 };
    uint64_t sizes[] = { 1, 1, 2, 2 };
    for (int i = 0; i < 4; i++) {
        en.enum_count = counts[i];
        bzon_almanac *a = compile_ok(&d);
        CHECK(a);
        CHECK_EQ(root_node(a)->size, sizes[i]);
        CHECK_EQ(bzal_find_enum(a, root_node(a), names[counts[i] - 1], strlen(names[counts[i] - 1])),
                 counts[i] - 1);
        bzon_almanac_free(a);
    }
    en.enum_count = 65537;
    CHECK(expect_fail(&d, BZON_E_ALMANAC, "", "limit 65536"));
}

/* Object with n u8 properties named k0..k{n-1}. */
static void test_identifier_width_and_key_limit(void) {
    static char names[65536][8];
    static bzon_property props[65536];
    static const bzon_schema u8 = { .type = BZON_U8 };
    for (int i = 0; i < 65536; i++) {
        snprintf(names[i], sizeof names[i], "k%d", i);
        props[i] = (bzon_property){ names[i], &u8, false };
    }
    bzon_schema root = { .type = BZON_OBJECT, .properties = props };
    bzon_almanac_desc d = { .root = &root };
    size_t counts[] = { 255, 256, 65535 };
    unsigned widths[] = { 1, 2, 2 };
    for (int i = 0; i < 3; i++) {
        root.property_count = counts[i];
        bzon_almanac *a = compile_ok(&d);
        CHECK(a);
        CHECK_EQ(bzon_almanac_id_width(a), widths[i]);
        CHECK_EQ(bzon_almanac_key_count(a), counts[i]);
        CHECK_EQ(prop_id(a, root_node(a), names[counts[i] - 1]), counts[i]);
        bzon_almanac_free(a);
    }
    root.property_count = 65536;
    CHECK(expect_fail(&d, BZON_E_ALMANAC, "", "too many key identifiers"));
}

static void test_array_layouts(void) {
    static const bzon_schema u8 = { .type = BZON_U8 };
    static const bzon_schema u16 = { .type = BZON_U16 };
    static const bzon_schema str = { .type = BZON_STRING };
    static const bzon_schema nu8 = { .type = BZON_U8, .nullable = true };
    static const bzon_schema *const pre_fixed[] = { &u8, &u8 };
    static const bzon_schema *const pre_var[] = { &u16, &str };
    /* [u8, u8, u16...]: variable count, packed, not fixed */
    static const bzon_schema a1 = { .type = BZON_ARRAY, .prefix_items = pre_fixed, .prefix_count = 2, .items = &u16 };
    /* [u8, u8] + 3 x u16 with length 5: fixed, 2 + 6 = 8 bytes */
    static const bzon_schema a2 = { .type = BZON_ARRAY, .prefix_items = pre_fixed, .prefix_count = 2,
                                    .items = &u16, .has_length = true, .length = 5 };
    /* [u16, string]: count fixed, not packed */
    static const bzon_schema a3 = { .type = BZON_ARRAY, .prefix_items = pre_var, .prefix_count = 2 };
    /* nullable elements are never fixed */
    static const bzon_schema a4 = { .type = BZON_ARRAY, .items = &nu8, .has_length = true, .length = 4 };
    /* huge but fine; overflow is caught below */
    static const bzon_schema a5 = { .type = BZON_ARRAY, .items = &u16, .has_length = true,
                                    .length = 1000000000000ull };
    static const bzon_property props[] = {
        { "a1", &a1, false }, { "a2", &a2, false }, { "a3", &a3, false }, { "a4", &a4, false }, { "a5", &a5, false },
    };
    static const bzon_schema root = { .type = BZON_OBJECT, .properties = props, .property_count = 5 };
    static const bzon_almanac_desc d = { .root = &root };
    bzon_almanac *a = compile_ok(&d);
    CHECK(a);
    const bzal_node *r = root_node(a), *n;
    n = prop_node(a, r, "a1"); CHECK(!bzal_is_fixed(n)); CHECK(n->flags & BZAL_F_PACKED);
    n = prop_node(a, r, "a2"); CHECK(bzal_is_fixed(n)); CHECK_EQ(n->size, 8); CHECK(n->flags & BZAL_F_PACKED);
    n = prop_node(a, r, "a3"); CHECK(!bzal_is_fixed(n)); CHECK(!(n->flags & BZAL_F_PACKED));
    n = prop_node(a, r, "a4"); CHECK(!bzal_is_fixed(n)); CHECK(!(n->flags & BZAL_F_PACKED));
    n = prop_node(a, r, "a5"); CHECK(bzal_is_fixed(n)); CHECK_EQ(n->size, 2000000000000ull);
    bzon_almanac_free(a);

    static const bzon_schema u64 = { .type = BZON_U64 };
    static const bzon_schema big = { .type = BZON_ARRAY, .items = &u64, .has_length = true, .length = UINT64_MAX / 4 };
    static const bzon_almanac_desc dbig = { .root = &big };
    CHECK(expect_fail(&dbig, BZON_E_ALMANAC, "", "overflows"));
}

static void test_ref_nullability(void) {
    /* $defs: a = nullable $ref b; b = u32. A property referring to `a` is nullable,
     * so not fixed, but its non-null size is still 4. */
    static const bzon_schema a_def = { .type = BZON_REF, .ref = "b", .nullable = true };
    static const bzon_schema b_def = { .type = BZON_U32 };
    static const bzon_def defs[] = { { "a", &a_def }, { "b", &b_def } };
    static const bzon_schema use_a = { .type = BZON_REF, .ref = "a" };
    static const bzon_schema use_b = { .type = BZON_REF, .ref = "b" };
    static const bzon_property props[] = { { "x", &use_a, true }, { "y", &use_b, true } };
    static const bzon_schema root = { .type = BZON_OBJECT, .properties = props, .property_count = 2 };
    static const bzon_almanac_desc d = { .root = &root, .defs = defs, .def_count = 2 };
    bzon_almanac *a = compile_ok(&d);
    CHECK(a);
    const bzal_node *x = prop_node(a, root_node(a), "x"), *y = prop_node(a, root_node(a), "y");
    CHECK(bzal_is_nullable(x));
    CHECK(!bzal_is_fixed(x));
    CHECK(x->flags & BZAL_F_INNER_FIXED);
    CHECK_EQ(x->size, 4);
    CHECK(bzal_resolve(a, x) == bzal_find_def(a, "b", 1));   /* chain resolved to the final target */
    CHECK(bzal_is_fixed(y));
    bzon_almanac_free(a);
}

/* Recursion that can end is fine; recursion that can't is rejected (SPEC §4.4). */
static void test_recursion(void) {
    static const bzon_schema self = { .type = BZON_REF, .ref = "t" };
    static const bzon_schema self_nullable = { .type = BZON_REF, .ref = "t", .nullable = true };
    static const bzon_schema list = { .type = BZON_ARRAY, .items = &self };
    static const bzon_schema pair = { .type = BZON_ARRAY, .items = &self, .has_length = true, .length = 2 };
    static const bzon_schema pair_nullable = { .type = BZON_ARRAY, .items = &self_nullable, .has_length = true, .length = 2 };

    struct { const bzon_schema *schema; bool required; int ok; } cases[] = {
        { &self,          false, 1 },   /* optional property */
        { &self_nullable, true,  1 },   /* nullable property */
        { &list,          true,  1 },   /* variable-length array */
        { &pair_nullable, true,  1 },   /* fixed count, nullable elements */
        { &self,          true,  0 },   /* required, non-nullable: infinite */
        { &pair,          true,  0 },   /* fixed-count array of itself: infinite */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        bzon_property props[] = { { "child", cases[i].schema, cases[i].required } };
        bzon_schema t = { .type = BZON_OBJECT, .properties = props, .property_count = 1 };
        bzon_def defs[] = { { "t", &t } };
        bzon_schema root = { .type = BZON_REF, .ref = "t" };
        bzon_almanac_desc d = { .root = &root, .defs = defs, .def_count = 1 };
        if (cases[i].ok) {
            bzon_almanac *a = compile_ok(&d);
            CHECK(a);
            bzon_almanac_free(a);
        } else {
            CHECK(expect_fail(&d, BZON_E_ALMANAC, "/$defs/t", "could never end"));
        }
    }

    /* A fixed-count array that directly contains itself. */
    static const bzon_schema arr = { .type = BZON_ARRAY, .items = &self, .has_length = true, .length = 1 };
    static const bzon_def arr_defs[] = { { "t", &arr } };
    static const bzon_almanac_desc d2 = { .root = &self, .defs = arr_defs, .def_count = 1 };
    CHECK(expect_fail(&d2, BZON_E_ALMANAC, "/$defs/t", "could never end"));

    /* $ref chain with no type at all. */
    static const bzon_schema to_a = { .type = BZON_REF, .ref = "a" };
    static const bzon_schema to_b = { .type = BZON_REF, .ref = "b" };
    static const bzon_def loop_defs[] = { { "a", &to_b }, { "b", &to_a } };
    static const bzon_almanac_desc d3 = { .root = &to_a, .defs = loop_defs, .def_count = 2 };
    CHECK(expect_fail(&d3, BZON_E_ALMANAC, "/$defs/a", "loops without reaching a type"));
}

static void test_deterministic_output(void) {
    bzon_almanac *a = compile_ok(&ex3), *b = compile_ok(&ex3);
    CHECK(a && b);
    CHECK_EQ(a->block_size, b->block_size);
    CHECK(memcmp(a->block, b->block, a->block_size) == 0);
    CHECK_EQ(bzal_header(a)->size, a->block_size);
    CHECK_EQ(bzal_header(a)->layout_version, BZON_ALMANAC_LAYOUT_VERSION);
    for (uint32_t i = 0; i < bzal_header(a)->node_count; i++)
        CHECK_EQ(bzal_node_at(a, bzal_u32s(a, bzal_header(a)->nodes)[i])->scratch, 0);
    bzon_almanac_free(a);
    bzon_almanac_free(b);
}

/* ------------------------------------------------------------------------ */
/* Invalid descriptions                                                      */
/* ------------------------------------------------------------------------ */

static void test_invalid_descriptions(void) {
    static const bzon_schema u8 = { .type = BZON_U8 };
    static const bzon_schema str = { .type = BZON_STRING };

    /* duplicate property (name needs RFC 6901 escaping in the path) */
    static const bzon_property dup_props[] = { { "x", &u8, false }, { "x", &u8, false } };
    static const bzon_schema dup_obj = { .type = BZON_OBJECT, .properties = dup_props, .property_count = 2 };
    static const bzon_property outer_props[] = { { "a/b~c", &dup_obj, false } };
    static const bzon_schema outer = { .type = BZON_OBJECT, .properties = outer_props, .property_count = 1 };
    static const bzon_almanac_desc d1 = { .root = &outer };
    CHECK(expect_fail(&d1, BZON_E_ALMANAC, "/properties/a~1b~0c", "duplicate property name \"x\""));

    static const char *const dup_vals[] = { "A", "B", "A" };
    static const bzon_schema dup_enum = { .type = BZON_ENUM, .enum_values = dup_vals, .enum_count = 3 };
    static const bzon_almanac_desc d2 = { .root = &dup_enum };
    CHECK(expect_fail(&d2, BZON_E_ALMANAC, "", "duplicate enum value \"A\""));

    static const bzon_schema empty_enum = { .type = BZON_ENUM };
    static const bzon_almanac_desc d3 = { .root = &empty_enum };
    CHECK(expect_fail(&d3, BZON_E_ALMANAC, "", "at least one value"));

    static const bzon_schema bad_ref = { .type = BZON_REF, .ref = "missing" };
    static const bzon_property ref_props[] = { { "r", &bad_ref, false } };
    static const bzon_schema ref_obj = { .type = BZON_OBJECT, .properties = ref_props, .property_count = 1 };
    static const bzon_almanac_desc d4 = { .root = &ref_obj };
    CHECK(expect_fail(&d4, BZON_E_ALMANAC, "/properties/r", "does not match any entry"));

    static const bzon_def dup_defs[] = { { "v", &u8 }, { "v", &u8 } };
    static const bzon_almanac_desc d5 = { .root = &u8, .defs = dup_defs, .def_count = 2 };
    CHECK(expect_fail(&d5, BZON_E_ALMANAC, "/$defs/v", "duplicate $defs name"));

    static const bzon_schema no_items = { .type = BZON_ARRAY };
    static const bzon_property ni_props[] = { { "list", &no_items, false } };
    static const bzon_schema ni_obj = { .type = BZON_OBJECT, .properties = ni_props, .property_count = 1 };
    static const bzon_almanac_desc d6 = { .root = &ni_obj };
    CHECK(expect_fail(&d6, BZON_E_ALMANAC, "/properties/list", "needs `items` or `prefixItems`"));

    static const bzon_schema *const two[] = { &u8, &u8 };
    static const bzon_schema short_len = { .type = BZON_ARRAY, .prefix_items = two, .prefix_count = 2,
                                           .items = &u8, .has_length = true, .length = 1 };
    static const bzon_almanac_desc d7 = { .root = &short_len };
    CHECK(expect_fail(&d7, BZON_E_ALMANAC, "", "less than the number of prefixItems"));

    static const bzon_schema tuple_len = { .type = BZON_ARRAY, .prefix_items = two, .prefix_count = 2,
                                           .has_length = true, .length = 3 };
    static const bzon_almanac_desc d8 = { .root = &tuple_len };
    CHECK(expect_fail(&d8, BZON_E_ALMANAC, "", "must equal the number of prefixItems"));

    static const bzon_schema bad_max = { .type = BZON_STRING, .has_length = true, .length = 10, .max_length = 5 };
    static const bzon_almanac_desc d9 = { .root = &bad_max };
    CHECK(expect_fail(&d9, BZON_E_ALMANAC, "", "less than `length`"));

    static const bzon_schema len_u8 = { .type = BZON_U8, .has_length = true, .length = 1 };
    static const bzon_schema *const pre_len[] = { &len_u8 };
    static const bzon_schema tup = { .type = BZON_ARRAY, .prefix_items = pre_len, .prefix_count = 1 };
    static const bzon_almanac_desc d10 = { .root = &tup };
    CHECK(expect_fail(&d10, BZON_E_ALMANAC, "/prefixItems/0", "apply only to string, blob and array"));

    static const bzon_schema comp_u8 = { .type = BZON_U8, .compress = true };
    static const bzon_almanac_desc d11 = { .root = &comp_u8 };
    CHECK(expect_fail(&d11, BZON_E_ALMANAC, "", "`compress` applies only"));

    static const bzon_schema str_props = { .type = BZON_STRING, .properties = dup_props, .property_count = 2 };
    static const bzon_almanac_desc d12 = { .root = &str_props };
    CHECK(expect_fail(&d12, BZON_E_ALMANAC, "", "`properties` apply only to object"));

    static const bzon_schema bad_type = { .type = (bzon_type)99 };
    static const bzon_almanac_desc d13 = { .root = &bad_type };
    CHECK(expect_fail(&d13, BZON_E_ALMANAC, "", "unknown type 99"));

    static const bzon_property null_schema_props[] = { { "s", NULL, false } };
    static const bzon_schema null_schema = { .type = BZON_OBJECT, .properties = null_schema_props, .property_count = 1 };
    static const bzon_almanac_desc d14 = { .root = &null_schema };
    CHECK(expect_fail(&d14, BZON_E_ALMANAC, "/properties/s", "schema is NULL"));

    /* A pointer cycle (no $ref): an object property pointing at its own object. */
    static bzon_property cyc_props[1];
    static bzon_schema cyc = { .type = BZON_OBJECT, .properties = cyc_props, .property_count = 1 };
    cyc_props[0] = (bzon_property){ "self", &cyc, false };
    static const bzon_almanac_desc d15 = { .root = &cyc };
    CHECK(expect_fail(&d15, BZON_E_ALMANAC, "/properties/self", "use a $ref"));

    (void)str;
}

static void test_invalid_arguments(void) {
    bzon_almanac *a = (bzon_almanac *)1;
    bzon_error err;
    CHECK_EQ(bzon_almanac_compile(&ex1, NULL, NULL, &err), BZON_E_ARG);
    CHECK_EQ(bzon_almanac_compile(NULL, NULL, &a, &err), BZON_E_ARG);
    CHECK(a == NULL);
    bzon_almanac_desc no_root = { .id = 1 };
    CHECK_EQ(bzon_almanac_compile(&no_root, NULL, &a, NULL), BZON_E_ARG);   /* err may be NULL */
    bzon_allocator partial = { 0 };
    CHECK_EQ(bzon_almanac_compile(&ex1, &partial, &a, &err), BZON_E_ARG);
    CHECK(strstr(err.message, "allocator") != NULL);
    bzon_almanac_free(NULL);
    CHECK_STR(bzon_status_str(BZON_E_ALMANAC), "invalid almanac");
}

/* ------------------------------------------------------------------------ */
/* Custom allocator and out-of-memory at every allocation                    */
/* ------------------------------------------------------------------------ */

typedef struct counting {
    long live;          /* outstanding bytes */
    long calls;         /* alloc/realloc calls so far */
    long fail_at;       /* fail the call with this index (-1 = never) */
} counting;

static void *c_alloc(void *ctx, size_t size) {
    counting *c = (counting *)ctx;
    if (c->calls++ == c->fail_at) return NULL;
    c->live += (long)size;
    return malloc(size);
}

static void *c_realloc(void *ctx, void *p, size_t old_size, size_t new_size) {
    counting *c = (counting *)ctx;
    if (c->calls++ == c->fail_at) return NULL;
    void *q = realloc(p, new_size);
    if (q) c->live += (long)new_size - (long)old_size;
    return q;
}

static void c_free(void *ctx, void *p, size_t size) {
    counting *c = (counting *)ctx;
    c->live -= (long)size;
    free(p);
}

static void test_out_of_memory_everywhere(void) {
    const bzon_almanac_desc *descs[] = { &ex1, &ex2, &ex3 };
    for (size_t k = 0; k < 3; k++) {
        long attempts = 0;
        for (long n = 0;; n++) {
            counting c = { 0, 0, n };
            bzon_allocator al = { c_alloc, c_realloc, c_free, &c };
            bzon_almanac *a = NULL;
            bzon_status st = bzon_almanac_compile(descs[k], &al, &a, NULL);
            attempts++;
            if (st == BZON_OK) {
                CHECK(a);
                bzon_almanac_free(a);
                CHECK_EQ(c.live, 0);
                if (n >= c.calls) break;   /* no allocation was failed: every point covered */
                continue;                  /* a tolerated failure (the final trim): keep going */
            }
            /* Failing the final trim realloc is tolerated, so only NOMEM is expected. */
            CHECK_EQ(st, BZON_E_NOMEM);
            CHECK(a == NULL);
            CHECK_EQ(c.live, 0);                       /* nothing leaked */
            CHECK(n < 10000);
        }
        CHECK(attempts > 3);
    }
}

int main(void) {
    RUN(test_example1_address);
    RUN(test_example2_roster);
    RUN(test_example3_scene);
    RUN(test_fnv_vectors);
    RUN(test_scalar_root);
    RUN(test_shared_schema_gets_separate_ids);
    RUN(test_enum_index_width);
    RUN(test_identifier_width_and_key_limit);
    RUN(test_array_layouts);
    RUN(test_ref_nullability);
    RUN(test_recursion);
    RUN(test_deterministic_output);
    RUN(test_invalid_descriptions);
    RUN(test_invalid_arguments);
    RUN(test_out_of_memory_everywhere);
    return TEST_EXIT();
}
