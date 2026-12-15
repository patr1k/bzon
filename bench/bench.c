/*
 * bzon_bench: encode/decode throughput and random-access latency, compared with JSON.
 *
 * Four generated datasets (deterministic, so runs are comparable):
 *   records  nested employee records with many short strings (samples/employees)
 *   bios     flat records with longer text, an enum and a float (samples/bios)
 *   series   a few long arrays of sampled f32 values (research data)
 *   assets   binary payloads with metadata; base64 in JSON (game assets)
 *
 * The JSON baseline is libbzon's own JSON parser and writer (a DOM parser: JSON text to a
 * tree of values). See docs/BENCHMARKS.md for how to read the results.
 *
 * Usage: bzon_bench [--quick] [--scale F] [--time SEC] [--reps N] [--only NAME,...]
 *                   [--markdown] [--save DIR]
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200112L
#endif

#include "bzon.h"
#include "util.h"   /* bzon_base64_*: the JSON side decodes base64 the same way */

#include "alm_bench_assets.h"
#include "alm_bench_bios.h"
#include "alm_bench_employees.h"
#include "alm_bench_series.h"

#ifdef BZON_HAVE_ZLIB
#include <zlib.h>
#endif

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* ------------------------------------------------------------------------ */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------ */

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
static _Noreturn void fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("bzon_bench: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

static void check(bzon_status st, const char *what, const bzon_error *err) {
    if (st == BZON_OK) return;
    if (err && err->message[0])
        fail("%s: %s (at %s)", what, err->message, err->path[0] ? err->path : "/");
    fail("%s: %s", what, bzon_status_str(st));
}

static double now(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

/* Results feed this, so the compiler can't drop the work being timed. */
static volatile uint64_t g_sink;

/* splitmix64 */
typedef struct rng { uint64_t s; } rng;
static uint64_t rnd(rng *r) {
    uint64_t z = (r->s += 0x9E3779B97F4A7C15u);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
    return z ^ (z >> 31);
}
static uint32_t rnd_below(rng *r, uint32_t n) { return (uint32_t)(rnd(r) % n); }
static double rnd_unit(rng *r) { return (double)(rnd(r) >> 11) * 0x1.0p-53; }
#define PICK(r, list) (list[rnd_below(r, (uint32_t)(sizeof list / sizeof list[0]))])

static bzon_value *str_value(bzon_doc *d, const char *s) { return bzon_new_string(d, s, strlen(s)); }

static void set(bzon_value *obj, const char *key, bzon_value *v) {
    if (!v || bzon_object_set(obj, key, v) != BZON_OK) fail("out of memory building data");
}
static void push(bzon_value *arr, bzon_value *v) {
    if (!v || bzon_array_push(arr, v) != BZON_OK) fail("out of memory building data");
}
static void set_str(bzon_value *obj, bzon_doc *d, const char *key, const char *s) { set(obj, key, str_value(d, s)); }

static void date(rng *r, char out[11]) {
    snprintf(out, 11, "%04u-%02u-%02u", 2020u + rnd_below(r, 8), 1u + rnd_below(r, 12), 1u + rnd_below(r, 28));
}

/* ------------------------------------------------------------------------ */
/* Datasets                                                                  */
/* ------------------------------------------------------------------------ */

/* One random-access target: a JSON pointer and the same path as steps, for chained
 * lookups by key name or by key id. A step with key == NULL is an array index. */
typedef struct step { const char *key; uint16_t key_id; uint64_t index; } step;
typedef struct target { char pointer[64]; step steps[6]; unsigned n; } target;

static void add_index(target *t, uint64_t i) {
    t->steps[t->n++] = (step){ NULL, 0, i };
    size_t len = strlen(t->pointer);
    snprintf(t->pointer + len, sizeof t->pointer - len, "/%llu", (unsigned long long)i);
}
static void add_key(target *t, const char *key, unsigned key_id) {
    t->steps[t->n++] = (step){ key, (uint16_t)key_id, 0 };
    size_t len = strlen(t->pointer);
    snprintf(t->pointer + len, sizeof t->pointer - len, "/%s", key);
}

typedef struct dataset {
    const char *name;
    const char *what;        /* printf format taking the item count */
    bzon_status (*load)(bzon_almanac **out);
    size_t items;            /* item count at --scale 1 */
    bzon_value *(*generate)(bzon_doc *d, rng *r, size_t items);
    void (*make_target)(rng *r, size_t items, target *t);
    bool base64_leaf;        /* the looked-up value is a blob: base64 text in JSON */
    const char *leaf;        /* what a lookup reads, for the report */
} dataset;

/* records: samples/employees.almanac.json */
static const char *const first_names[] = {
    "Jodi", "Tony", "Maria", "Ahmed", "Chen", "Olga", "Kwame", "Lucia", "Ravi", "Ingrid",
    "Tomás", "Yuki", "Fatima", "Noah", "Amara", "Pavel", "Sofia", "Diego", "Hana", "Liam" };
static const char *const last_names[] = {
    "Reyes", "Nielsen", "Okafor", "Kowalski", "Tanaka", "Haddad", "Johansson", "Moreau",
    "Singh", "García", "Novak", "Achebe", "Lindqvist", "Rossi", "Kim", "Murphy" };
static const char *const positions[] = {
    "Pathologist", "Software Engineer", "Data Scientist", "Product Manager", "Designer",
    "Accountant", "Technical Writer", "Site Reliability Engineer", "Analyst", "Recruiter" };
static const char *const words[] = {
    "cultivate", "synergize", "leverage", "streamline", "orchestrate", "asynchronous",
    "scalable", "platform", "initiative", "functionality", "pipeline", "dashboard",
    "migration", "integration", "infrastructure", "analytics", "framework", "roadmap",
    "deploy", "optimize", "B2C", "real-time", "distributed", "holistic" };
static const char *const techs[] = {
    "Kubernetes", "PyTorch", "Pandas", "Java", "TensorFlow", "Rust", "PostgreSQL", "React",
    "Go", "Kafka", "Terraform", "Swift", "C++", "Redis" };
static const char *const statuses[] = { "Pending", "In Progress", "Completed" };

static void phrase(rng *r, char *out, size_t cap, unsigned n) {
    size_t len = 0;
    out[0] = 0;
    for (unsigned i = 0; i < n && len + 1 < cap; i++) {
        const char *w = PICK(r, words);
        int k = snprintf(out + len, cap - len, "%s%c%s", i ? " " : "", w[0] & ~0x20, w + 1);
        if (k < 0 || (size_t)k >= cap - len) break;
        len += (size_t)k;
    }
}

static bzon_value *gen_records(bzon_doc *d, rng *r, size_t items) {
    bzon_value *root = bzon_new_array(d);
    char buf[160], name[64];
    for (size_t i = 0; i < items; i++) {
        bzon_value *rec = bzon_new_object(d), *e = bzon_new_object(d), *dep = bzon_new_object(d);
        snprintf(buf, sizeof buf, "E%06zu", i + 1);
        set_str(e, d, "id", buf);
        snprintf(name, sizeof name, "%s %s", PICK(r, first_names), PICK(r, last_names));
        set_str(e, d, "name", name);
        set_str(e, d, "position", PICK(r, positions));
        snprintf(buf, sizeof buf, "D%03u", rnd_below(r, 1000));
        set_str(dep, d, "id", buf);
        phrase(r, buf, sizeof buf, 1);
        set_str(dep, d, "name", buf);
        if (rnd_below(r, 10) < 8) {
            bzon_value *m = bzon_new_object(d);
            snprintf(buf, sizeof buf, "M%04u", rnd_below(r, 10000));
            set_str(m, d, "id", buf);
            snprintf(name, sizeof name, "%s %s", PICK(r, first_names), PICK(r, last_names));
            set_str(m, d, "name", name);
            if (rnd_below(r, 2)) {
                bzon_value *c = bzon_new_object(d);
                snprintf(buf, sizeof buf, "user%u@example.net", rnd_below(r, 100000));
                set_str(c, d, "email", buf);
                snprintf(buf, sizeof buf, "%03u.%03u.%04u", rnd_below(r, 1000), rnd_below(r, 1000), rnd_below(r, 10000));
                set_str(c, d, "phone", buf);
                set(m, "contact", c);
            }
            set(dep, "manager", m);
        }
        set(e, "department", dep);
        bzon_value *projects = bzon_new_array(d);
        for (unsigned p = rnd_below(r, 4); p > 0; p--) {
            bzon_value *pr = bzon_new_object(d), *tasks = bzon_new_array(d);
            snprintf(buf, sizeof buf, "P%04u", rnd_below(r, 10000));
            set_str(pr, d, "projectId", buf);
            phrase(r, buf, sizeof buf, 3);
            set_str(pr, d, "projectName", buf);
            date(r, buf);
            set_str(pr, d, "startDate", buf);
            for (unsigned t = rnd_below(r, 5); t > 0; t--) {
                bzon_value *task = bzon_new_object(d), *det = bzon_new_object(d), *tech = bzon_new_array(d);
                snprintf(buf, sizeof buf, "T%03u", rnd_below(r, 1000));
                set_str(task, d, "taskId", buf);
                phrase(r, buf, sizeof buf, 3);
                set_str(task, d, "title", buf);
                const char *status = PICK(r, statuses);
                set_str(task, d, "status", status);
                set(det, "hoursSpent", bzon_new_int(d, rnd_below(r, 200)));
                for (unsigned k = rnd_below(r, 5); k > 0; k--) push(tech, str_value(d, PICK(r, techs)));
                set(det, "technologiesUsed", tech);
                date(r, buf);
                set_str(det, d, status[0] == 'C' ? "completionDate" : "expectedCompletion", buf);
                set(task, "details", det);
                push(tasks, task);
            }
            set(pr, "tasks", tasks);
            push(projects, pr);
        }
        set(e, "projects", projects);
        set(rec, "employee", e);
        push(root, rec);
    }
    return root;
}

static void target_records(rng *r, size_t items, target *t) {
    add_index(t, rnd_below(r, (uint32_t)items));
    add_key(t, "employee", ALM_BENCH_EMPLOYEES_KEY_EMPLOYEE);
    add_key(t, "department", ALM_BENCH_EMPLOYEES_KEY_EMPLOYEE_DEPARTMENT);
    add_key(t, "name", ALM_BENCH_EMPLOYEES_KEY_EMPLOYEE_DEPARTMENT_NAME);
}

/* bios: samples/bios.almanac.json */
static const char *const languages[] = {
    "Bosnian", "Galician", "Hindi", "Icelandic", "Maltese", "Sesotho sa Leboa", "Setswana",
    "Sindhi", "Uyghur", "isiZulu" };
static const char *const lorem[] = {
    "Donec lobortis eleifend condimentum.", "Cras dictum dolor lacinia lectus vehicula rutrum.",
    "Maecenas quis nisi nunc.", "Nam tristique feugiat est vitae mollis.",
    "Aliquam sollicitudin ante ligula, eget malesuada nibh efficitur et.",
    "Pellentesque massa sem, scelerisque sit amet odio id, cursus tempor urna.",
    "Etiam congue dignissim volutpat.", "Vestibulum pharetra libero et velit gravida euismod.",
    "Quisque mauris ligula, efficitur porttitor sodales ac, lacinia non ex.",
    "Fusce eu ultrices elit, vel posuere neque." };

static bzon_value *gen_bios(bzon_doc *d, rng *r, size_t items) {
    bzon_value *root = bzon_new_array(d);
    char name[64], id[17], bio[1024];
    for (size_t i = 0; i < items; i++) {
        bzon_value *o = bzon_new_object(d);
        snprintf(name, sizeof name, "%s %s", PICK(r, first_names), PICK(r, last_names));
        set_str(o, d, "name", name);
        set_str(o, d, "language", PICK(r, languages));
        for (int k = 0; k < 16; k++) id[k] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"[rnd_below(r, 36)];
        id[16] = 0;
        set_str(o, d, "id", id);
        size_t len = 0;
        for (unsigned s = 2 + rnd_below(r, 5); s > 0; s--) {
            const char *sentence = PICK(r, lorem);
            len += (size_t)snprintf(bio + len, sizeof bio - len, "%s%s", len ? " " : "", sentence);
        }
        set(o, "bio", bzon_new_string(d, bio, len));
        set(o, "version", bzon_new_float(d, (double)(100 + rnd_below(r, 900)) / 100.0));
        push(root, o);
    }
    return root;
}

static void target_bios(rng *r, size_t items, target *t) {
    add_index(t, rnd_below(r, (uint32_t)items));
    add_key(t, "bio", ALM_BENCH_BIOS_KEY_BIO);
}

/* series: bench/almanacs/series.almanac.json. `items` is the number of samples per
 * channel; there are 64 channels. Values have four decimals, as a sensor would give. */
#define SERIES_CHANNELS 64u
static const char *const units[] = { "V", "A", "K", "Pa", "m/s2" };

static bzon_value *gen_series(bzon_doc *d, rng *r, size_t items) {
    bzon_value *root = bzon_new_object(d), *channels = bzon_new_array(d);
    char buf[32];
    set_str(root, d, "session", "bench-2026-12-15T09:00:00Z");
    set(root, "start", bzon_new_float(d, 1765789200.25));
    for (unsigned c = 0; c < SERIES_CHANNELS; c++) {
        bzon_value *ch = bzon_new_object(d), *samples = bzon_new_array(d);
        snprintf(buf, sizeof buf, "ch%02u", c);
        set_str(ch, d, "name", buf);
        set_str(ch, d, "unit", PICK(r, units));
        set(ch, "rate", bzon_new_float(d, 1000.0 * (1 + c % 4)));
        if (c % 2) set(ch, "gain", bzon_new_float(d, 0.5 * (1 + c % 8)));
        double phase = rnd_unit(r) * 6.283185307179586, freq = 1.0 + c, noise = 0.02 * (1 + c % 3);
        for (size_t i = 0; i < items; i++) {
            double v = sin(phase + freq * (double)i / (double)items * 6.283185307179586) + noise * (rnd_unit(r) - 0.5);
            push(samples, bzon_new_float(d, round(v * 1e4) / 1e4));
        }
        set(ch, "samples", samples);
        push(channels, ch);
    }
    set(root, "channels", channels);
    return root;
}

static void target_series(rng *r, size_t items, target *t) {
    add_key(t, "channels", ALM_BENCH_SERIES_KEY_CHANNELS);
    add_index(t, rnd_below(r, SERIES_CHANNELS));
    add_key(t, "samples", ALM_BENCH_SERIES_KEY_CHANNELS_SAMPLES);
    add_index(t, rnd_below(r, (uint32_t)items));
}

/* assets: bench/almanacs/assets.almanac.json. Payloads look like the real thing to
 * zlib: smooth textures with noise, float vertex data, and noisy sound. */
static const char *const kinds[] = { "texture", "mesh", "sound" };
static const char *const asset_tags[] = { "ui", "level1", "level2", "boss", "hd", "lod0", "lod1", "loop", "sfx" };

static bzon_value *gen_assets(bzon_doc *d, rng *r, size_t items) {
    bzon_value *root = bzon_new_array(d);
    size_t cap = 128 * 128 * 4;
    uint8_t *buf = malloc(cap);
    if (!buf) fail("out of memory");
    char name[64];
    for (size_t i = 0; i < items; i++) {
        bzon_value *o = bzon_new_object(d), *tags = bzon_new_array(d);
        unsigned kind = rnd_below(r, 3);
        size_t n = 0;
        snprintf(name, sizeof name, "%s/%s_%04zu.%s", kinds[kind], PICK(r, words), i,
                 kind == 0 ? "tex" : kind == 1 ? "mesh" : "pcm");
        set_str(o, d, "name", name);
        set_str(o, d, "kind", kinds[kind]);
        if (kind == 0) {
            unsigned w = 32u << rnd_below(r, 3), h = 32u << rnd_below(r, 3);
            set(o, "width", bzon_new_uint(d, w));
            set(o, "height", bzon_new_uint(d, h));
            for (unsigned y = 0; y < h; y++)
                for (unsigned x = 0; x < w; x++)
                    for (unsigned k = 0; k < 4; k++)
                        buf[n++] = (uint8_t)(k == 3 ? 255u : x * (k + 1) + y * (3 - k) + rnd_below(r, 8));
        } else if (kind == 1) {
            size_t verts = 512u << rnd_below(r, 4);
            for (size_t v = 0; v < verts * 3 && n + 4 <= cap; v++) {
                float f = (float)(sin((double)v * 0.01) * 10.0 + rnd_unit(r) * 0.1);
                memcpy(buf + n, &f, 4);
                n += 4;
            }
        } else {
            size_t samples = 4096u << rnd_below(r, 3);
            for (size_t s = 0; s < samples && n + 2 <= cap; s++) {
                int v = (int)(sin((double)s * 0.05) * 12000.0) + (int)rnd_below(r, 2000) - 1000;
                buf[n++] = (uint8_t)(v & 0xff);
                buf[n++] = (uint8_t)((v >> 8) & 0xff);
            }
        }
        for (unsigned k = rnd_below(r, 4); k > 0; k--) push(tags, str_value(d, PICK(r, asset_tags)));
        set(o, "tags", tags);
        set(o, "data", bzon_new_blob(d, buf, n));
        push(root, o);
    }
    free(buf);
    return root;
}

static void target_assets(rng *r, size_t items, target *t) {
    add_index(t, rnd_below(r, (uint32_t)items));
    add_key(t, "data", ALM_BENCH_ASSETS_KEY_DATA);
}

static const dataset datasets[] = {
    { "records", "%zu nested employee records", alm_bench_employees_load, 12000,
      gen_records, target_records, false, "/i/employee/department/name (string)" },
    { "bios", "%zu flat records with text, an enum and an f32", alm_bench_bios_load, 30000,
      gen_bios, target_bios, false, "/i/bio (string, ~200 bytes)" },
    { "series", "64 channels x %zu f32 samples", alm_bench_series_load, 16384,
      gen_series, target_series, false, "/channels/c/samples/i (f32)" },
    { "assets", "%zu binary assets (textures, meshes, sounds)", alm_bench_assets_load, 400,
      gen_assets, target_assets, true, "/i/data (blob, 4-64 KiB, copied out)" },
};
#define DATASET_COUNT (sizeof datasets / sizeof datasets[0])

/* ------------------------------------------------------------------------ */
/* Timing                                                                    */
/* ------------------------------------------------------------------------ */

static double g_slice = 0.1;   /* seconds per repetition */
static int g_reps = 5;
static bool g_markdown;
static const char *g_save_dir;   /* --save: write each dataset's files here */

/* Best time per call over g_reps repetitions of `iters` calls each, with `iters` grown
 * until one repetition takes g_slice. The first repetition is the calibration run. */
static double measure(void (*fn)(void *ctx, size_t iters), void *ctx) {
    size_t iters = 1;
    double t;
    for (;;) {
        double t0 = now();
        fn(ctx, iters);
        t = now() - t0;
        if (t >= g_slice || iters >= ((size_t)1 << 40)) break;
        double want = t > 0 ? (double)iters * g_slice / t * 1.1 : (double)iters * 10;
        size_t next = want > (double)iters * 10 ? iters * 10 : (size_t)want + 1;
        iters = next > iters ? next : iters + 1;
    }
    double best = t / (double)iters;
    for (int rep = 1; rep < g_reps; rep++) {
        double t0 = now();
        fn(ctx, iters);
        t = (now() - t0) / (double)iters;
        if (t < best) best = t;
    }
    return best;
}

static const char *fmt_time(double s, char buf[24]) {
    if (s < 1e-6)      snprintf(buf, 24, "%.0f ns", s * 1e9);
    else if (s < 1e-3) snprintf(buf, 24, "%.2f us", s * 1e6);
    else if (s < 1)    snprintf(buf, 24, "%.2f ms", s * 1e3);
    else               snprintf(buf, 24, "%.2f s", s);
    return buf;
}

static const char *fmt_size(size_t n, char buf[24]) {
    if (n < 10000) snprintf(buf, 24, "%zu B", n);
    else if (n < 10000000) snprintf(buf, 24, "%.1f KB", (double)n / 1e3);
    else snprintf(buf, 24, "%.1f MB", (double)n / 1e6);
    return buf;
}

static void table_head(const char *title, const char *c2, const char *c3, const char *c4) {
    if (g_markdown) printf("\n| %s | %s | %s | %s |\n|---|--:|--:|--:|\n", title, c2, c3, c4);
    else printf("\n  %-44s %12s %12s %10s\n", title, c2, c3, c4);
}

/* One result row: time per operation, throughput over `bytes` (0: none), and the
 * speed-up over `base` (0: none). */
static void row(const char *name, double t, size_t bytes, double base) {
    char tb[24], mb[24] = "", xb[24] = "";
    fmt_time(t, tb);
    if (bytes) snprintf(mb, sizeof mb, "%.0f MB/s", (double)bytes / t / 1e6);
    if (base > 0) {
        double x = base / t;
        if (x >= 100) snprintf(xb, sizeof xb, "%.0fx", x);
        else snprintf(xb, sizeof xb, "%.*fx", x >= 10 ? 1 : 2, x);
    }
    if (g_markdown) printf("| %s | %s | %s | %s |\n", name, tb, mb, xb);
    else printf("  %-44s %12s %12s %10s\n", name, tb, mb, xb);
    fflush(stdout);
}

/* ------------------------------------------------------------------------ */
/* The benchmarks                                                            */
/* ------------------------------------------------------------------------ */

#define TARGETS 4096u

typedef struct ctx {
    const dataset *ds;
    const bzon_almanac *a;
    bzon_value *tree;
    bzon_buffer json, stored, zipped, raw_values;   /* raw_values: --no-value-compression */
    target *targets;
    bzon_reader *reader;        /* open on `stored`, validated */
    bzon_doc *json_doc;
    bzon_value *json_tree;      /* `json` parsed */
    const bzon_buffer *in;      /* the container for the current benchmark */
    bzon_encode_opts enc;
    bzon_decode_opts dec;
    uint8_t *scratch;
    size_t scratch_size;
} ctx;

/* Read a looked-up value as an application would: a string's bytes (zero-copy), a
 * number, or a blob copied out (inflated if stored compressed). */
static uint64_t read_leaf(ctx *x, bzon_cursor c) {
    const char *s;
    size_t len;
    double dv;
    switch (bzon_cursor_type(c)) {
    case BZON_STRING:
        if (bzon_cursor_string(c, &s, &len) != BZON_OK) fail("string lookup failed");
        return len + (uint8_t)s[0];
    case BZON_BLOB: {
        const void *p;
        bzon_status st = bzon_cursor_blob(c, &p, &len);
        if (st == BZON_E_COMPRESSED) {
            uint64_t n;
            if (bzon_cursor_data_size(c, &n) != BZON_OK || n > x->scratch_size ||
                bzon_cursor_data_copy(c, x->scratch, x->scratch_size) != BZON_OK)
                fail("blob copy failed");
            return n + x->scratch[n / 2];
        }
        if (st != BZON_OK) fail("blob lookup failed");
        if (len > x->scratch_size) fail("blob too large");
        memcpy(x->scratch, p, len);
        return len + x->scratch[len / 2];
    }
    default:
        if (bzon_cursor_double(c, &dv) != BZON_OK) fail("number lookup failed");
        return (uint64_t)llround(dv * 1e4);
    }
}

/* The same from the JSON tree; a blob is base64 text there and is decoded. */
static uint64_t read_tree_leaf(ctx *x, const bzon_value *v) {
    size_t len;
    const char *s;
    switch (bzon_value_kind(v)) {
    case BZON_KIND_STRING:
        s = bzon_value_string(v, &len);
        if (x->ds->base64_leaf) {
            size_t n;
            if (!bzon_base64_decoded_len(s, len, &n) || n > x->scratch_size) fail("bad base64");
            bzon_base64_decode(s, len, x->scratch);
            return n + x->scratch[n / 2];
        }
        return len + (uint8_t)s[0];
    case BZON_KIND_FLOAT: case BZON_KIND_INT: case BZON_KIND_UINT:
        return (uint64_t)llround(bzon_value_float(v) * 1e4);
    default:
        fail("unexpected value in the JSON tree");
    }
}

static const bzon_value *tree_lookup(const bzon_value *v, const target *t) {
    for (unsigned i = 0; i < t->n && v; i++)
        v = t->steps[i].key ? bzon_object_get(v, t->steps[i].key) : bzon_array_get(v, (size_t)t->steps[i].index);
    if (!v) fail("lookup of %s failed in the JSON tree", t->pointer);
    return v;
}

static bzon_cursor path_lookup(bzon_cursor c, const target *t) {
    bzon_cursor out;
    if (bzon_cursor_path(c, t->pointer, &out) != BZON_OK) fail("lookup of %s failed", t->pointer);
    return out;
}

/* --- whole-document operations --- */

static void b_json_parse(void *p, size_t iters) {
    ctx *x = p;
    for (size_t i = 0; i < iters; i++) {
        bzon_doc *d = bzon_doc_new(NULL);
        bzon_value *v;
        check(bzon_json_parse((const char *)x->json.data, x->json.size, d, &v, NULL), "json parse", NULL);
        g_sink += bzon_value_count(v);
        /* bzon decodes blobs to bytes; from JSON they need base64 decoding as well. */
        if (x->ds->base64_leaf)
            for (size_t k = 0, n = bzon_value_count(v); k < n; k++)
                g_sink += read_tree_leaf(x, bzon_object_get(bzon_array_get(v, k), "data"));
        bzon_doc_free(d);
    }
}

static void b_json_write(void *p, size_t iters) {
    ctx *x = p;
    for (size_t i = 0; i < iters; i++) {
        bzon_buffer b = { 0 };
        check(bzon_json_write(x->tree, 0, &b, NULL), "json write", NULL);
        g_sink += b.size;
        bzon_buffer_free(&b);
    }
}

static void b_encode(void *p, size_t iters) {
    ctx *x = p;
    for (size_t i = 0; i < iters; i++) {
        bzon_buffer b = { 0 };
        check(bzon_encode(x->a, x->tree, &x->enc, &b, NULL), "encode", NULL);
        g_sink += b.size;
        bzon_buffer_free(&b);
    }
}

static void b_encode_json(void *p, size_t iters) {
    ctx *x = p;
    for (size_t i = 0; i < iters; i++) {
        bzon_buffer b = { 0 };
        check(bzon_encode_json(x->a, (const char *)x->json.data, x->json.size, &x->enc, &b, NULL),
              "encode json", NULL);
        g_sink += b.size;
        bzon_buffer_free(&b);
    }
}

static void b_decode(void *p, size_t iters) {
    ctx *x = p;
    for (size_t i = 0; i < iters; i++) {
        bzon_doc *d;
        bzon_value *v;
        check(bzon_decode(x->a, x->in->data, x->in->size, &x->dec, NULL, &d, &v, NULL), "decode", NULL);
        g_sink += bzon_value_count(v);
        bzon_doc_free(d);
    }
}

static void b_decode_json(void *p, size_t iters) {
    ctx *x = p;
    for (size_t i = 0; i < iters; i++) {
        bzon_buffer b = { 0 };
        check(bzon_decode_json(x->a, x->in->data, x->in->size, &x->dec, 0, &b, NULL), "decode json", NULL);
        g_sink += b.size;
        bzon_buffer_free(&b);
    }
}

static void b_open(void *p, size_t iters) {
    ctx *x = p;
    for (size_t i = 0; i < iters; i++) {
        bzon_reader *r;
        check(bzon_reader_open(x->a, x->in->data, x->in->size, &x->dec, NULL, &r, NULL), "open", NULL);
        g_sink += bzon_cursor_count(bzon_root(r));
        bzon_reader_close(r);
    }
}

/* Visit every value with cursors, reading each scalar, string and blob; values stored
 * compressed are copied out (inflated). */
static uint64_t walk(ctx *x, bzon_cursor c) {
    if (bzon_cursor_is_null(c)) return 1;
    uint64_t h = 0, u;
    int64_t s;
    double dv;
    bool b;
    uint32_t e;
    const char *str;
    size_t len;
    switch (bzon_cursor_type(c)) {
    case BZON_ARRAY: case BZON_OBJECT: {
        bzon_iter it = bzon_iter_begin(c);
        bzon_cursor v;
        while (bzon_iter_next(&it, NULL, &v)) h += walk(x, v);
        if (bzon_iter_status(&it) != BZON_OK) fail("walk failed");
        return h;
    }
    case BZON_STRING: case BZON_BLOB:
        if (!bzon_cursor_is_compressed(c)) {
            const void *p;
            bzon_status st = bzon_cursor_type(c) == BZON_STRING ? bzon_cursor_string(c, &str, &len)
                                                                 : bzon_cursor_blob(c, &p, &len);
            if (st != BZON_OK) fail("walk failed");
            return len;
        }
        if (bzon_cursor_data_size(c, &u) != BZON_OK || u > x->scratch_size ||
            bzon_cursor_data_copy(c, x->scratch, x->scratch_size) != BZON_OK)
            fail("walk failed");
        return u + x->scratch[u / 2];
    case BZON_ENUM:
        if (bzon_cursor_enum(c, &e, NULL) != BZON_OK) fail("walk failed");
        return e;
    case BZON_BOOL:
        if (bzon_cursor_bool(c, &b) != BZON_OK) fail("walk failed");
        return b;
    case BZON_F16: case BZON_F32: case BZON_F64:
        if (bzon_cursor_double(c, &dv) != BZON_OK) fail("walk failed");
        return (uint64_t)(int64_t)dv;
    case BZON_U64:
        if (bzon_cursor_uint(c, &u) != BZON_OK) fail("walk failed");
        return u;
    default:
        if (bzon_cursor_int(c, &s) != BZON_OK) fail("walk failed");
        return (uint64_t)s;
    }
}

static void b_walk(void *p, size_t iters) {
    ctx *x = p;
    for (size_t i = 0; i < iters; i++) {
        bzon_reader *r;
        check(bzon_reader_open(x->a, x->in->data, x->in->size, &x->dec, NULL, &r, NULL), "open", NULL);
        g_sink += walk(x, bzon_root(r));
        bzon_reader_close(r);
    }
}

/* --- random access --- */

static void b_cold_json(void *p, size_t iters) {
    ctx *x = p;
    for (size_t i = 0; i < iters; i++) {
        bzon_doc *d = bzon_doc_new(NULL);
        bzon_value *v;
        check(bzon_json_parse((const char *)x->json.data, x->json.size, d, &v, NULL), "json parse", NULL);
        g_sink += read_tree_leaf(x, tree_lookup(v, &x->targets[i % TARGETS]));
        bzon_doc_free(d);
    }
}

static void b_cold_open(void *p, size_t iters) {
    ctx *x = p;
    for (size_t i = 0; i < iters; i++) {
        bzon_reader *r;
        check(bzon_reader_open(x->a, x->in->data, x->in->size, &x->dec, NULL, &r, NULL), "open", NULL);
        g_sink += read_leaf(x, path_lookup(bzon_root(r), &x->targets[i % TARGETS]));
        bzon_reader_close(r);
    }
}

static void b_tree(void *p, size_t iters) {
    ctx *x = p;
    for (size_t i = 0; i < iters; i++)
        g_sink += read_tree_leaf(x, tree_lookup(x->json_tree, &x->targets[i % TARGETS]));
}

static void b_path(void *p, size_t iters) {
    ctx *x = p;
    bzon_cursor root = bzon_root(x->reader);
    for (size_t i = 0; i < iters; i++)
        g_sink += read_leaf(x, path_lookup(root, &x->targets[i % TARGETS]));
}

static void b_chain(void *p, size_t iters, bool by_id) {
    ctx *x = p;
    bzon_cursor root = bzon_root(x->reader);
    for (size_t i = 0; i < iters; i++) {
        const target *t = &x->targets[i % TARGETS];
        bzon_cursor c = root;
        for (unsigned k = 0; k < t->n; k++) {
            const step *s = &t->steps[k];
            bzon_status st = !s->key ? bzon_cursor_index(c, s->index, &c)
                           : by_id   ? bzon_cursor_key_id(c, s->key_id, &c)
                                     : bzon_cursor_key(c, s->key, &c);
            if (st != BZON_OK) fail("lookup of %s failed: %s", t->pointer, bzon_status_str(st));
        }
        g_sink += read_leaf(x, c);
    }
}
static void b_keys(void *p, size_t iters) { b_chain(p, iters, false); }
static void b_key_ids(void *p, size_t iters) { b_chain(p, iters, true); }

/* ------------------------------------------------------------------------ */
/* Running a dataset                                                         */
/* ------------------------------------------------------------------------ */

static void encode_to(ctx *x, uint32_t flags, bzon_buffer *out) {
    bzon_error err;
    bzon_encode_opts o = { flags, -1, 0 };
    check(bzon_encode(x->a, x->tree, &o, out, &err), "encode", &err);
}

/* Decoding a container and encoding the result again must give the same bytes, and every
 * lookup must find the same value as in the JSON tree: the benchmarks measure real work. */
static void verify(ctx *x, const bzon_buffer *b, uint32_t flags) {
    bzon_error err;
    bzon_doc *d;
    bzon_value *v;
    bzon_buffer again = { 0 };
    bzon_decode_opts dec = { 0 };
    bzon_encode_opts enc = { flags, -1, 0 };
    dec.validate_utf8 = true;
    check(bzon_decode(x->a, b->data, b->size, &dec, NULL, &d, &v, &err), "verify: decode", &err);
    check(bzon_encode(x->a, v, &enc, &again, &err), "verify: encode", &err);
    if (again.size != b->size || memcmp(again.data, b->data, b->size) != 0)
        fail("%s: decoding and encoding again changed the container", x->ds->name);
    bzon_buffer_free(&again);
    bzon_doc_free(d);

    bzon_reader *r;
    check(bzon_reader_open(x->a, b->data, b->size, NULL, NULL, &r, &err), "verify: open", &err);
    for (unsigned i = 0; i < 64; i++) {
        const target *t = &x->targets[i];
        if (read_leaf(x, path_lookup(bzon_root(r), t)) != read_tree_leaf(x, tree_lookup(x->json_tree, t)))
            fail("%s: %s differs between the container and JSON", x->ds->name, t->pointer);
    }
    bzon_reader_close(r);
}

static void save(const char *name, const char *ext, const bzon_buffer *b) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s%s", g_save_dir, name, ext);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(b->data, 1, b->size, f) != b->size || fclose(f) != 0) fail("cannot write %s", path);
}

static void run(const dataset *ds, double scale) {
    ctx x = { 0 };
    x.ds = ds;
    bzon_almanac *alm;
    check(ds->load(&alm), "load almanac", NULL);
    x.a = alm;

    size_t items = (size_t)((double)ds->items * scale);
    if (items < 4) items = 4;
    rng r = { 0x62656E6368u };   /* "bench" */
    bzon_doc *doc = bzon_doc_new(NULL);
    if (!doc) fail("out of memory");
    x.tree = ds->generate(doc, &r, items);
    bzon_error err;
    check(bzon_json_write(x.tree, 0, &x.json, &err), "json write", &err);
    x.json_doc = bzon_doc_new(NULL);
    check(bzon_json_parse((const char *)x.json.data, x.json.size, x.json_doc, &x.json_tree, &err), "json parse", &err);
    encode_to(&x, 0, &x.stored);
    bool zlib = false;
#ifdef BZON_HAVE_ZLIB
    zlib = true;
    encode_to(&x, BZON_ENC_COMPRESS, &x.zipped);
    if (ds->base64_leaf) encode_to(&x, BZON_ENC_NO_VALUE_COMPRESSION, &x.raw_values);
#endif
    x.targets = calloc(TARGETS, sizeof *x.targets);
    x.scratch_size = 1u << 20;
    x.scratch = malloc(x.scratch_size);
    if (!x.targets || !x.scratch) fail("out of memory");
    for (unsigned i = 0; i < TARGETS; i++) ds->make_target(&r, items, &x.targets[i]);
    bzon_decode_opts val = { 0 };
    val.validate = true;
    check(bzon_reader_open(x.a, x.stored.data, x.stored.size, &val, NULL, &x.reader, &err), "open", &err);

    if (g_save_dir) {
        save(ds->name, ".json", &x.json);
        save(ds->name, ".bzon", &x.stored);
        if (zlib) save(ds->name, ".z.bzon", &x.zipped);
    }

    verify(&x, &x.stored, 0);
    if (zlib) verify(&x, &x.zipped, BZON_ENC_COMPRESS);
    if (x.raw_values.size) verify(&x, &x.raw_values, BZON_ENC_NO_VALUE_COMPRESSION);

    /* Sizes */
    char what[96], s1[24], s2[24];
    snprintf(what, sizeof what, ds->what, items);
    if (g_markdown) printf("\n### %s: %s\n\n", ds->name, what);
    else printf("\n== %s: %s ==\n", ds->name, what);
    size_t js = x.json.size;
    printf(g_markdown ? "Sizes: JSON %s" : "  sizes: JSON %s", fmt_size(js, s1));
#ifdef BZON_HAVE_ZLIB
    {
        uLongf zl = compressBound((uLong)js);
        Bytef *zb = malloc(zl);
        if (!zb || compress2(zb, &zl, x.json.data, (uLong)js, Z_DEFAULT_COMPRESSION) != Z_OK) fail("zlib failed");
        printf(", JSON+zlib %s", fmt_size((size_t)zl, s1));
        free(zb);
    }
#endif
    printf(", bzon %s (%.0f%%)", fmt_size(x.stored.size, s2), 100.0 * (double)x.stored.size / (double)js);
    if (zlib) printf(", bzon -z %s (%.0f%%)", fmt_size(x.zipped.size, s2), 100.0 * (double)x.zipped.size / (double)js);
    if (x.raw_values.size)
        printf(", bzon without value compression %s (%.0f%%)", fmt_size(x.raw_values.size, s2),
               100.0 * (double)x.raw_values.size / (double)js);
    printf("%s\n", g_markdown ? "." : "");

    /* Whole document: throughput is over the JSON text's size for every row, so rows
     * compare directly; the speed-up is over parsing (reading) or writing JSON. */
    table_head("read the whole document", "time", "JSON MB/s", "vs JSON");
    double parse = measure(b_json_parse, &x);
    row(ds->base64_leaf ? "JSON text -> tree, base64 decoded" : "JSON text -> tree (parse)", parse, js, parse);
    x.in = &x.stored;
    memset(&x.dec, 0, sizeof x.dec);
    row("bzon -> tree (decode, validates)", measure(b_decode, &x), js, parse);
    if (zlib) {
        x.in = &x.zipped;
        row("bzon -z -> tree", measure(b_decode, &x), js, parse);
        x.in = &x.stored;
    }
    row("bzon: open + visit every value (cursors)", measure(b_walk, &x), js, parse);
    x.dec.validate = true;
    row("bzon: open with full validation", measure(b_open, &x), js, parse);
    x.dec.validate = false;
    if (zlib) {
        x.in = &x.zipped;
        row("bzon -z: open (inflates)", measure(b_open, &x), js, parse);
        x.in = &x.stored;
    }
    row("bzon: open (no validation)", measure(b_open, &x), 0, 0);

    table_head("write the whole document", "time", "JSON MB/s", "vs JSON");
    double write = measure(b_json_write, &x);
    row("tree -> JSON text", write, js, write);
    x.enc = (bzon_encode_opts){ 0, -1, 0 };
    row("tree -> bzon (encode)", measure(b_encode, &x), js, write);
    if (zlib) {
        x.enc.flags = BZON_ENC_COMPRESS;
        row("tree -> bzon -z", measure(b_encode, &x), js, write);
        if (x.raw_values.size) {
            x.enc.flags = BZON_ENC_NO_VALUE_COMPRESSION;
            row("tree -> bzon, values stored", measure(b_encode, &x), js, write);
        }
        x.enc.flags = 0;
    }
    row("JSON text -> bzon (parse + encode)", measure(b_encode_json, &x), js, 0);
    row("bzon -> JSON text (decode_json)", measure(b_decode_json, &x), js, 0);

    /* Random access: one value at a random path, read as an application would. */
    char title[96];
    snprintf(title, sizeof title, "random access: %s", ds->leaf);
    table_head(title, "time", "", "vs JSON");
    double cold = measure(b_cold_json, &x);
    row("first value, JSON: parse + lookup", cold, 0, cold);
    row("first value, bzon: open + lookup", measure(b_cold_open, &x), 0, cold);
    x.dec.validate = true;
    row("first value, bzon: validated open + lookup", measure(b_cold_open, &x), 0, cold);
    x.dec.validate = false;
    if (zlib) {
        x.in = &x.zipped;
        row("first value, bzon -z: open + lookup", measure(b_cold_open, &x), 0, cold);
        x.in = &x.stored;
    }
    double tree = measure(b_tree, &x);
    row("next value, JSON tree lookup (parsed)", tree, 0, tree);
    row("next value, bzon cursor_path", measure(b_path, &x), 0, tree);
    row("next value, bzon cursor_key chain", measure(b_keys, &x), 0, tree);
    row("next value, bzon cursor_key_id chain", measure(b_key_ids, &x), 0, tree);
    if (x.raw_values.size) {
        bzon_reader *keep = x.reader;
        check(bzon_reader_open(x.a, x.raw_values.data, x.raw_values.size, &val, NULL, &x.reader, &err), "open", &err);
        row("next value, bzon key_id chain, values stored", measure(b_key_ids, &x), 0, tree);
        bzon_reader_close(x.reader);
        x.reader = keep;
    }

    bzon_reader_close(x.reader);
    free(x.targets);
    free(x.scratch);
    bzon_buffer_free(&x.json);
    bzon_buffer_free(&x.stored);
    bzon_buffer_free(&x.zipped);
    bzon_buffer_free(&x.raw_values);
    bzon_doc_free(x.json_doc);
    bzon_doc_free(doc);
    bzon_almanac_free(alm);
}

static void usage(void) {
    fputs("usage: bzon_bench [options]\n"
          "  --quick        small data and short timings (a smoke test, not a measurement)\n"
          "  --scale F      multiply every dataset's size by F (default 1)\n"
          "  --time SEC     time per repetition (default 0.1)\n"
          "  --reps N       repetitions; the best is reported (default 5)\n"
          "  --only LIST    comma-separated datasets: records,bios,series,assets\n"
          "  --markdown     print Markdown tables\n"
          "  --save DIR     also write each dataset as DIR/NAME.json, NAME.bzon and NAME.z.bzon\n", stderr);
    exit(2);
}

int main(int argc, char **argv) {
    double scale = 1.0;
    const char *only = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        char *end;
        if (!strcmp(a, "--quick")) { scale = 0.01; g_slice = 0.001; g_reps = 1; }
        else if (!strcmp(a, "--markdown")) g_markdown = true;
        else if (!strcmp(a, "--scale") && v) { scale = strtod(v, &end); i++; if (*end || !(scale > 0)) usage(); }
        else if (!strcmp(a, "--time") && v) { g_slice = strtod(v, &end); i++; if (*end || !(g_slice > 0)) usage(); }
        else if (!strcmp(a, "--reps") && v) { g_reps = atoi(v); i++; if (g_reps < 1) usage(); }
        else if (!strcmp(a, "--only") && v) { only = v; i++; }
        else if (!strcmp(a, "--save") && v) { g_save_dir = v; i++; }
        else usage();
    }
    if (only) {
        /* Reject unknown names before spending time on the others. */
        char list[256];
        snprintf(list, sizeof list, "%s", only);
        for (char *tok = strtok(list, ","); tok; tok = strtok(NULL, ",")) {
            bool known = false;
            for (size_t k = 0; k < DATASET_COUNT; k++) known |= !strcmp(tok, datasets[k].name);
            if (!known) fail("unknown dataset '%s'", tok);
        }
    }

    printf(g_markdown ? "libbzon %d.%d.%d" : "bzon_bench: libbzon %d.%d.%d",
           BZON_VERSION_MAJOR, BZON_VERSION_MINOR, BZON_VERSION_PATCH);
#ifdef __VERSION__
    printf(", %s", __VERSION__);
#endif
#ifdef BZON_HAVE_ZLIB
    printf(", zlib %s", zlibVersion());
#else
    printf(", no zlib");
#endif
    printf(", best of %d x %.3g s\n", g_reps, g_slice);
#ifndef NDEBUG
    printf("warning: assertions are on (not a release build); the numbers are not representative\n");
#endif

    for (size_t k = 0; k < DATASET_COUNT; k++) {
        if (only) {
            char list[256];
            bool found = false;
            snprintf(list, sizeof list, "%s", only);
            for (char *tok = strtok(list, ","); tok; tok = strtok(NULL, ",")) found |= !strcmp(tok, datasets[k].name);
            if (!found) continue;
        }
        run(&datasets[k], scale);
    }
    return 0;
}
