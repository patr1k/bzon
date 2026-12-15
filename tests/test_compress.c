/* Tests for whole-container and per-value compression (milestone 5). */
#include "bzon.h"
#include "test.h"
#include "util.h"

#ifdef BZON_HAVE_ZLIB
#define BZON_HAVE_ZLIB_TEST true
#else
#define BZON_HAVE_ZLIB_TEST false
#endif

/* ---- Helpers ------------------------------------------------------------ */

static bzon_almanac *alm(const char *json) {
    bzon_almanac *a = NULL;
    bzon_error e;
    if (bzon_almanac_from_json(json, strlen(json), NULL, &a, &e) != BZON_OK)
        fprintf(stderr, "  almanac error: %s at %s\n", e.message, e.path);
    return a;
}

#ifdef BZON_HAVE_ZLIB
static char *read_file(const char *rel, size_t *len) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", BZON_SOURCE_DIR, rel);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)n + 1);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); buf = NULL; }
    fclose(f);
    if (buf) { buf[n] = '\0'; *len = (size_t)n; }
    return buf;
}
#endif

/* A zlib stream made of one stored (uncompressed) deflate block: valid for any
 * inflater, and buildable without zlib. */
static size_t stored_zlib(const uint8_t *d, size_t n, uint8_t *out) {
    uint32_t s1 = 1, s2 = 0;
    for (size_t i = 0; i < n; i++) {
        s1 = (s1 + d[i]) % 65521;
        s2 = (s2 + s1) % 65521;
    }
    size_t k = 0;
    out[k++] = 0x78; out[k++] = 0x01;
    out[k++] = 0x01;
    out[k++] = (uint8_t)n; out[k++] = (uint8_t)(n >> 8);
    out[k++] = (uint8_t)~n; out[k++] = (uint8_t)(~n >> 8);
    memcpy(out + k, d, n);
    k += n;
    uint32_t adler = s2 << 16 | s1;
    out[k++] = (uint8_t)(adler >> 24); out[k++] = (uint8_t)(adler >> 16);
    out[k++] = (uint8_t)(adler >> 8); out[k++] = (uint8_t)adler;
    return k;
}

static const char value_almanac[] =
    "{\"$id\": 9, \"type\": \"object\", \"properties\": {"
    "\"s\": {\"type\": \"string\", \"compress\": true},"
    "\"b\": {\"type\": \"blob\", \"compress\": true, \"nullable\": true},"
    "\"f\": {\"type\": \"string\", \"compress\": true, \"length\": 64},"
    "\"list\": {\"type\": \"array\", \"items\": {\"type\": \"blob\", \"compress\": true}},"
    "\"plain\": {\"type\": \"string\"}}}";

/* 64 compressible bytes, and 64 that are not. */
static const char text64[] = "abcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabca";

static void noise(uint8_t *p, size_t n, uint32_t seed) {
    for (size_t i = 0; i < n; i++) {
        seed = seed * 1664525u + 1013904223u;
        p[i] = (uint8_t)(seed >> 24);
    }
}

/* ---- A container with a hand-made compressed value (works with or without zlib) -- */

