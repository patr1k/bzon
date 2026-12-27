/* Internal utilities shared across libbzon. */
#ifndef BZON_UTIL_H
#define BZON_UTIL_H

#include "bzon.h"

#include <string.h>

#define bzon_memcpy memcpy

/* Marks a printf-style function, so that compilers check its arguments. */
#if defined(__MINGW32__)
#  define BZON_PRINTF(fmt, args) __attribute__((format(gnu_printf, fmt, args)))
#elif defined(__GNUC__) || defined(__clang__)
#  define BZON_PRINTF(fmt, args) __attribute__((format(printf, fmt, args)))
#else
#  define BZON_PRINTF(fmt, args)
#endif

/* Size of a container's header; the fingerprint is its last 4 bytes (SPEC §5.1). */
#define BZON_HEADER_SIZE      10u
#define BZON_HEADER_FINGERPRINT 6u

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
BZON_PRINTF(4, 5)
void bzon_set_error(bzon_error *err, bzon_status status, const char *path, const char *fmt, ...);

/* ---- JSON pointer paths for error messages (RFC 6901) ------------------- */

typedef struct bzon_path {
    char   s[128];            /* same size as bzon_error.path; silently truncated */
    size_t len;
} bzon_path;

void bzon_path_raw(bzon_path *p, const char *s);
void bzon_path_segment(bzon_path *p, const char *seg);   /* "/" + escaped segment */
void bzon_path_segment_n(bzon_path *p, const char *seg, size_t len);
void bzon_path_index(bzon_path *p, size_t i);            /* "/" + decimal index */
void bzon_path_restore(bzon_path *p, size_t len);

/* Where a value sits in a tree being walked: a linked list of stack frames, turned into
 * a JSON pointer only when an error is reported. */
typedef struct bzon_frame {
    const struct bzon_frame *up;
    const char              *key;     /* object member name, or NULL for an array index */
    size_t                   index;
    bool                     sized;   /* key is a map key of `index` bytes, not NUL-terminated */
} bzon_frame;

void bzon_frame_path(const bzon_frame *f, bzon_path *p);

/* ---- Output buffers ---------------------------------------------------- */

/* The allocator a buffer uses (its own, or the default). NULL if incomplete. */
const bzon_allocator *bzon_buf_allocator(const bzon_buffer *b);

/* Make room for `extra` more bytes. False on allocation failure or overflow. */
bool bzon_buf_reserve(bzon_buffer *b, size_t extra);
bool bzon_buf_append(bzon_buffer *b, const void *data, size_t len);
bool bzon_buf_putc(bzon_buffer *b, char c);
bool bzon_buf_puts(bzon_buffer *b, const char *s);

/* ---- Numbers and encodings ---------------------------------------------- */

/* Store the low `n` bytes of `v` little-endian at `p` (n <= 8). */
static inline void bzon_put_le(uint8_t *p, uint64_t v, unsigned n) {
    for (unsigned i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static inline uint64_t bzon_get_le(const uint8_t *p, unsigned n) {
    uint64_t v = 0;
    for (unsigned i = n; i-- > 0;) v = (v << 8) | p[i];
    return v;
}

/* IEEE 754 narrowing with round-to-nearest, ties-to-even. NaN and infinities are
 * kept. Return false if a finite input rounds to infinity. */
bool bzon_f64_to_f32(double x, float *out);
bool bzon_f64_to_f16(double x, uint16_t *out);
double bzon_f16_to_f64(uint16_t h);

/* Shortest decimal text that reads back as the same value at `bits` precision (16, 32
 * or 64), as a JSON number: "6.1", "1e+20", "-0.0", "2.0". `d` must be finite and
 * exactly representable at that precision. Returns the length (< 32); out is NUL-terminated. */
size_t bzon_format_float(double d, unsigned bits, char out[32]);

/* Standard base64 (RFC 4648 section 4, with padding). Decoding is strict: no
 * whitespace, padding required, and unused bits of the last character must be zero,
 * so every blob has exactly one encoding. */
size_t bzon_base64_encoded_len(size_t len);         /* SIZE_MAX on overflow */
void   bzon_base64_encode(const void *data, size_t len, char *out);   /* no NUL added */
bool   bzon_base64_decoded_len(const char *s, size_t len, size_t *out);
void   bzon_base64_decode(const char *s, size_t len, uint8_t *out);  /* input must be valid */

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
