/*
 * Container -> tree and JSON, with full checking.
 *   - validation at open reports exactly what bzon_decode reports (status, message,
 *     path, offset);
 *   - bzon_decode_json agrees with bzon_decode + bzon_json_write;
 *   - a decoded tree (with UTF-8 checked) re-encodes, decodes to the same JSON, and
 *     re-encoding that gives the same bytes.
 * Selector flags: 0x08 check UTF-8, 0x10 max_depth 6, 0x20 max_uncompressed_size 4096.
 */
#include "fuzz.h"

static int check_input(const uint8_t *data, size_t size) {
    if (size < 1) return 0;
    uint8_t sel = data[0];
    const bzon_almanac *a = fz_almanac(sel);
    data++;
    size--;
    bzon_decode_opts o;
    memset(&o, 0, sizeof o);
    o.validate_utf8 = (sel & 0x08) != 0;
    if (sel & 0x10) o.max_depth = 6;
    if (sel & 0x20) o.max_uncompressed_size = 4096;

    bzon_doc *doc;
    bzon_value *root;
    bzon_error e1, e2;
    bzon_status st = bzon_decode(a, data, size, &o, NULL, &doc, &root, &e1);

    bzon_decode_opts vo = o;
    vo.validate = true;
    bzon_reader *r;
    bzon_status vs = bzon_reader_open(a, data, size, &vo, NULL, &r, &e2);
    FZ_CHECK(vs == st);
    if (vs == BZON_OK) {
        bzon_reader_close(r);
    } else {
        FZ_CHECK(strcmp(e1.message, e2.message) == 0);
        FZ_CHECK(strcmp(e1.path, e2.path) == 0);
        FZ_CHECK(e1.offset == e2.offset);
        return 0;
    }

    bzon_buffer j1 = { 0 }, j2 = { 0 };
    bzon_status ws = bzon_json_write(root, 0, &j1, NULL);
    bzon_status ds = bzon_decode_json(a, data, size, &o, 0, &j2, NULL);
    FZ_CHECK(ws == ds);
    FZ_CHECK(ws == BZON_OK || ws == BZON_E_RANGE);   /* NaN and infinity have no JSON form */
    if (ws == BZON_OK) FZ_CHECK(fz_same(&j1, &j2));

    if (o.validate_utf8) {
        bzon_encode_opts eo = { 0, -1, BZON_MAX_DEPTH_LIMIT, 0 };
        bzon_buffer b1 = { 0 }, b2 = { 0 };
        bzon_error ee;
        bzon_status es = bzon_encode(a, root, &eo, &b1, &ee);
        if (es != BZON_OK) fprintf(stderr, "re-encoding failed: %s at %s\n", ee.message, ee.path);
        FZ_CHECK(es == BZON_OK);
        bzon_doc *doc2;
        bzon_value *root2;
        FZ_CHECK(bzon_decode(a, b1.data, b1.size, &o, NULL, &doc2, &root2, NULL) == BZON_OK);
        if (ws == BZON_OK) {
            bzon_buffer j3 = { 0 };
            FZ_CHECK(bzon_json_write(root2, 0, &j3, NULL) == BZON_OK);
            FZ_CHECK(fz_same(&j1, &j3));
            bzon_buffer_free(&j3);
        }
        FZ_CHECK(bzon_encode(a, root2, &eo, &b2, NULL) == BZON_OK);
        FZ_CHECK(fz_same(&b1, &b2));
        bzon_doc_free(doc2);
        bzon_buffer_free(&b1);
        bzon_buffer_free(&b2);
    }
    bzon_buffer_free(&j1);
    bzon_buffer_free(&j2);
    bzon_doc_free(doc);
    return 0;
}

/* As given, and with the checksum fixed so mutations get past it. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    check_input(data, size);
    if (size < 1) return 0;
    uint8_t *fixed = fz_fix_crc(data + 1, size - 1, false);
    if (fixed) {
        uint8_t *in = (uint8_t *)malloc(size);
        FZ_CHECK(in);
        in[0] = data[0];
        memcpy(in + 1, fixed, size - 1);
        check_input(in, size);
        free(in);
        free(fixed);
    }
    return 0;
}