static void test_handmade_value(void) {
    bzon_almanac *a = alm(value_almanac);
    CHECK(a);
    /* { "s": <codec 0x01, usize 5, stored-zlib "hello"> } */
    uint8_t stream[64], c[128];
    size_t zn = stored_zlib((const uint8_t *)"hello", 5, stream);
    size_t k = 0;
    uint8_t head[] = { 0x2C, 0xB0, 1, 9, 0, 0x00, 0, 0, 0, 0, 0x00 };
    bzon_put_le(head + 6, bzon_almanac_fingerprint(a), 4);
    memcpy(c, head, sizeof head);
    k = sizeof head;
    size_t len_at = k;
    k += 2;                                        /* root len */
    c[k++] = 1;                                    /* key s */
    bzon_put_le(c + k, 1 + 2 + zn, 2); k += 2;     /* len */
    c[k++] = 0x01;                                 /* codec zlib */
    c[k++] = 5; c[k++] = 0;                        /* uncompressed size */
    memcpy(c + k, stream, zn); k += zn;
    bzon_put_le(c + len_at, k - len_at - 2, 2);

    bzon_reader *r;
    bzon_error e;
    CHECK_EQ(bzon_reader_open(a, c, k, NULL, NULL, &r, &e), BZON_OK);
    bzon_cursor s;
    CHECK_EQ(bzon_cursor_key(bzon_root(r), "s", &s), BZON_OK);
    CHECK(bzon_cursor_is_compressed(s));
    const char *p;
    size_t n;
    CHECK_EQ(bzon_cursor_string(s, &p, &n), BZON_E_COMPRESSED);
    uint64_t usize;
    CHECK_EQ(bzon_cursor_data_size(s, &usize), BZON_OK);
    CHECK_EQ(usize, 5);
    char buf[8];
    void *m;
#ifdef BZON_HAVE_ZLIB
    CHECK_EQ(bzon_cursor_data_copy(s, buf, 4), BZON_E_ARG);
    CHECK_EQ(bzon_cursor_data_copy(s, buf, 8), BZON_OK);
    CHECK(memcmp(buf, "hello", 5) == 0);
    CHECK_EQ(bzon_cursor_data_alloc(s, &m, &n), BZON_OK);
    CHECK(n == 5 && memcmp(m, "hello", 5) == 0);
    bzon_free(r, m, n);
    bzon_buffer out = { 0 };
    CHECK_EQ(bzon_decode_json(a, c, k, NULL, 0, &out, &e), BZON_OK);
    CHECK(out.size == 13 && memcmp(out.data, "{\"s\":\"hello\"}", 13) == 0);
    bzon_buffer_free(&out);

    /* A declared size that does not match the stream. */
    c[len_at + 2 + 1 + 2 + 1] = 6;
    CHECK_EQ(bzon_cursor_data_copy(s, buf, 8), BZON_E_FORMAT);
    CHECK_EQ(bzon_decode_json(a, c, k, NULL, 0, &out, &e), BZON_E_FORMAT);
    CHECK_STR(e.message, "malformed container: inflated size does not match the declared size");
    CHECK_STR(e.path, "/s");
    bzon_buffer_free(&out);
    c[len_at + 2 + 1 + 2 + 1] = 5;
    /* A corrupt stream (Adler-32 no longer matches). */
    c[k - 1] ^= 1;
    CHECK_EQ(bzon_cursor_data_copy(s, buf, 8), BZON_E_ZLIB);
    bzon_doc *doc;
    bzon_value *v;
    CHECK_EQ(bzon_decode(a, c, k, NULL, NULL, &doc, &v, &e), BZON_E_ZLIB);
    CHECK_STR(e.message, "zlib stream of a value is corrupt");
    c[k - 1] ^= 1;
    /* The size limit applies to values. */
    bzon_decode_opts small = { 4, 0, false, false, false };
    CHECK_EQ(bzon_decode(a, c, k, &small, NULL, &doc, &v, &e), BZON_E_LIMIT);
    bzon_reader *r2;
    CHECK_EQ(bzon_reader_open(a, c, k, &small, NULL, &r2, &e), BZON_OK);
    bzon_cursor s2;
    CHECK_EQ(bzon_cursor_key(bzon_root(r2), "s", &s2), BZON_OK);
    CHECK_EQ(bzon_cursor_data_alloc(s2, &m, &n), BZON_E_LIMIT);
    CHECK_EQ(bzon_cursor_data_copy(s2, buf, 8), BZON_E_LIMIT);
    bzon_reader_close(r2);
    /* Reserved codec tags. */
    c[len_at + 2 + 1 + 2] = 0x02;
    CHECK_EQ(bzon_decode(a, c, k, NULL, NULL, &doc, &v, &e), BZON_E_FORMAT);
    CHECK_STR(e.message, "malformed container: reserved codec tag");
#else
    CHECK_EQ(bzon_cursor_data_copy(s, buf, 8), BZON_E_UNSUPPORTED);
    CHECK_EQ(bzon_cursor_data_alloc(s, &m, &n), BZON_E_UNSUPPORTED);
    bzon_doc *doc;
    bzon_value *v;
    CHECK_EQ(bzon_decode(a, c, k, NULL, NULL, &doc, &v, &e), BZON_E_UNSUPPORTED);
#endif
    bzon_reader_close(r);
    bzon_almanac_free(a);
}

