#include "compress.h"

#ifndef BZON_HAVE_ZLIB

bool bzz_have_zlib(void) { return false; }

bzon_status bzz_deflate(const void *src, size_t n, int level, size_t limit, bzon_buffer *out) {
    (void)src; (void)n; (void)level; (void)limit; (void)out;
    return BZON_E_UNSUPPORTED;
}

bzon_status bzz_inflate(const void *src, size_t n, void *dst, size_t dst_len, const bzon_allocator *al,
                       const char **why) {
    (void)src; (void)n; (void)dst; (void)dst_len; (void)al; (void)why;
    return BZON_E_UNSUPPORTED;
}

#else

#include <zlib.h>

bool bzz_have_zlib(void) { return true; }

/* zlib's free callback has no size, but ours needs one: keep it in front of the block.
 * The header is 8 bytes, which keeps the 8-byte alignment our allocators give. */
static voidpf z_alloc(voidpf opaque, uInt items, uInt size) {
    const bzon_allocator *al = (const bzon_allocator *)opaque;
    size_t n = (size_t)items * size;
    if (size && n / size != items) return Z_NULL;
    if (n > SIZE_MAX - 8) return Z_NULL;
    uint64_t *p = (uint64_t *)al->alloc(al->ctx, n + 8);
    if (!p) return Z_NULL;
    p[0] = n + 8;
    return p + 1;
}

static void z_free(voidpf opaque, voidpf ptr) {
    const bzon_allocator *al = (const bzon_allocator *)opaque;
    if (!ptr) return;
    uint64_t *p = (uint64_t *)ptr - 1;
    al->free(al->ctx, p, (size_t)p[0]);
}

/* Largest piece handed to zlib at once: its counters are 32-bit. */
#define Z_CHUNK ((size_t)1 << 30)

bzon_status bzz_deflate(const void *src, size_t n, int level, size_t limit, bzon_buffer *out) {
    const bzon_allocator *al = bzon_buf_allocator(out);
    if (!al) return BZON_E_ARG;
    z_stream z;
    memset(&z, 0, sizeof z);
    z.zalloc = z_alloc;
    z.zfree = z_free;
    z.opaque = (voidpf)al;
    if (deflateInit(&z, level < 0 ? Z_DEFAULT_COMPRESSION : level) != Z_OK) return BZON_E_NOMEM;

    size_t start = out->size, in_left = n;
    const uint8_t *in = (const uint8_t *)src;
    bzon_status st = BZON_OK;
    int zr = Z_OK;
    while (zr != Z_STREAM_END) {
        if (z.avail_in == 0 && in_left) {
            size_t take = in_left < Z_CHUNK ? in_left : Z_CHUNK;
            z.next_in = (Bytef *)(uintptr_t)in;
            z.avail_in = (uInt)take;
            in += take;
            in_left -= take;
        }
        size_t produced = out->size - start;
        if (limit && produced >= limit) { st = BZON_E_LIMIT; break; }
        /* Grow the output by about what is left of the input, at least 64 KiB. */
        size_t want = in_left + z.avail_in;
        want = want < 65536 ? 65536 : want > Z_CHUNK ? Z_CHUNK : want;
        if (limit && want > limit - produced + 1) want = limit - produced + 1;
        if (!bzon_buf_reserve(out, want)) { st = BZON_E_NOMEM; break; }
        z.next_out = out->data + out->size;
        z.avail_out = (uInt)want;
        zr = deflate(&z, in_left || z.avail_in ? Z_NO_FLUSH : Z_FINISH);
        out->size += want - z.avail_out;
        if (zr != Z_OK && zr != Z_STREAM_END && zr != Z_BUF_ERROR) { st = BZON_E_ZLIB; break; }
    }
    if (st == BZON_OK && limit && out->size - start > limit) st = BZON_E_LIMIT;
    deflateEnd(&z);
    if (st != BZON_OK) out->size = start;
    return st;
}

bzon_status bzz_inflate(const void *src, size_t n, void *dst, size_t dst_len, const bzon_allocator *al,
                       const char **why) {
    static const char size_msg[] = "inflated size does not match the declared size";
    z_stream z;
    memset(&z, 0, sizeof z);
    z.zalloc = z_alloc;
    z.zfree = z_free;
    z.opaque = (voidpf)al;
    if (inflateInit(&z) != Z_OK) return BZON_E_NOMEM;

    const uint8_t *in = (const uint8_t *)src;
    uint8_t *outp = (uint8_t *)dst;
    size_t in_left = n, out_left = dst_len;
    uint8_t spill;                      /* catches output beyond dst_len */
    bool spilling = false;
    bzon_status st = BZON_OK;
    for (;;) {
        if (z.avail_in == 0 && in_left) {
            size_t take = in_left < Z_CHUNK ? in_left : Z_CHUNK;
            z.next_in = (Bytef *)(uintptr_t)in;
            z.avail_in = (uInt)take;
            in += take;
            in_left -= take;
        }
        if (z.avail_out == 0 && !spilling) {
            if (out_left) {
                size_t give = out_left < Z_CHUNK ? out_left : Z_CHUNK;
                z.next_out = outp;
                z.avail_out = (uInt)give;
                outp += give;
                out_left -= give;
            } else {
                z.next_out = &spill;
                z.avail_out = 1;
                spilling = true;
            }
        }
        int zr = inflate(&z, Z_NO_FLUSH);
        if (spilling && z.avail_out == 0) { st = BZON_E_FORMAT; *why = size_msg; break; }   /* too long */
        if (zr == Z_STREAM_END) {
            if (out_left || (!spilling && z.avail_out)) { st = BZON_E_FORMAT; *why = size_msg; }  /* too short */
            else if (z.avail_in || in_left) { st = BZON_E_FORMAT; *why = "bytes follow the zlib stream"; }
            break;
        }
        if (zr == Z_MEM_ERROR) { st = BZON_E_NOMEM; break; }
        if (zr == Z_DATA_ERROR || zr == Z_NEED_DICT || zr == Z_STREAM_ERROR) { st = BZON_E_ZLIB; break; }
        if (zr == Z_BUF_ERROR && z.avail_in == 0 && in_left == 0) { st = BZON_E_ZLIB; break; }  /* truncated */
    }
    inflateEnd(&z);
    return st;
}

#endif
