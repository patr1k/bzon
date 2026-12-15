/*
 * A small fuzzing driver for compilers without libFuzzer (such as Apple clang). It runs
 * every corpus file once, then mutates corpus inputs for -runs=N runs or
 * -max_total_time=S seconds. Its command line is a subset of libFuzzer's, so tests and
 * scripts work with either engine:
 *
 *   fuzz_decode [-runs=N] [-seed=N] [-max_len=N] [-max_total_time=S] [-save=DIR] FILE|DIR...
 *
 * When the code under test is built with -fsanitize-coverage=trace-pc-guard (the
 * BZON_BUILD_FUZZERS build does that), the driver is coverage-guided: inputs that reach
 * new code join the corpus (and, with -save, are written to DIR). On a crash, a
 * sanitizer report or a failed invariant, the input is written to ./crash-<run>.
 *
 * This file must not be compiled with coverage instrumentation.
 */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(undefined_behavior_sanitizer)
#    define HAVE_SANITIZER_RUNTIME 1
#  endif
#endif
#if !defined(HAVE_SANITIZER_RUNTIME) && defined(__SANITIZE_ADDRESS__)
#  define HAVE_SANITIZER_RUNTIME 1
#endif
#ifdef HAVE_SANITIZER_RUNTIME
#  include <sanitizer/common_interface_defs.h>
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/* ---- Coverage: each instrumented edge counts once, then switches itself off ---- */

static uint32_t g_guards;
static size_t   g_edges;     /* edges reached so far */

void __sanitizer_cov_trace_pc_guard_init(uint32_t *start, uint32_t *stop);
void __sanitizer_cov_trace_pc_guard(uint32_t *guard);

void __sanitizer_cov_trace_pc_guard_init(uint32_t *start, uint32_t *stop) {
    if (start == stop || *start) return;
    for (uint32_t *g = start; g < stop; g++) *g = ++g_guards;
}

void __sanitizer_cov_trace_pc_guard(uint32_t *guard) {
    if (!*guard) return;
    *guard = 0;
    g_edges++;
}

/* ---- The input being run, saved on a crash ---- */

static const uint8_t *g_cur;
static size_t         g_cur_size;
static unsigned long  g_run;

static void save_crash(void) {
    if (!g_cur) return;
    char name[64];
    snprintf(name, sizeof name, "crash-%lu", g_run);
    int fd = -1;
    FILE *f = fopen(name, "wb");
    if (f) {
        fwrite(g_cur, 1, g_cur_size, f);
        fclose(f);
        fd = 0;
    }
    const char *msg = fd == 0 ? "\n==fuzz== input written to " : "\n==fuzz== could not write ";
    if (write(2, msg, strlen(msg)) < 0 || write(2, name, strlen(name)) < 0 || write(2, "\n", 1) < 0) {
        /* nothing more to do */
    }
    g_cur = NULL;
}

static void on_signal(int sig) {
    save_crash();
    signal(sig, SIG_DFL);
    raise(sig);
}

/* ---- Corpus ---- */

typedef struct input {
    uint8_t *data;
    size_t   size;
} input;

static input *g_corpus;
static size_t g_count, g_cap;

static void add_input(const uint8_t *d, size_t n) {
    if (g_count == g_cap) {
        g_cap = g_cap ? 2 * g_cap : 64;
        g_corpus = (input *)realloc(g_corpus, g_cap * sizeof *g_corpus);
        if (!g_corpus) abort();
    }
    uint8_t *copy = (uint8_t *)malloc(n ? n : 1);
    if (!copy) abort();
    if (n) memcpy(copy, d, n);
    g_corpus[g_count++] = (input){ copy, n };
}

static void load_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "cannot open %s: %s\n", path, strerror(errno));
        exit(2);
    }
    uint8_t *buf = NULL;
    size_t n = 0, cap = 0, got;
    do {
        if (n == cap) {
            cap = cap ? 2 * cap : 4096;
            buf = (uint8_t *)realloc(buf, cap);
            if (!buf) abort();
        }
        got = fread(buf + n, 1, cap - n, f);
        n += got;
    } while (got);
    fclose(f);
    add_input(buf, n);
    free(buf);
}