/* ---- Per-value compression by the encoder ----------------------------------- */

static void test_value_compression(void) {
    bzon_almanac *a = alm(value_almanac);
    CHECK(a);
    static uint8_t big[1 << 20], rnd[1000];
    for (size_t i = 0; i < sizeof big; i++) big[i] = (uint8_t)(i % 251 < 200 ? 'x' : i);
    noise(rnd, sizeof rnd, 7);

    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *o = bzon_new_object(d), *list = bzon_new_array(d);
    CHECK_EQ(bzon_object_set(o, "s", bzon_new_string(d, text64, 64)), BZON_OK);
    CHECK_EQ(bzon_object_set(o, "b", bzon_new_blob(d, big, sizeof big)), BZON_OK);
    CHECK_EQ(bzon_object_set(o, "f", bzon_new_string(d, text64, 64)), BZON_OK);
    CHECK_EQ(bzon_object_set(o, "list", list), BZON_OK);
    CHECK_EQ(bzon_array_push(list, bzon_new_blob(d, rnd, sizeof rnd)), BZON_OK);   /* incompressible */
    CHECK_EQ(bzon_array_push(list, bzon_new_blob(d, "tiny", 4)), BZON_OK);         /* too small */
    CHECK_EQ(bzon_array_push(list, bzon_new_blob(d, big, 5000)), BZON_OK);
    CHECK_EQ(bzon_object_set(o, "plain", bzon_new_string(d, text64, 64)), BZON_OK);

    bzon_buffer z = { 0 }, raw = { 0 };
    bzon_error e;
    CHECK_EQ(bzon_encode(a, o, NULL, &z, &e), BZON_OK);
    bzon_encode_opts nv = { BZON_ENC_NO_VALUE_COMPRESSION, -1, 0, 0 };
    CHECK_EQ(bzon_encode(a, o, &nv, &raw, &e), BZON_OK);
    printf("     values: %zu bytes stored, %zu bytes with per-value compression\n", raw.size, z.size);

    bzon_reader *r;
    CHECK_EQ(bzon_reader_open(a, z.data, z.size, NULL, NULL, &r, &e), BZON_OK);
    bzon_cursor root = bzon_root(r), c;
    const bool have = BZON_HAVE_ZLIB_TEST;
    CHECK_EQ(bzon_cursor_key(root, "s", &c), BZON_OK);
    CHECK(bzon_cursor_is_compressed(c) == have);
    CHECK_EQ(bzon_cursor_key(root, "b", &c), BZON_OK);
    CHECK(bzon_cursor_is_compressed(c) == have);
    uint64_t usize;
    CHECK_EQ(bzon_cursor_data_size(c, &usize), BZON_OK);
    CHECK_EQ(usize, sizeof big);
    CHECK_EQ(bzon_cursor_key(root, "f", &c), BZON_OK);
    CHECK(bzon_cursor_is_compressed(c) == have);
    CHECK_EQ(bzon_cursor_path(root, "/list/0", &c), BZON_OK);
    CHECK(!bzon_cursor_is_compressed(c));
    const void *bp;
    size_t n;
    CHECK_EQ(bzon_cursor_blob(c, &bp, &n), BZON_OK);   /* stored: still zero-copy */
    CHECK(n == sizeof rnd && memcmp(bp, rnd, n) == 0);
    CHECK_EQ(bzon_cursor_path(root, "/list/1", &c), BZON_OK);
    CHECK(!bzon_cursor_is_compressed(c));
    CHECK_EQ(bzon_cursor_path(root, "/list/2", &c), BZON_OK);
    CHECK(bzon_cursor_is_compressed(c) == have);
    bzon_reader_close(r);

    /* The stored encoding uses codec 0x00 everywhere; with zlib the other is smaller. */
    if (have) CHECK(z.size < raw.size / 10);
    else CHECK(z.size == raw.size && memcmp(z.data, raw.data, z.size) == 0);

    /* Both decode to the same tree, which re-encodes to the same bytes. */
    bzon_doc *d1, *d2;
    bzon_value *v1, *v2;
#ifdef BZON_HAVE_ZLIB
    CHECK_EQ(bzon_decode(a, z.data, z.size, NULL, NULL, &d1, &v1, &e), BZON_OK);
    CHECK_EQ(bzon_decode(a, raw.data, raw.size, NULL, NULL, &d2, &v2, &e), BZON_OK);
    size_t bl;
    const uint8_t *b1 = (const uint8_t *)bzon_value_blob(bzon_object_get(v1, "b"), &bl);
    CHECK(bl == sizeof big && memcmp(b1, big, bl) == 0);
    bzon_buffer j1 = { 0 }, j2 = { 0 }, again = { 0 };
    CHECK_EQ(bzon_json_write(v1, 0, &j1, &e), BZON_OK);
    CHECK_EQ(bzon_json_write(v2, 0, &j2, &e), BZON_OK);
    CHECK(j1.size == j2.size && memcmp(j1.data, j2.data, j1.size) == 0);
    CHECK_EQ(bzon_encode(a, v1, NULL, &again, &e), BZON_OK);
    CHECK(again.size == z.size && memcmp(again.data, z.data, z.size) == 0);
    /* decode_json inflates too. */
    bzon_buffer j3 = { 0 };
    CHECK_EQ(bzon_decode_json(a, z.data, z.size, NULL, 0, &j3, &e), BZON_OK);
    CHECK(j3.size == j1.size && memcmp(j3.data, j1.data, j1.size) == 0);
    bzon_doc_free(d2);
    /* The limit counts every inflated value in a decode. */
    bzon_decode_opts lim = { sizeof big + 64, 0, false, false, false };
    CHECK_EQ(bzon_decode(a, z.data, z.size, &lim, NULL, &d2, &v2, &e), BZON_E_LIMIT);
    CHECK_STR(e.path, "/f");
    bzon_buffer_free(&j1);
    bzon_buffer_free(&j2);
    bzon_buffer_free(&j3);
    bzon_buffer_free(&again);
    bzon_doc_free(d1);
    CHECK_EQ(bzon_decode(a, raw.data, raw.size, NULL, NULL, &d2, &v2, &e), BZON_OK);
    bzon_doc_free(d2);
#else
    (void)d1; (void)d2; (void)v1; (void)v2;
#endif

    /* A blob given as base64 is compressed from its decoded bytes. */
    bzon_buffer j = { 0 }, zb = { 0 };
    CHECK(bzon_buf_puts(&j, "{\"b\": \""));
    char b64[200];
    bzon_base64_encode(big, 147, b64);
    CHECK(bzon_buf_append(&j, b64, bzon_base64_encoded_len(147)));
    CHECK(bzon_buf_puts(&j, "\"}"));
    CHECK_EQ(bzon_encode_json(a, (const char *)j.data, j.size, NULL, &zb, &e), BZON_OK);
    CHECK_EQ(bzon_reader_open(a, zb.data, zb.size, NULL, NULL, &r, &e), BZON_OK);
    CHECK_EQ(bzon_cursor_key(bzon_root(r), "b", &c), BZON_OK);
    CHECK(bzon_cursor_is_compressed(c) == have);
    uint8_t back[147];
    if (have) {
        CHECK_EQ(bzon_cursor_data_copy(c, back, sizeof back), BZON_OK);
        CHECK(memcmp(back, big, 147) == 0);
    }
    bzon_reader_close(r);

    bzon_buffer_free(&j);
    bzon_buffer_free(&zb);
    bzon_buffer_free(&z);
    bzon_buffer_free(&raw);
    bzon_doc_free(d);
    bzon_almanac_free(a);
}

