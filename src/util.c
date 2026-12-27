#include "util.h"

#include <float.h>
#include <math.h>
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

/* ------------------------------------------------------------------------ */
/* CRC-32 (reflected polynomial 0xEDB88320). Byte-wise; zlib's faster crc32()  */
/* can take over when the library is built with zlib.                        */
/* ------------------------------------------------------------------------ */

#ifndef BZON_HAVE_ZLIB
static const uint32_t crc_table[256] = {
    0x00000000u, 0x77073096u, 0xee0e612cu, 0x990951bau, 0x076dc419u, 0x706af48fu,
    0xe963a535u, 0x9e6495a3u, 0x0edb8832u, 0x79dcb8a4u, 0xe0d5e91eu, 0x97d2d988u,
    0x09b64c2bu, 0x7eb17cbdu, 0xe7b82d07u, 0x90bf1d91u, 0x1db71064u, 0x6ab020f2u,
    0xf3b97148u, 0x84be41deu, 0x1adad47du, 0x6ddde4ebu, 0xf4d4b551u, 0x83d385c7u,
    0x136c9856u, 0x646ba8c0u, 0xfd62f97au, 0x8a65c9ecu, 0x14015c4fu, 0x63066cd9u,
    0xfa0f3d63u, 0x8d080df5u, 0x3b6e20c8u, 0x4c69105eu, 0xd56041e4u, 0xa2677172u,
    0x3c03e4d1u, 0x4b04d447u, 0xd20d85fdu, 0xa50ab56bu, 0x35b5a8fau, 0x42b2986cu,
    0xdbbbc9d6u, 0xacbcf940u, 0x32d86ce3u, 0x45df5c75u, 0xdcd60dcfu, 0xabd13d59u,
    0x26d930acu, 0x51de003au, 0xc8d75180u, 0xbfd06116u, 0x21b4f4b5u, 0x56b3c423u,
    0xcfba9599u, 0xb8bda50fu, 0x2802b89eu, 0x5f058808u, 0xc60cd9b2u, 0xb10be924u,
    0x2f6f7c87u, 0x58684c11u, 0xc1611dabu, 0xb6662d3du, 0x76dc4190u, 0x01db7106u,
    0x98d220bcu, 0xefd5102au, 0x71b18589u, 0x06b6b51fu, 0x9fbfe4a5u, 0xe8b8d433u,
    0x7807c9a2u, 0x0f00f934u, 0x9609a88eu, 0xe10e9818u, 0x7f6a0dbbu, 0x086d3d2du,
    0x91646c97u, 0xe6635c01u, 0x6b6b51f4u, 0x1c6c6162u, 0x856530d8u, 0xf262004eu,
    0x6c0695edu, 0x1b01a57bu, 0x8208f4c1u, 0xf50fc457u, 0x65b0d9c6u, 0x12b7e950u,
    0x8bbeb8eau, 0xfcb9887cu, 0x62dd1ddfu, 0x15da2d49u, 0x8cd37cf3u, 0xfbd44c65u,
    0x4db26158u, 0x3ab551ceu, 0xa3bc0074u, 0xd4bb30e2u, 0x4adfa541u, 0x3dd895d7u,
    0xa4d1c46du, 0xd3d6f4fbu, 0x4369e96au, 0x346ed9fcu, 0xad678846u, 0xda60b8d0u,
    0x44042d73u, 0x33031de5u, 0xaa0a4c5fu, 0xdd0d7cc9u, 0x5005713cu, 0x270241aau,
    0xbe0b1010u, 0xc90c2086u, 0x5768b525u, 0x206f85b3u, 0xb966d409u, 0xce61e49fu,
    0x5edef90eu, 0x29d9c998u, 0xb0d09822u, 0xc7d7a8b4u, 0x59b33d17u, 0x2eb40d81u,
    0xb7bd5c3bu, 0xc0ba6cadu, 0xedb88320u, 0x9abfb3b6u, 0x03b6e20cu, 0x74b1d29au,
    0xead54739u, 0x9dd277afu, 0x04db2615u, 0x73dc1683u, 0xe3630b12u, 0x94643b84u,
    0x0d6d6a3eu, 0x7a6a5aa8u, 0xe40ecf0bu, 0x9309ff9du, 0x0a00ae27u, 0x7d079eb1u,
    0xf00f9344u, 0x8708a3d2u, 0x1e01f268u, 0x6906c2feu, 0xf762575du, 0x806567cbu,
    0x196c3671u, 0x6e6b06e7u, 0xfed41b76u, 0x89d32be0u, 0x10da7a5au, 0x67dd4accu,
    0xf9b9df6fu, 0x8ebeeff9u, 0x17b7be43u, 0x60b08ed5u, 0xd6d6a3e8u, 0xa1d1937eu,
    0x38d8c2c4u, 0x4fdff252u, 0xd1bb67f1u, 0xa6bc5767u, 0x3fb506ddu, 0x48b2364bu,
    0xd80d2bdau, 0xaf0a1b4cu, 0x36034af6u, 0x41047a60u, 0xdf60efc3u, 0xa867df55u,
    0x316e8eefu, 0x4669be79u, 0xcb61b38cu, 0xbc66831au, 0x256fd2a0u, 0x5268e236u,
    0xcc0c7795u, 0xbb0b4703u, 0x220216b9u, 0x5505262fu, 0xc5ba3bbeu, 0xb2bd0b28u,
    0x2bb45a92u, 0x5cb36a04u, 0xc2d7ffa7u, 0xb5d0cf31u, 0x2cd99e8bu, 0x5bdeae1du,
    0x9b64c2b0u, 0xec63f226u, 0x756aa39cu, 0x026d930au, 0x9c0906a9u, 0xeb0e363fu,
    0x72076785u, 0x05005713u, 0x95bf4a82u, 0xe2b87a14u, 0x7bb12baeu, 0x0cb61b38u,
    0x92d28e9bu, 0xe5d5be0du, 0x7cdcefb7u, 0x0bdbdf21u, 0x86d3d2d4u, 0xf1d4e242u,
    0x68ddb3f8u, 0x1fda836eu, 0x81be16cdu, 0xf6b9265bu, 0x6fb077e1u, 0x18b74777u,
    0x88085ae6u, 0xff0f6a70u, 0x66063bcau, 0x11010b5cu, 0x8f659effu, 0xf862ae69u,
    0x616bffd3u, 0x166ccf45u, 0xa00ae278u, 0xd70dd2eeu, 0x4e048354u, 0x3903b3c2u,
    0xa7672661u, 0xd06016f7u, 0x4969474du, 0x3e6e77dbu, 0xaed16a4au, 0xd9d65adcu,
    0x40df0b66u, 0x37d83bf0u, 0xa9bcae53u, 0xdebb9ec5u, 0x47b2cf7fu, 0x30b5ffe9u,
    0xbdbdf21cu, 0xcabac28au, 0x53b39330u, 0x24b4a3a6u, 0xbad03605u, 0xcdd70693u,
    0x54de5729u, 0x23d967bfu, 0xb3667a2eu, 0xc4614ab8u, 0x5d681b02u, 0x2a6f2b94u,
    0xb40bbe37u, 0xc30c8ea1u, 0x5a05df1bu, 0x2d02ef8du
};
#endif