static int name_cmp(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void load_path(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) {
        fprintf(stderr, "cannot open %s: %s\n", path, strerror(errno));
        exit(2);
    }
    if (!S_ISDIR(st.st_mode)) {
        load_file(path);
        return;
    }
    DIR *d = opendir(path);
    if (!d) return;
    char **names = NULL;
    size_t n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        names = (char **)realloc(names, (n + 1) * sizeof *names);
        size_t len = strlen(path) + strlen(e->d_name) + 2;
        names[n] = (char *)malloc(len);
        if (!names || !names[n]) abort();
        snprintf(names[n], len, "%s/%s", path, e->d_name);
        n++;
    }
    closedir(d);
    qsort(names, n, sizeof *names, name_cmp);   /* deterministic order */
    for (size_t i = 0; i < n; i++) {
        if (stat(names[i], &st) == 0 && S_ISREG(st.st_mode)) load_file(names[i]);
        free(names[i]);
    }
    free(names);
}

/* ---- Mutation ---- */

static uint64_t g_rng;

static uint64_t rnd(void) {          /* splitmix64 */
    uint64_t z = (g_rng += 0x9E3779B97F4A7C15u);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
    return z ^ (z >> 31);
}

static size_t below(size_t n) { return n ? (size_t)(rnd() % n) : 0; }

static const uint64_t interesting[] = {
    0, 1, 2, 0x7F, 0x80, 0xFF, 0x100, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000u,
    0xFFFFFFFFu, 0xFFFFFFFFFFFFFFFFu, 16, 64, 255, 256, 1024
};

/* Mutate buf[0..*n) in place; cap is its capacity (>= max_len). */
static void mutate(uint8_t *buf, size_t *n, size_t max_len) {
    int steps = 1 + (int)below(4);
    for (int s = 0; s < steps; s++) {
        size_t len = *n;
        switch (below(len ? 10 : 2)) {
        case 0: {   /* insert random bytes */
            size_t k = 1 + below(8);
            if (len + k > max_len) break;
            size_t at = below(len + 1);
            memmove(buf + at + k, buf + at, len - at);
            for (size_t i = 0; i < k; i++) buf[at + i] = (uint8_t)rnd();
            *n += k;
            break;
        }
        case 1: {   /* insert a copy of another input's bytes (splice) */
            const input *o = &g_corpus[below(g_count)];
            if (!o->size) break;
            size_t from = below(o->size), k = 1 + below(o->size - from < 64 ? o->size - from : 64);
            if (len + k > max_len) break;
            size_t at = below(len + 1);
            memmove(buf + at + k, buf + at, len - at);
            memcpy(buf + at, o->data + from, k);
            *n += k;
            break;
        }
        case 2:     /* flip a bit */
            buf[below(len)] ^= (uint8_t)(1u << below(8));
            break;
        case 3:     /* random byte */
            buf[below(len)] = (uint8_t)rnd();
            break;
        case 4: {   /* delete a range */
            size_t at = below(len), k = 1 + below(len - at < 16 ? len - at : 16);
            memmove(buf + at, buf + at + k, len - at - k);
            *n -= k;
            break;
        }
        case 5: {   /* interesting little-endian integer of width 1, 2, 4 or 8 */
            size_t w = (size_t)1 << below(4);
            if (w > len) w = len;
            size_t at = below(len - w + 1);
            uint64_t v = interesting[below(sizeof interesting / sizeof interesting[0])];
            for (size_t i = 0; i < w; i++) buf[at + i] = (uint8_t)(v >> (8 * i));
            break;
        }
        case 6: {   /* add or subtract a little */
            size_t at = below(len);
            buf[at] = (uint8_t)(buf[at] + (uint8_t)(below(9)) - 4);
            break;
        }
        case 7: {   /* duplicate a range */
            size_t at = below(len), k = 1 + below(len - at < 32 ? len - at : 32);
            if (len + k > max_len) break;
            memmove(buf + at + k, buf + at, len - at);
            *n += k;
            break;
        }
        case 8:     /* truncate */
            *n = below(len + 1);
            break;
        default: {  /* overwrite with bytes from elsewhere in the input */
            size_t from = below(len), to = below(len), k = 1 + below(8);
            if (from + k > len) k = len - from;
            if (to + k > len) k = len - to;
            memmove(buf + to, buf + from, k);
            break;
        }
        }
    }
}