/* ---- Whole-container compression -------------------------------------------- */

#ifdef BZON_HAVE_ZLIB
static void container_round_trip(const char *name) {
    char path[128];
    size_t alen, jlen;
    snprintf(path, sizeof path, "samples/%s.almanac.json", name);
    char *atext = read_file(path, &alen);
    snprintf(path, sizeof path, "samples/%s.json", name);
    char *jtext = read_file(path, &jlen);
    CHECK(atext && jtext);
    bzon_almanac *a = NULL;
    CHECK_EQ(bzon_almanac_from_json(atext, alen, NULL, &a, NULL), BZON_OK);

    bzon_buffer plain = { 0 }, z = { 0 }, j1 = { 0 }, j2 = { 0 };
    bzon_error e;
    bzon_encode_opts zo = { BZON_ENC_COMPRESS, 9, 0, 0 };
    CHECK_EQ(bzon_encode_json(a, jtext, jlen, NULL, &plain, &e), BZON_OK);
    CHECK_EQ(bzon_encode_json(a, jtext, jlen, &zo, &z, &e), BZON_OK);
    printf("     %s: JSON %zu, BZON %zu, compressed BZON %zu bytes\n", name, jlen, plain.size, z.size);
    CHECK(z.size < plain.size);
    CHECK_EQ(z.data[5] & 0x11, 0x01);                 /* Z=1, C=0 */
    unsigned w = 2u + ((z.data[5] >> 1) & 3u);
    CHECK_EQ(bzon_get_le(z.data + 10, w), plain.size - 14);   /* uncompressed data section */

    CHECK_EQ(bzon_decode_json(a, plain.data, plain.size, NULL, 0, &j1, &e), BZON_OK);
    CHECK_EQ(bzon_decode_json(a, z.data, z.size, NULL, 0, &j2, &e), BZON_OK);
    CHECK(j1.size == j2.size && memcmp(j1.data, j2.data, j1.size) == 0);

    /* Lazy reading works on the inflated buffer. */
    bzon_reader *r;
    CHECK_EQ(bzon_reader_open(a, z.data, z.size, NULL, NULL, &r, &e), BZON_OK);
    bzon_cursor c;
    CHECK_EQ(bzon_cursor_path(bzon_root(r), "/3", &c), BZON_OK);
    bzon_reader_close(r);

    /* Size limit, corrupt stream, trailing bytes, wrong declared size. */
    bzon_decode_opts small = { plain.size - 15, 0, false, false, false };
    CHECK_EQ(bzon_reader_open(a, z.data, z.size, &small, NULL, &r, &e), BZON_E_LIMIT);
    uint8_t *b = (uint8_t *)malloc(z.size + 1);
    CHECK(b);
    memcpy(b, z.data, z.size);
    b[z.size / 2] ^= 0x55;
    bzon_status st = bzon_reader_open(a, b, z.size, NULL, NULL, &r, &e);
    CHECK(st == BZON_E_ZLIB || st == BZON_E_FORMAT);
    memcpy(b, z.data, z.size);
    b[z.size] = 0;
    CHECK_EQ(bzon_reader_open(a, b, z.size + 1, NULL, NULL, &r, &e), BZON_E_FORMAT);
    CHECK_STR(e.message, "bytes follow the zlib stream");
    CHECK_EQ(bzon_reader_open(a, b, z.size - 1, NULL, NULL, &r, &e), BZON_E_ZLIB);
    bzon_put_le(b + 10, plain.size - 15, w);
    CHECK_EQ(bzon_reader_open(a, b, z.size, NULL, NULL, &r, &e), BZON_E_FORMAT);
    CHECK_STR(e.message, "inflated size does not match the declared size");
    free(b);

    /* A compressed container stores its compress fields raw (SPEC §6.3). */
    bzon_almanac *va = alm(value_almanac);
    CHECK(va);
    bzon_buffer vz = { 0 };
    char vj[200];
    snprintf(vj, sizeof vj, "{\"s\": \"%s\"}", text64);
    CHECK_EQ(bzon_encode_json(va, vj, strlen(vj), &zo, &vz, &e), BZON_OK);
    CHECK_EQ(bzon_reader_open(va, vz.data, vz.size, NULL, NULL, &r, &e), BZON_OK);
    CHECK_EQ(bzon_cursor_key(bzon_root(r), "s", &c), BZON_OK);
    CHECK(!bzon_cursor_is_compressed(c));
    bzon_reader_close(r);
    bzon_buffer_free(&vz);
    bzon_almanac_free(va);

    bzon_buffer_free(&plain);
    bzon_buffer_free(&z);
    bzon_buffer_free(&j1);
    bzon_buffer_free(&j2);
    bzon_almanac_free(a);
    free(atext);
    free(jtext);
}

