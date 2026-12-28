/*
 * Writes the seed corpora for the fuzz targets:
 *   make_corpus SOURCE_DIR OUT_DIR
 * OUT_DIR/container (fuzz_decode, fuzz_reader), encode, almanac_json, bzal, bzj_parse.
 */
#include "fuzz.h"

#include <errno.h>
#include <sys/stat.h>

static const char *g_src;

static char *slurp(const char *rel, size_t *len) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", g_src, rel);
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "make_corpus: cannot open %s\n", path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) exit(1);
    fclose(f);
    buf[n] = '\0';
    *len = (size_t)n;
    return buf;
}

static void put(const char *dir, const char *name, uint8_t sel, bool with_sel, const void *d, size_t n) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "make_corpus: cannot write %s\n", path);
        exit(1);
    }
    if (with_sel) fputc(sel, f);
    if (n) fwrite(d, 1, n, f);
    fclose(f);
}

static void mkdir_p(const char *path) {
    if (mkdir(path, 0777) != 0 && errno != EEXIST) {
        fprintf(stderr, "make_corpus: cannot create %s\n", path);
        exit(1);
    }
}

/* Documents, and the almanac (fz_almanac index) each belongs to. */
static const struct { const char *file; unsigned alm; } docs[] = {
    { "samples/employees.json", 0 },
    { "samples/bios.json", 1 },
    { "fuzz/docs/scene.json", 2 },
    { "fuzz/docs/features_full.json", 3 },
    { "fuzz/docs/features_min.json", 3 },
    { "fuzz/docs/features_edge.json", 3 },
    { "fuzz/docs/wide.json", 4 },
    { "tests/data/atlas.json", 5 },
    { "fuzz/docs/atlas_min.json", 5 },
    { "tests/data/registry.json", 6 },
    { "fuzz/docs/registry_min.json", 6 },
};

static const char *const almanacs[] = {
    "samples/employees.almanac.json", "samples/bios.almanac.json", "tests/data/scene.almanac.json",
    "fuzz/almanacs/features.almanac.json", "fuzz/almanacs/wide.almanac.json",
    "tests/data/collide.almanac.json", "tests/data/enum_shared.almanac.json",
    "tests/data/atlas.almanac.json", "tests/data/registry.almanac.json",
};

static const char *const json_snippets[] = {
    "", "null", "[]", "{}", "[1, -1, 1.5, -0.0, 1e300, 18446744073709551615, -9223372036854775808]",
    "{\"a\": {\"b\": [true, false, null]}, \"a\": \"dup\"}", "\"\\u00e9\\ud83d\\ude00\\n\\\\\"",
    "[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]",
};

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: make_corpus SOURCE_DIR OUT_DIR\n");
        return 2;
    }
    g_src = argv[1];
    const char *out = argv[2];
    char dir[1024];
    mkdir_p(out);
    const char *subdirs[] = { "container", "encode", "almanac_json", "bzal", "json_parse" };
    for (int i = 0; i < 5; i++) {
        snprintf(dir, sizeof dir, "%s/%s", out, subdirs[i]);
        mkdir_p(dir);
    }

    /* Containers: every document, in several encodings. */
    static const struct { uint32_t flags; uint8_t sel; const char *tag; } variants[] = {
        { 0, 0x00, "plain" },
        { BZON_ENC_NO_CHECKSUM, 0x08, "nocrc" },
        { BZON_ENC_COMPRESS, 0x00, "z" },
        { BZON_ENC_NO_VALUE_COMPRESSION, 0x08, "novz" },
    };
    for (size_t i = 0; i < sizeof docs / sizeof docs[0]; i++) {
        size_t len;
        char *json = slurp(docs[i].file, &len);
        const bzon_almanac *a = fz_almanac(docs[i].alm);
        for (size_t v = 0; v < sizeof variants / sizeof variants[0]; v++) {
            bzon_encode_opts eo = { variants[v].flags, -1, 0, 0 };
            bzon_buffer b = { 0 };
            bzon_error e;
            if (bzon_encode_json(a, json, len, &eo, &b, &e) != BZON_OK) {
                if (e.status == BZON_E_UNSUPPORTED) continue;   /* no zlib */
                fprintf(stderr, "make_corpus: %s: %s at %s\n", docs[i].file, e.message, e.path);
                return 1;
            }
            char name[64];
            snprintf(name, sizeof name, "doc%zu-%s", i, variants[v].tag);
            snprintf(dir, sizeof dir, "%s/container", out);
            put(dir, name, (uint8_t)(docs[i].alm | variants[v].sel), true, b.data, b.size);
            bzon_buffer_free(&b);
        }
        snprintf(dir, sizeof dir, "%s/encode", out);
        char name[64];
        snprintf(name, sizeof name, "doc%zu", i);
        put(dir, name, (uint8_t)docs[i].alm, true, json, len);
        snprintf(name, sizeof name, "doc%zu-z", i);
        put(dir, name, (uint8_t)(docs[i].alm | 0x08), true, json, len);
        snprintf(dir, sizeof dir, "%s/json_parse", out);
        snprintf(name, sizeof name, "doc%zu", i);
        put(dir, name, 0, false, json, len);
        free(json);
    }
    for (size_t i = 0; i < sizeof json_snippets / sizeof json_snippets[0]; i++) {
        char name[64];
        snprintf(name, sizeof name, "snippet%zu", i);
        snprintf(dir, sizeof dir, "%s/json_parse", out);
        put(dir, name, 0, false, json_snippets[i], strlen(json_snippets[i]));
    }

    /* Almanacs, as JSON and as .bzal files. */
    for (size_t i = 0; i < sizeof almanacs / sizeof almanacs[0]; i++) {
        size_t len;
        char *json = slurp(almanacs[i], &len);
        char name[64];
        snprintf(name, sizeof name, "almanac%zu", i);
        snprintf(dir, sizeof dir, "%s/almanac_json", out);
        put(dir, name, 0, false, json, len);
        bzon_almanac *a = NULL;
        if (bzon_almanac_from_json(json, len, NULL, &a, NULL) != BZON_OK) return 1;
        bzon_buffer b = { 0 };
        if (bzon_almanac_save(a, &b) != BZON_OK) return 1;
        snprintf(dir, sizeof dir, "%s/bzal", out);
        put(dir, name, 0, false, b.data, b.size);
        bzon_buffer_free(&b);
        bzon_almanac_free(a);
        free(json);
    }
    return 0;
}
