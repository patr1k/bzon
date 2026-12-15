/* Internal utilities shared across libbzon. */
#ifndef BZON_UTIL_H
#define BZON_UTIL_H

#include "bzon.h"

#include <string.h>

#define bzon_memcpy memcpy

/* 32-bit FNV-1a (SPEC §4.6). Also used for name lookup tables. */
uint32_t bzon_fnv1a32(const void *data, size_t len);

/* CRC-32 as used by zlib/PNG/gzip (SPEC §5.4). Pass crc = 0 to start; feed the previous
 * result back in to continue over more data. */
uint32_t bzon_crc32(uint32_t crc, const void *data, size_t len);

/* True if `s[0..len)` is well-formed UTF-8 (no overlongs, surrogates or values > U+10FFFF). */
bool bzon_utf8_valid(const void *s, size_t len);

/* The default allocator (malloc/realloc/free), and a helper that returns `alloc`
 * or the default if `alloc` is NULL. Returns NULL if `alloc` is incomplete. */
const bzon_allocator *bzon_default_allocator(void);
const bzon_allocator *bzon_allocator_or_default(const bzon_allocator *alloc);

/* Fill `err` (which may be NULL). `path` may be NULL. printf-style message. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 4, 5)))
#endif
void bzon_set_error(bzon_error *err, bzon_status status, const char *path, const char *fmt, ...);

/* ---- JSON pointer paths for error messages (RFC 6901) ------------------- */

typedef struct bzon_path {
    char   s[128];            /* same size as bzon_error.path; silently truncated */
    size_t len;
} bzon_path;

void bzon_path_raw(bzon_path *p, const char *s);
void bzon_path_segment(bzon_path *p, const char *seg);   /* "/" + escaped segment */
void bzon_path_index(bzon_path *p, size_t i);            /* "/" + decimal index */
void bzon_path_restore(bzon_path *p, size_t len);

/* ---- Output buffers ---------------------------------------------------- */

/* The allocator a buffer uses (its own, or the default). NULL if incomplete. */
const bzon_allocator *bzon_buf_allocator(const bzon_buffer *b);

/* Make room for `extra` more bytes. False on allocation failure or overflow. */
bool bzon_buf_reserve(bzon_buffer *b, size_t extra);
bool bzon_buf_append(bzon_buffer *b, const void *data, size_t len);
bool bzon_buf_putc(bzon_buffer *b, char c);
bool bzon_buf_puts(bzon_buffer *b, const char *s);

/* ---- Arena: many small allocations, freed together ----------------------- */

typedef struct bzon_arena_chunk bzon_arena_chunk;

typedef struct bzon_arena {
    const bzon_allocator *al;
    bzon_arena_chunk     *head;
} bzon_arena;

void  bzon_arena_init(bzon_arena *ar, const bzon_allocator *al);
/* `n` bytes aligned to 8, uninitialised. NULL on allocation failure. */
void *bzon_arena_alloc(bzon_arena *ar, size_t n);
/* Copy of `s[0..len)` followed by a NUL. */
char *bzon_arena_strdup(bzon_arena *ar, const char *s, size_t len);
void  bzon_arena_free(bzon_arena *ar);

#endif /* BZON_UTIL_H */