#endif

static void test_container(void) {
#ifdef BZON_HAVE_ZLIB
    container_round_trip("employees");
    container_round_trip("bios");
#else
    bzon_almanac *a = alm(value_almanac);
    CHECK(a);
    bzon_buffer z = { 0 };
    bzon_encode_opts zo = { BZON_ENC_COMPRESS, -1, 0, 0 };
    bzon_error e;
    CHECK_EQ(bzon_encode_json(a, "{}", 2, &zo, &z, &e), BZON_E_UNSUPPORTED);
    uint8_t c[] = { 0x2C, 0xB0, 1, 9, 0, 0x01, 0, 0, 0, 0, 3, 0, 0x78, 0x01 };
    bzon_put_le(c + 6, bzon_almanac_fingerprint(a), 4);
    bzon_reader *r;
    CHECK_EQ(bzon_reader_open(a, c, sizeof c, NULL, NULL, &r, &e), BZON_E_UNSUPPORTED);
    bzon_almanac_free(a);
#endif
}

/* ---- Robustness ------------------------------------------------------------------ */

#ifdef BZON_HAVE_ZLIB
static void test_corruption(void) {
    bzon_almanac *a = alm(value_almanac);
    CHECK(a);
    static uint8_t big[3000];
    for (size_t i = 0; i < sizeof big; i++) big[i] = (uint8_t)("hello world "[i % 12]);
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *o = bzon_new_object(d), *list = bzon_new_array(d);
    CHECK_EQ(bzon_object_set(o, "s", bzon_new_string(d, (const char *)big, 700)), BZON_OK);
    CHECK_EQ(bzon_object_set(o, "list", list), BZON_OK);
    CHECK_EQ(bzon_array_push(list, bzon_new_blob(d, big, sizeof big)), BZON_OK);
    CHECK_EQ(bzon_array_push(list, bzon_new_blob(d, big, 100)), BZON_OK);
    bzon_buffer bin = { 0 }, zc = { 0 };
    CHECK_EQ(bzon_encode(a, o, NULL, &bin, NULL), BZON_OK);
    bzon_encode_opts zo = { BZON_ENC_COMPRESS, -1, 0, 0 };
    CHECK_EQ(bzon_encode(a, o, &zo, &zc, NULL), BZON_OK);

    long ok = 0, bad = 0;
    const bzon_buffer *srcs[] = { &bin, &zc };
    for (int s = 0; s < 2; s++) {
        const bzon_buffer *src = srcs[s];
        uint8_t *b = (uint8_t *)malloc(src->size);
        CHECK(b);
        const uint8_t masks[] = { 0x01, 0x20, 0xFF };
        for (size_t off = 0; off < src->size; off++) {
            for (size_t m = 0; m < sizeof masks; m++) {
                memcpy(b, src->data, src->size);
                b[off] ^= masks[m];
                if (s == 0 && off < src->size - 4)   /* keep the CRC valid: reach the values */
                    bzon_put_le(b + src->size - 4, bzon_crc32(0, b + 10, src->size - 14), 4);
                bzon_doc *dd;
                bzon_value *v;
                bzon_error e;
                bzon_decode_opts uo = { 0, 0, false, false, true };
                bzon_status st = bzon_decode(a, b, src->size, &uo, NULL, &dd, &v, &e);
                if (st == BZON_OK) {
                    ok++;
                    bzon_buffer re = { 0 };
                    CHECK_EQ(bzon_encode(a, v, NULL, &re, &e), BZON_OK);
                    bzon_buffer_free(&re);
                    bzon_doc_free(dd);
                } else {
                    bad++;
                    if (st != BZON_E_FORMAT && st != BZON_E_ZLIB && st != BZON_E_VERSION &&
                        st != BZON_E_ALMANAC_MISMATCH && st != BZON_E_LIMIT && st != BZON_E_CHECKSUM) {
                        fprintf(stderr, "  source %d offset %zu: %s\n", s, off, bzon_status_str(st));
                        test_current_failed_ = 1;
                    }
                }
                /* Lazy access to every compressed value. */
                bzon_reader *r;
                if (bzon_reader_open(a, b, src->size, NULL, NULL, &r, NULL) == BZON_OK) {
                    const char *paths[] = { "/s", "/list/0", "/list/1" };
                    for (int p = 0; p < 3; p++) {
                        bzon_cursor c;
                        void *mem;
                        size_t len;
                        if (bzon_cursor_path(bzon_root(r), paths[p], &c) == BZON_OK &&
                            bzon_cursor_data_alloc(c, &mem, &len) == BZON_OK)
                            bzon_free(r, mem, len);
                    }
                    bzon_reader_close(r);
                }
            }
        }
        free(b);
    }
    printf("     corruptions: %ld rejected, %ld accepted\n", bad, ok);
    bzon_buffer_free(&bin);
    bzon_buffer_free(&zc);
    bzon_doc_free(d);
    bzon_almanac_free(a);
}

