/* Shared by the fuzz targets (fuzz/README.md). */
#ifndef BZON_FUZZ_H
#define BZON_FUZZ_H

#include "bzon.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A property that must hold for every input: a failure is a bug, reported like a crash. */
#define FZ_CHECK(cond) do {                                                         \
        if (!(cond)) {                                                              \
            fprintf(stderr, "%s:%d: invariant failed: %s\n", __FILE__, __LINE__, #cond); \
            abort();                                                                \
        }                                                                           \
    } while (0)

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/* Container fuzzers start with one selector byte: bits 0-2 pick the almanac,
 * bits 3-7 are target-specific flags. */
enum { FZ_ALMANAC_COUNT = 5 };
const bzon_almanac *fz_almanac(unsigned selector);   /* loaded once, never freed */
const char         *fz_almanac_name(unsigned index);  /* "employees", "bios", ... */

/* A copy of a container (or, with bzal = true, a .bzal file) whose CRC-32 is recomputed,
 * so that mutations reach the checks behind the checksum. NULL if the input has no
 * checksum to fix or it is already right; free() the copy. */
uint8_t *fz_fix_crc(const uint8_t *data, size_t size, bool bzal);

static inline bool fz_same(const bzon_buffer *a, const bzon_buffer *b) {
    return a->size == b->size && (a->size == 0 || memcmp(a->data, b->data, a->size) == 0);
}

#endif