/* ---- Main ---- */

static int run_one(const uint8_t *d, size_t n) {
    g_run++;
    /* Run a heap copy of exactly n bytes, so out-of-bounds reads are caught. */
    uint8_t *copy = (uint8_t *)malloc(n ? n : 1);
    if (!copy) abort();
    if (n) memcpy(copy, d, n);
    g_cur = copy;
    g_cur_size = n;
    LLVMFuzzerTestOneInput(copy, n);
    g_cur = NULL;
    free(copy);
    return 0;
}

static void save_new(const char *dir, const uint8_t *d, size_t n) {
    uint64_t h = 1469598103934665603u;   /* FNV-1a 64, as a file name */
    for (size_t i = 0; i < n; i++) h = (h ^ d[i]) * 1099511628211u;
    char path[4096];
    snprintf(path, sizeof path, "%s/%016llx", dir, (unsigned long long)h);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(d, 1, n, f);
    fclose(f);
}

int main(int argc, char **argv) {
    unsigned long runs = 0, seed = 1, max_time = 0;
    size_t max_len = 0;
    const char *save = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strncmp(a, "-runs=", 6)) runs = strtoul(a + 6, NULL, 10);
        else if (!strncmp(a, "-seed=", 6)) seed = strtoul(a + 6, NULL, 10);
        else if (!strncmp(a, "-max_len=", 9)) max_len = strtoul(a + 9, NULL, 10);
        else if (!strncmp(a, "-max_total_time=", 16)) max_time = strtoul(a + 16, NULL, 10);
        else if (!strncmp(a, "-save=", 6)) save = a + 6;
        else if (a[0] == '-') fprintf(stderr, "ignoring unknown option %s\n", a);
        else load_path(a);
    }
    signal(SIGSEGV, on_signal);
    signal(SIGABRT, on_signal);
    signal(SIGBUS, on_signal);
    signal(SIGILL, on_signal);
    signal(SIGFPE, on_signal);
#ifdef HAVE_SANITIZER_RUNTIME
    __sanitizer_set_death_callback(save_crash);
#endif
    g_rng = seed;

    size_t largest = 0;
    size_t initial = g_count;
    for (size_t i = 0; i < initial; i++) {
        run_one(g_corpus[i].data, g_corpus[i].size);
        if (g_corpus[i].size > largest) largest = g_corpus[i].size;
    }
    if (!g_count) add_input((const uint8_t *)"", 0);
    if (!max_len) max_len = largest * 2 > 4096 ? largest * 2 : 4096;
    fprintf(stderr, "==fuzz== %zu inputs run, %zu edges, %u instrumented\n", initial, g_edges, g_guards);
    if (!runs && !max_time) return 0;

    uint8_t *buf = (uint8_t *)malloc(max_len + 64);
    if (!buf) abort();
    time_t start = time(NULL), last_report = start;
    for (unsigned long r = 0; (!runs || r < runs) && (!max_time || (unsigned long)(time(NULL) - start) < max_time); r++) {
        const input *base = &g_corpus[below(g_count)];
        size_t n = base->size < max_len ? base->size : max_len;
        memcpy(buf, base->data, n);
        mutate(buf, &n, max_len);
        size_t before = g_edges;
        run_one(buf, n);
        if (g_edges > before) {
            add_input(buf, n);
            if (save) save_new(save, buf, n);
        }
        if (time(NULL) - last_report >= 10) {
            last_report = time(NULL);
            fprintf(stderr, "==fuzz== run %lu, corpus %zu, %zu edges\n", r, g_count, g_edges);
        }
    }
    fprintf(stderr, "==fuzz== done: %lu runs, corpus %zu, %zu edges\n", g_run, g_count, g_edges);
    free(buf);
    for (size_t i = 0; i < g_count; i++) free(g_corpus[i].data);
    free(g_corpus);
    return 0;
}
