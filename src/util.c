#include "util.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

uint32_t bzon_fnv1a32(const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

uint16_t bzon_almanac_id_from_string(const char *s, size_t len) {
    uint32_t h = bzon_fnv1a32(s, len);
    return (uint16_t)((h >> 16) ^ (h & 0xFFFFu));
}

static void *default_alloc(void *ctx, size_t size) {
    (void)ctx;
    return malloc(size ? size : 1);
}

static void *default_realloc(void *ctx, void *ptr, size_t old_size, size_t new_size) {
    (void)ctx;
    (void)old_size;
    return realloc(ptr, new_size ? new_size : 1);
}

static void default_free(void *ctx, void *ptr, size_t size) {
    (void)ctx;
    (void)size;
    free(ptr);
}

static const bzon_allocator k_default_allocator = {
    default_alloc, default_realloc, default_free, NULL
};

const bzon_allocator *bzon_default_allocator(void) {
    return &k_default_allocator;
}

const bzon_allocator *bzon_allocator_or_default(const bzon_allocator *alloc) {
    if (!alloc) return &k_default_allocator;
    if (!alloc->alloc || !alloc->realloc || !alloc->free) return NULL;
    return alloc;
}

void bzon_set_error(bzon_error *err, bzon_status status, const char *path, const char *fmt, ...) {
    if (!err) return;
    err->status = status;
    err->offset = 0;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err->message, sizeof err->message, fmt, ap);
    va_end(ap);
    snprintf(err->path, sizeof err->path, "%s", path ? path : "");
}
