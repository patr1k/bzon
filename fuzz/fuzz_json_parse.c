/*
 * The JSON parser and writer. Writing a parsed document and parsing that again is a
 * fixed point, in compact and pretty form.
 */
#include "fuzz.h"

static void write_parsed(const char *text, size_t len, uint32_t flags, bzon_buffer *out) {
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *v;
    FZ_CHECK(d && bzon_json_parse(text, len, d, &v, NULL) == BZON_OK);
    FZ_CHECK(bzon_json_write(v, flags, out, NULL) == BZON_OK);
    bzon_doc_free(d);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    bzon_doc *d = bzon_doc_new(NULL);
    FZ_CHECK(d);
    bzon_value *v;
    bzon_error e;
    if (bzon_json_parse((const char *)data, size, d, &v, &e) != BZON_OK) {
        bzon_doc_free(d);
        return 0;
    }
    bzon_buffer c1 = { 0 }, p1 = { 0 }, c2 = { 0 }, c3 = { 0 };
    FZ_CHECK(bzon_json_write(v, 0, &c1, NULL) == BZON_OK);
    FZ_CHECK(bzon_json_write(v, BZON_JSON_PRETTY, &p1, NULL) == BZON_OK);
    write_parsed((const char *)c1.data, c1.size, 0, &c2);
    write_parsed((const char *)p1.data, p1.size, 0, &c3);
    FZ_CHECK(fz_same(&c1, &c2));
    FZ_CHECK(fz_same(&c1, &c3));
    bzon_buffer_free(&c1);
    bzon_buffer_free(&p1);
    bzon_buffer_free(&c2);
    bzon_buffer_free(&c3);
    bzon_doc_free(d);
    return 0;
}
