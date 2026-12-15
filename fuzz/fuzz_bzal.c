/*
 * Untrusted .bzal files. Loading checks everything; what loads saves back to the
 * same bytes and has a JSON form that compiles to the same almanac.
 */
#include "fuzz.h"

static int check_input(const uint8_t *data, size_t size) {
    bzon_almanac *a = NULL;
    if (bzon_almanac_load(data, size, 0, NULL, &a, NULL) != BZON_OK) {
        FZ_CHECK(a == NULL);
        return 0;
    }
    bzon_buffer file = { 0 }, j = { 0 }, again = { 0 };
    FZ_CHECK(bzon_almanac_save(a, &file) == BZON_OK);
    FZ_CHECK(file.size == size && memcmp(file.data, data, size) == 0);
    FZ_CHECK(bzon_almanac_to_json(a, false, &j) == BZON_OK);
    bzon_almanac *b = NULL;
    FZ_CHECK(bzon_almanac_from_json((const char *)j.data, j.size, NULL, &b, NULL) == BZON_OK);
    FZ_CHECK(bzon_almanac_save(b, &again) == BZON_OK);
    FZ_CHECK(fz_same(&file, &again));
    bzon_almanac_free(b);
    bzon_almanac_free(a);
    bzon_buffer_free(&file);
    bzon_buffer_free(&j);
    bzon_buffer_free(&again);
    return 0;
}

/* As given, and with the checksum fixed so mutations get past it. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    check_input(data, size);
    uint8_t *fixed = fz_fix_crc(data, size, true);
    if (fixed) {
        check_input(fixed, size);
        free(fixed);
    }
    return 0;
}