#ifdef BZON_HAVE_ZLIB
#include <zlib.h>
#endif

uint32_t bzon_crc32(uint32_t crc, const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;
#ifdef BZON_HAVE_ZLIB
    /* zlib's implementation is several times faster; the result is identical. */
    while (len) {
        uInt n = len > (1u << 30) ? (1u << 30) : (uInt)len;
        crc = (uint32_t)crc32(crc, p, n);
        p += n;
        len -= n;
    }
    return crc;
#else
    uint32_t c = ~crc;
    while (len--) c = crc_table[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return ~c;
#endif
}

/* ------------------------------------------------------------------------ */
/* UTF-8                                                                     */
/* ------------------------------------------------------------------------ */

bool bzon_utf8_valid(const void *s, size_t len) {
    const unsigned char *p = (const unsigned char *)s, *end = p + len;
    while (p < end) {
        /* ASCII, the common case, eight bytes at a time. */
        while (end - p >= 8) {
            uint64_t w;
            memcpy(&w, p, 8);
            if (w & UINT64_C(0x8080808080808080)) break;
            p += 8;
        }
        if (p == end) break;
        unsigned char c = *p;
        if (c < 0x80) { p++; continue; }
        size_t n;
        uint32_t cp, min;
        if ((c & 0xE0) == 0xC0)      { n = 2; cp = c & 0x1Fu; min = 0x80; }
        else if ((c & 0xF0) == 0xE0) { n = 3; cp = c & 0x0Fu; min = 0x800; }
        else if ((c & 0xF8) == 0xF0) { n = 4; cp = c & 0x07u; min = 0x10000; }
        else return false;
        if ((size_t)(end - p) < n) return false;
        for (size_t i = 1; i < n; i++) {
            if ((p[i] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (p[i] & 0x3Fu);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        p += n;
    }
    return true;
}

/* ------------------------------------------------------------------------ */
/* Allocators and errors                                                     */
/* ------------------------------------------------------------------------ */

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

/* ------------------------------------------------------------------------ */
/* JSON pointer paths                                                        */
/* ------------------------------------------------------------------------ */

void bzon_path_raw(bzon_path *p, const char *s) {
    for (; *s && p->len + 1 < sizeof p->s; s++) p->s[p->len++] = *s;
    p->s[p->len] = '\0';
}

void bzon_path_segment_n(bzon_path *p, const char *seg, size_t len) {
    bzon_path_raw(p, "/");
    for (size_t i = 0; i < len; i++) {
        if (seg[i] == '~') bzon_path_raw(p, "~0");
        else if (seg[i] == '/') bzon_path_raw(p, "~1");
        else if (seg[i] == '\0') bzon_path_raw(p, "?");   /* a path is a C string */
        else { char ch[2] = { seg[i], 0 }; bzon_path_raw(p, ch); }
    }
}

void bzon_path_segment(bzon_path *p, const char *seg) {
    bzon_path_segment_n(p, seg, seg ? strlen(seg) : 0);
}

void bzon_path_index(bzon_path *p, size_t i) {
    char num[32];
    snprintf(num, sizeof num, "/%zu", i);
    bzon_path_raw(p, num);
}

void bzon_frame_path(const bzon_frame *f, bzon_path *p) {
    if (!f) return;
    bzon_frame_path(f->up, p);
    if (f->key && f->sized) bzon_path_segment_n(p, f->key, f->index);
    else if (f->key) bzon_path_segment(p, f->key);
    else bzon_path_index(p, f->index);
}

void bzon_path_restore(bzon_path *p, size_t len) {
    p->len = len;
    p->s[len] = '\0';
}

/* ------------------------------------------------------------------------ */
/* Buffers                                                                   */
/* ------------------------------------------------------------------------ */

const bzon_allocator *bzon_buf_allocator(const bzon_buffer *b) {
    return bzon_allocator_or_default(b->alloc);
}

bool bzon_buf_reserve(bzon_buffer *b, size_t extra) {
    if (b->capacity - b->size >= extra) return true;
    const bzon_allocator *al = bzon_buf_allocator(b);
    if (!al || extra > SIZE_MAX - b->size) return false;
    size_t need = b->size + extra;
    size_t cap = b->capacity ? b->capacity : 256;
    while (cap < need) cap = cap > SIZE_MAX / 2 ? need : cap * 2;
    uint8_t *p = b->data ? (uint8_t *)al->realloc(al->ctx, b->data, b->capacity, cap)
                         : (uint8_t *)al->alloc(al->ctx, cap);
    if (!p) return false;
    b->data = p;
    b->capacity = cap;
    return true;
}

bool bzon_buf_append(bzon_buffer *b, const void *data, size_t len) {
    if (!bzon_buf_reserve(b, len)) return false;
    if (len) memcpy(b->data + b->size, data, len);
    b->size += len;
    return true;
}

bool bzon_buf_putc(bzon_buffer *b, char c) {
    return bzon_buf_append(b, &c, 1);
}

bool bzon_buf_puts(bzon_buffer *b, const char *s) {
    return bzon_buf_append(b, s, strlen(s));
}

void bzon_buffer_free(bzon_buffer *buf) {
    if (!buf) return;
    const bzon_allocator *al = bzon_buf_allocator(buf);
    if (buf->data && al) al->free(al->ctx, buf->data, buf->capacity);
    buf->data = NULL;
    buf->size = buf->capacity = 0;
}

/* ------------------------------------------------------------------------ */
/* Arena                                                                     */
/* ------------------------------------------------------------------------ */

#define ARENA_CHUNK 16384u

struct bzon_arena_chunk {
    bzon_arena_chunk *next;
    size_t            size;   /* bytes of data after the header */
    size_t            used;
    uint64_t          align_; /* keeps the data that follows 8-byte aligned */
};

void bzon_arena_init(bzon_arena *ar, const bzon_allocator *al) {
    ar->al = al;
    ar->head = NULL;
}

void *bzon_arena_alloc(bzon_arena *ar, size_t n) {
    if (n > SIZE_MAX - 8 - sizeof(bzon_arena_chunk)) return NULL;
    n = (n + 7) & ~(size_t)7;
    bzon_arena_chunk *c = ar->head;
    if (!c || c->size - c->used < n) {
        size_t size = n > ARENA_CHUNK ? n : ARENA_CHUNK;
        c = (bzon_arena_chunk *)ar->al->alloc(ar->al->ctx, sizeof *c + size);
        if (!c) return NULL;
        c->size = size;
        c->used = 0;
        /* Keep allocating from the old head if it has more room than this big chunk. */
        if (ar->head && n > ARENA_CHUNK) {
            c->next = ar->head->next;
            ar->head->next = c;
        } else {
            c->next = ar->head;
            ar->head = c;
        }
    }
    void *p = (unsigned char *)(c + 1) + c->used;
    c->used += n;
    return p;
}

char *bzon_arena_strdup(bzon_arena *ar, const char *s, size_t len) {
    if (len == SIZE_MAX) return NULL;
    char *p = (char *)bzon_arena_alloc(ar, len + 1);
    if (!p) return NULL;
    if (len) memcpy(p, s, len);
    p[len] = '\0';
    return p;
}

void bzon_arena_free(bzon_arena *ar) {
    bzon_arena_chunk *c = ar->head;
    while (c) {
        bzon_arena_chunk *next = c->next;
        ar->al->free(ar->al->ctx, c, sizeof *c + c->size);
        c = next;
    }
    ar->head = NULL;
}

/* ------------------------------------------------------------------------ */
/* Floating-point narrowing                                                  */
/* ------------------------------------------------------------------------ */

bool bzon_f64_to_f32(double x, float *out) {
    /* Converting an out-of-range double is undefined in C, so handle it here. The
     * largest float is (2 - 2^-23) * 2^127; anything from halfway to the next power
     * of two, (2 - 2^-24) * 2^127, rounds to infinity (ties go to the even infinity). */
    const double max = 0x1.fffffep127, inf_at = 0x1.ffffffp127;
    double ax = x < 0 ? -x : x;
    if (ax != ax || ax <= max) { *out = (float)x; return true; }
    if (ax == (double)INFINITY) { *out = (float)x; return true; }
    if (ax >= inf_at) return false;
    *out = x < 0 ? -FLT_MAX : FLT_MAX;
    return true;
}

bool bzon_f64_to_f16(double x, uint16_t *out) {
    uint64_t b;
    memcpy(&b, &x, sizeof b);
    uint16_t sign = (uint16_t)((b >> 48) & 0x8000u);
    unsigned exp = (unsigned)((b >> 52) & 0x7FFu);
    uint64_t man = b & ((UINT64_C(1) << 52) - 1);

    if (exp == 0x7FF) {                       /* infinity or NaN (kept quiet) */
        *out = (uint16_t)(sign | 0x7C00u | (man ? 0x0200u | (uint16_t)(man >> 42) : 0u));
        return true;
    }
    if (exp == 0) { *out = sign; return true; }   /* zero or far below the half range */

    int e = (int)exp - 1023;                  /* value = 1.man * 2^e */
    if (e > 15) return false;
    uint64_t full = (UINT64_C(1) << 52) | man;
    unsigned shift = e >= -14 ? 42u : 42u + (unsigned)(-14 - e);
    if (shift >= 64) { *out = sign; return true; }

    uint64_t q = full >> shift, rem = full & ((UINT64_C(1) << shift) - 1);
    uint64_t halfway = UINT64_C(1) << (shift - 1);
    uint32_t h = e >= -14 ? ((uint32_t)(e + 15) << 10) | (uint32_t)(q & 0x3FFu) : (uint32_t)q;
    if (rem > halfway || (rem == halfway && (q & 1))) h++;   /* carries into the exponent */
    if (h >= 0x7C00u) return false;
    *out = (uint16_t)(sign | h);
    return true;
}

/* 2^k for -1022 <= k <= 1023, without libm. */
static double pow2(int k) {
    uint64_t b = (uint64_t)(k + 1023) << 52;
    double d;
    memcpy(&d, &b, sizeof d);
    return d;
}

double bzon_f16_to_f64(uint16_t h) {
    double sign = (h & 0x8000u) ? -1.0 : 1.0;
    unsigned exp = (h >> 10) & 0x1Fu, man = h & 0x3FFu;
    if (exp == 0x1F) return man ? (double)NAN : sign * (double)INFINITY;
    if (exp == 0) return sign * (double)man * pow2(-24);
    return sign * (double)(man | 0x400u) * pow2((int)exp - 25);
}

/* ------------------------------------------------------------------------ */
/* Base64                                                                    */
/* ------------------------------------------------------------------------ */

static const char b64_chars[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t bzon_base64_encoded_len(size_t len) {
    size_t groups = len / 3 + (len % 3 != 0);
    return groups > SIZE_MAX / 4 ? SIZE_MAX : groups * 4;
}

void bzon_base64_encode(const void *data, size_t len, char *out) {
    const uint8_t *p = (const uint8_t *)data;
    for (; len >= 3; len -= 3, p += 3, out += 4) {
        uint32_t v = (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
        out[0] = b64_chars[v >> 18];
        out[1] = b64_chars[(v >> 12) & 63];
        out[2] = b64_chars[(v >> 6) & 63];
        out[3] = b64_chars[v & 63];
    }
    if (len) {
        uint32_t v = (uint32_t)p[0] << 16 | (len > 1 ? (uint32_t)p[1] << 8 : 0u);
        out[0] = b64_chars[v >> 18];
        out[1] = b64_chars[(v >> 12) & 63];
        out[2] = len > 1 ? b64_chars[(v >> 6) & 63] : '=';
        out[3] = '=';
    }
}

/* Value of a base64 character, or -1. */
static int b64_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool bzon_base64_decoded_len(const char *s, size_t len, size_t *out) {
    if (len % 4) return false;
    size_t pad = 0;
    if (len && s[len - 1] == '=') pad = s[len - 2] == '=' ? 2 : 1;
    for (size_t i = 0; i < len - pad; i++)
        if (b64_val((unsigned char)s[i]) < 0) return false;
    if (pad) {
        /* The bits of the last data character that fall outside the output must be 0. */
        int last = b64_val((unsigned char)s[len - pad - 1]);
        if (last & (pad == 2 ? 0x0F : 0x03)) return false;
    }
    *out = len / 4 * 3 - pad;
    return true;
}

void bzon_base64_decode(const char *s, size_t len, uint8_t *out) {
    size_t pad = len && s[len - 1] == '=' ? (s[len - 2] == '=' ? 2 : 1) : 0;
    for (size_t i = 0; i < len; i += 4) {
        uint32_t v = 0;
        for (size_t k = 0; k < 4; k++) {
            int d = s[i + k] == '=' ? 0 : b64_val((unsigned char)s[i + k]);
            v = v << 6 | (uint32_t)d;
        }
        size_t n = i + 4 == len ? 3 - pad : 3;
        *out++ = (uint8_t)(v >> 16);
        if (n > 1) *out++ = (uint8_t)(v >> 8);
        if (n > 2) *out++ = (uint8_t)v;
    }
}

/* ------------------------------------------------------------------------ */
/* Shortest float formatting                                                 */
/* ------------------------------------------------------------------------ */

static bool same_at(double a, double b, unsigned bits) {
    if (bits == 64) return a == b;
    if (bits == 32) {
        float fa, fb;
        return bzon_f64_to_f32(a, &fa) && bzon_f64_to_f32(b, &fb) && fa == fb;
    }
    uint16_t ha, hb;
    return bzon_f64_to_f16(a, &ha) && bzon_f64_to_f16(b, &hb) && ha == hb;
}

size_t bzon_format_float(double d, unsigned bits, char out[32]) {
    /* Find the fewest significant digits that read back as d; 17, 9 and 5 always do.
     * For normal f64 and f32 values the search can start at 15 and 6 digits: a shorter
     * text that reads back as d lies within one ulp of it, which is under half a step
     * of the 15 (6) digit grid, so rounding d to 15 (6) digits gives that same text with
     * zeros after it, and those are trimmed below. That saves most of the snprintf and
     * strtod calls. f16 and subnormal values have ulps too wide for this. */
    int max_prec = bits == 64 ? 17 : bits == 32 ? 9 : 5;
    int prec = 1;
    if (bits == 64 && fabs(d) >= DBL_MIN) prec = DBL_DIG;
    else if (bits == 32 && fabs(d) >= FLT_MIN) prec = FLT_DIG;
    char buf[48];
    for (; prec <= max_prec; prec++) {
        snprintf(buf, sizeof buf, "%.*e", prec - 1, d);
        if (same_at(strtod(buf, NULL), d, bits)) break;
    }
    /* buf is [-]d[<point>ddd]e(+|-)xx, the point depending on the locale. Collect the
     * digits and the exponent, then lay them out ourselves. */
    char digits[24];
    size_t nd = 0;
    const char *p = buf;
    bool neg = *p == '-';
    if (neg) p++;
    while (*p && *p != 'e') {
        if (*p >= '0' && *p <= '9' && nd < sizeof digits) digits[nd++] = *p;
        p++;
    }
    int exp = *p == 'e' ? atoi(p + 1) : 0;
    while (nd > 1 && digits[nd - 1] == '0') nd--;   /* trailing zeros carry nothing */

    size_t len = 0;
    if (neg) out[len++] = '-';
    if (exp >= -5 && exp <= 15) {
        if (exp < 0) {                                  /* 0.000ddd */
            out[len++] = '0';
            out[len++] = '.';
            for (int i = -1; i > exp; i--) out[len++] = '0';
            for (size_t i = 0; i < nd; i++) out[len++] = digits[i];
        } else {                                        /* ddd[000].ddd or ddd.0 */
            size_t whole = (size_t)exp + 1;
            for (size_t i = 0; i < whole; i++) out[len++] = i < nd ? digits[i] : '0';
            out[len++] = '.';
            if (nd > whole) for (size_t i = whole; i < nd; i++) out[len++] = digits[i];
            else out[len++] = '0';
        }
    } else {                                            /* d[.ddd]e[+-]x */
        out[len++] = digits[0];
        if (nd > 1) {
            out[len++] = '.';
            for (size_t i = 1; i < nd; i++) out[len++] = digits[i];
        }
        len += (size_t)snprintf(out + len, 32 - len, "e%c%d", exp < 0 ? '-' : '+', exp < 0 ? -exp : exp);
    }
    out[len] = '\0';
    return len;
}