/* The encoder never writes a container that the decoder refuses at the same limit, and
 * accepts everything up to exactly that limit. */
static void test_size_limit(void) {
    bzon_almanac *a = alm(value_almanac);
    CHECK(a);
    static uint8_t big[3000];
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *o = bzon_new_object(d), *list = bzon_new_array(d);
    CHECK_EQ(bzon_object_set(o, "list", list), BZON_OK);
    for (int i = 0; i < 3; i++) CHECK_EQ(bzon_array_push(list, bzon_new_blob(d, big, sizeof big)), BZON_OK);

    const uint32_t flags[] = { 0, BZON_ENC_COMPRESS };
    for (int k = 0; k < 2; k++) {
        /* Values: their total. Container: the data section, as the encoder stores it. */
        uint64_t total = 3 * sizeof big;
        bzon_buffer out = { 0 };
        bzon_error e;
        if (k == 1) {
            bzon_encode_opts raw = { BZON_ENC_NO_VALUE_COMPRESSION | BZON_ENC_NO_CHECKSUM, -1, 0, 0 };
            CHECK_EQ(bzon_encode(a, o, &raw, &out, &e), BZON_OK);
            total = out.size - BZON_HEADER_SIZE;
            out.size = 0;
        }
        bzon_encode_opts eo = { flags[k], -1, 0, total - 1 };
        CHECK_EQ(bzon_encode(a, o, &eo, &out, &e), BZON_E_LIMIT);
        CHECK_EQ(out.size, 0);
        CHECK(strstr(e.message, "max_uncompressed_size"));
        CHECK_STR(e.path, k ? "" : "/list/2");
        eo.max_uncompressed_size = total;
        CHECK_EQ(bzon_encode(a, o, &eo, &out, &e), BZON_OK);

        bzon_doc *dd;
        bzon_value *v;
        bzon_decode_opts dopt = { total, 0, false, false, false };
        CHECK_EQ(bzon_decode(a, out.data, out.size, &dopt, NULL, &dd, &v, &e), BZON_OK);
        bzon_doc_free(dd);
        dopt.max_uncompressed_size = total - 1;
        CHECK_EQ(bzon_decode(a, out.data, out.size, &dopt, NULL, &dd, &v, &e), BZON_E_LIMIT);
        bzon_buffer_free(&out);
    }

    /* Stored values are not inflated, so they do not count. */
    bzon_encode_opts st = { BZON_ENC_NO_VALUE_COMPRESSION, -1, 0, 1 };
    bzon_buffer out = { 0 };
    CHECK_EQ(bzon_encode(a, o, &st, &out, NULL), BZON_OK);
    bzon_buffer_free(&out);
    bzon_doc_free(d);
    bzon_almanac_free(a);
}

