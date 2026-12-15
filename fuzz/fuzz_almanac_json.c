/*
 * JSON almanacs. A compiled almanac survives every round trip byte for byte: through
 * its JSON form (compact and pretty), through a .bzal file loaded as untrusted, and
 * through a C description.
 */
#include "fuzz.h"

static bzon_almanac *recompile(const bzon_buffer *json) {
    bzon_almanac *b = NULL;
    FZ_CHECK(bzon_almanac_from_json((const char *)json->data, json->size, NULL, &b, NULL) == BZON_OK);
    return b;
}

static void same_almanac(const bzon_almanac *a, const bzon_almanac *b) {
    bzon_buffer x = { 0 }, y = { 0 };
    FZ_CHECK(bzon_almanac_save(a, &x) == BZON_OK && bzon_almanac_save(b, &y) == BZON_OK);
    FZ_CHECK(fz_same(&x, &y));
    bzon_buffer_free(&x);
    bzon_buffer_free(&y);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    bzon_almanac *a = NULL;
    if (bzon_almanac_from_json((const char *)data, size, NULL, &a, NULL) != BZON_OK) {
        FZ_CHECK(a == NULL);
        return 0;
    }
    for (int pretty = 0; pretty < 2; pretty++) {
        bzon_buffer j = { 0 };
        FZ_CHECK(bzon_almanac_to_json(a, pretty != 0, &j) == BZON_OK);
        bzon_almanac *b = recompile(&j);
        same_almanac(a, b);
        bzon_almanac_free(b);
        bzon_buffer_free(&j);
    }

    bzon_buffer file = { 0 };
    FZ_CHECK(bzon_almanac_save(a, &file) == BZON_OK);
    bzon_almanac *c = NULL;
    bzon_error e;
    bzon_status st = bzon_almanac_load(file.data, file.size, 0, NULL, &c, &e);
    if (st != BZON_OK) fprintf(stderr, "loading a saved almanac failed: %s\n", e.message);
    FZ_CHECK(st == BZON_OK);
    same_almanac(a, c);
    bzon_almanac_free(c);
    bzon_buffer_free(&file);

    bzon_almanac_desc *d = NULL;
    FZ_CHECK(bzon_almanac_to_desc(a, NULL, &d) == BZON_OK);
    bzon_almanac *x = NULL;
    FZ_CHECK(bzon_almanac_compile(d, NULL, &x, NULL) == BZON_OK);
    same_almanac(a, x);
    bzon_almanac_free(x);
    bzon_almanac_desc_free(d, NULL);
    bzon_almanac_free(a);
    return 0;
}
