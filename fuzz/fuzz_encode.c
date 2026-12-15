/*
 * JSON -> container. Whatever encodes must decode (with UTF-8 checked), and encoding the
 * decoded JSON again must give the same bytes.
 * Selector flags: 0x08 compress the container, 0x10 no checksum, 0x20 no per-value
 * compression, 0x40 ignore unknown keys, 0x80 zlib level 1.
 */
#include "fuzz.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 1) return 0;
    uint8_t sel = data[0];
    const bzon_almanac *a = fz_almanac(sel);
    const char *json = (const char *)data + 1;
    size--;

    bzon_encode_opts eo = { 0, (sel & 0x80) ? 1 : -1, 0, 0 };
    if (sel & 0x08) eo.flags |= BZON_ENC_COMPRESS;
    if (sel & 0x10) eo.flags |= BZON_ENC_NO_CHECKSUM;
    if (sel & 0x20) eo.flags |= BZON_ENC_NO_VALUE_COMPRESSION;
    if (sel & 0x40) eo.flags |= BZON_ENC_IGNORE_UNKNOWN;

    bzon_buffer b1 = { 0 }, j = { 0 }, b2 = { 0 };
    bzon_status st = bzon_encode_json(a, json, size, &eo, &b1, NULL);
    if (st == BZON_E_UNSUPPORTED) FZ_CHECK(eo.flags & BZON_ENC_COMPRESS);
    if (st != BZON_OK) {
        FZ_CHECK(b1.size == 0);
        return 0;
    }
    bzon_decode_opts o;
    memset(&o, 0, sizeof o);
    o.validate_utf8 = true;
    o.max_depth = BZON_MAX_DEPTH_LIMIT;
    bzon_error e;
    st = bzon_decode_json(a, b1.data, b1.size, &o, 0, &j, &e);
    if (st != BZON_OK) fprintf(stderr, "decoding what was encoded failed: %s at %s\n", e.message, e.path);
    FZ_CHECK(st == BZON_OK);
    FZ_CHECK(bzon_encode_json(a, (const char *)j.data, j.size, &eo, &b2, NULL) == BZON_OK);
    FZ_CHECK(fz_same(&b1, &b2));
    bzon_buffer_free(&b1);
    bzon_buffer_free(&b2);
    bzon_buffer_free(&j);
    return 0;
}
