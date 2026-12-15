/* Internal utilities shared across libbzon. */
#ifndef BZON_UTIL_H
#define BZON_UTIL_H

#include "bzon.h"

#include <string.h>

#define bzon_memcpy memcpy

/* 32-bit FNV-1a (SPEC §4.6). Also used for name lookup tables. */
uint32_t bzon_fnv1a32(const void *data, size_t len);

/* The default allocator (malloc/realloc/free), and a helper that returns `alloc`
 * or the default if `alloc` is NULL. Returns NULL if `alloc` is incomplete. */
const bzon_allocator *bzon_default_allocator(void);
const bzon_allocator *bzon_allocator_or_default(const bzon_allocator *alloc);

/* Fill `err` (which may be NULL). `path` may be NULL. printf-style message. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 4, 5)))
#endif
void bzon_set_error(bzon_error *err, bzon_status status, const char *path, const char *fmt, ...);

#endif /* BZON_UTIL_H */