static void test_oom(void) {
    size_t alen, jlen;
    char *atext = read_file("samples/bios.almanac.json", &alen);
    char *jtext = read_file("samples/bios.json", &jlen);
    CHECK(atext && jtext);
    /* Make every bio a compressed field, to exercise both kinds of stream. */
    bzon_almanac *a = NULL;
    CHECK_EQ(bzon_almanac_from_json(atext, alen, NULL, &a, NULL), BZON_OK);
    bzon_almanac *va = alm(value_almanac);
    CHECK(va);
    static uint8_t big[5000];
    for (size_t i = 0; i < sizeof big; i++) big[i] = (uint8_t)(i % 7);
    bzon_doc *d = bzon_doc_new(NULL);
    bzon_value *o = bzon_new_object(d);
    CHECK_EQ(bzon_object_set(o, "b", bzon_new_blob(d, big, sizeof big)), BZON_OK);

    for (int which = 0; which < 4; which++) {
        bool done = false;
        for (long fail = 0; !done && fail < 100000; fail++) {
            counting cnt = { 0, 0, fail };
            bzon_allocator al = { c_alloc, c_realloc, c_free, &cnt };
            bzon_buffer out = { 0 };
            out.alloc = &al;
            bzon_status st;
            bzon_encode_opts zo = { BZON_ENC_COMPRESS, -1, 0, 0 };
            static bzon_buffer zsample, vsample;
            if (which == 0) {
                st = bzon_encode_json(a, jtext, jlen, &zo, &out, NULL);
                if (st == BZON_OK && !zsample.size) bzon_buf_append(&zsample, out.data, out.size);
            } else if (which == 1) {
                st = bzon_encode(va, o, NULL, &out, NULL);
                if (st == BZON_OK && !vsample.size) bzon_buf_append(&vsample, out.data, out.size);
            } else if (which == 2) {
                st = bzon_decode_json(a, zsample.data, zsample.size, NULL, 0, &out, NULL);
            } else {
                bzon_doc *dd;
                bzon_value *v;
                st = bzon_decode(va, vsample.data, vsample.size, NULL, &al, &dd, &v, NULL);
                if (st == BZON_OK) bzon_doc_free(dd);
            }
            if (st == BZON_OK) done = true;
            else {
                CHECK_EQ(st, BZON_E_NOMEM);
                CHECK_EQ(out.size, 0);
            }
            bzon_buffer_free(&out);
            CHECK_EQ(cnt.live, 0);
            if (which == 3 && done) {
                bzon_buffer_free(&zsample);
                bzon_buffer_free(&vsample);
            }
        }
        CHECK(done);
    }
    bzon_doc_free(d);
    bzon_almanac_free(va);
    bzon_almanac_free(a);
    free(atext);
    free(jtext);
}
#endif

int main(void) {
    RUN(test_handmade_value);
    RUN(test_value_compression);
    RUN(test_container);
#ifdef BZON_HAVE_ZLIB
    RUN(test_corruption);
    RUN(test_size_limit);
    RUN(test_oom);
#endif
    return TEST_EXIT();
}
