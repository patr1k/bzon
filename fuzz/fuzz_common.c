/* The almanacs the container fuzzers use, embedded by bzon_add_almanac. */
#include "fuzz.h"
#include "util.h"

#include "alm_fz_atlas.h"
#include "alm_fz_bios.h"
#include "alm_fz_employees.h"
#include "alm_fz_features.h"
#include "alm_fz_registry.h"
#include "alm_fz_scene.h"
#include "alm_fz_wide.h"

static const char *const names[FZ_ALMANAC_COUNT] = {
    "employees", "bios", "scene", "features", "wide", "atlas", "registry"
};

const char *fz_almanac_name(unsigned index) {
    return index < FZ_ALMANAC_COUNT ? names[index] : "?";
}

const bzon_almanac *fz_almanac(unsigned selector) {
    static bzon_almanac *alm[FZ_ALMANAC_COUNT];
    unsigned i = (selector & 7u) % FZ_ALMANAC_COUNT;
    if (!alm[i]) {
        bzon_status (*const load[FZ_ALMANAC_COUNT])(bzon_almanac **) = {
            alm_fz_employees_load, alm_fz_bios_load, alm_fz_scene_load, alm_fz_features_load,
            alm_fz_wide_load, alm_fz_atlas_load, alm_fz_registry_load
        };
        FZ_CHECK(load[i](&alm[i]) == BZON_OK);
    }
    return alm[i];
}

uint8_t *fz_fix_crc(const uint8_t *data, size_t size, bool bzal) {
    size_t at, from, len;
    if (bzal) {
        if (size < 32 || memcmp(data, "BZAL", 4) != 0) return NULL;
        at = 12, from = 32, len = size - 32;
    } else {
        /* Only stored containers with C=1 have a trailer. */
        if (size < BZON_HEADER_SIZE + 4 || data[0] != 0x2C || data[1] != 0xB0 || (data[5] & 0x11) != 0x10) return NULL;
        at = size - 4, from = BZON_HEADER_SIZE, len = size - BZON_HEADER_SIZE - 4;
    }
    uint32_t crc = bzon_crc32(0, data + from, len);
    if (bzon_get_le(data + at, 4) == crc) return NULL;
    uint8_t *copy = (uint8_t *)malloc(size);
    FZ_CHECK(copy);
    memcpy(copy, data, size);
    bzon_put_le(copy + at, crc, 4);
    return copy;
}
