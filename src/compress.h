/* Internal: zlib (RFC 1950) streams for whole containers and single values. */
#ifndef BZON_COMPRESS_H
#define BZON_COMPRESS_H

#include "util.h"

/* Whether this build has zlib (BZON_WITH_ZLIB). Without it every function below
 * returns BZON_E_UNSUPPORTED. */
bool bzz_have_zlib(void);

/* Deflate src[0..n) and append the stream to `out`. If `limit` is nonzero and the
 * stream would be longer than `limit` bytes, stop early and return BZON_E_LIMIT with
 * `out` unchanged (used to skip compression that doesn't pay off).
 * Errors: BZON_E_LIMIT, BZON_E_NOMEM, BZON_E_ZLIB, BZON_E_UNSUPPORTED. */
bzon_status bzz_deflate(const void *src, size_t n, int level, size_t limit, bzon_buffer *out);

/* Inflate the stream src[0..n) into dst, which must come out at exactly dst_len bytes,
 * with the stream ending exactly at the end of src.
 * Errors: BZON_E_ZLIB (corrupt stream or Adler-32 mismatch), BZON_E_FORMAT (wrong size
 * or bytes after the stream, explained in *why), BZON_E_NOMEM, BZON_E_UNSUPPORTED. */
bzon_status bzz_inflate(const void *src, size_t n, void *dst, size_t dst_len, const bzon_allocator *al,
                       const char **why);

#endif /* BZON_COMPRESS_H */
