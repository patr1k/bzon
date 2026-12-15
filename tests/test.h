/* Minimal test harness: no dependencies, one executable per test file. */
#ifndef BZON_TEST_H
#define BZON_TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int test_failures_ = 0;
static int test_current_failed_ = 0;

#define CHECK(cond) do {                                                          \
        if (!(cond)) {                                                            \
            fprintf(stderr, "  %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            test_current_failed_ = 1;                                             \
            return;                                                               \
        }                                                                         \
    } while (0)

#define CHECK_EQ(a, b) do {                                                       \
        unsigned long long va_ = (unsigned long long)(a), vb_ = (unsigned long long)(b); \
        if (va_ != vb_) {                                                         \
            fprintf(stderr, "  %s:%d: CHECK_EQ(%s, %s) failed: %llu != %llu\n",   \
                    __FILE__, __LINE__, #a, #b, va_, vb_);                        \
            test_current_failed_ = 1;                                             \
            return;                                                               \
        }                                                                         \
    } while (0)

#define CHECK_STR(a, b) do {                                                      \
        const char *sa_ = (a), *sb_ = (b);                                        \
        if (!sa_ || !sb_ || strcmp(sa_, sb_) != 0) {                              \
            fprintf(stderr, "  %s:%d: CHECK_STR(%s, %s) failed: \"%s\" != \"%s\"\n", \
                    __FILE__, __LINE__, #a, #b, sa_ ? sa_ : "(null)", sb_ ? sb_ : "(null)"); \
            test_current_failed_ = 1;                                             \
            return;                                                               \
        }                                                                         \
    } while (0)

#define RUN(fn) do {                                                              \
        test_current_failed_ = 0;                                                 \
        fn();                                                                     \
        printf("%s %s\n", test_current_failed_ ? "FAIL" : "ok  ", #fn);           \
        test_failures_ += test_current_failed_;                                   \
    } while (0)

#define TEST_EXIT() (test_failures_ ? (printf("%d test(s) failed\n", test_failures_), 1) : 0)

/* Counting allocator: tracks outstanding bytes and can fail the n-th allocation, for
 * out-of-memory tests. Use with { c_alloc, c_realloc, c_free, &counting }. */
typedef struct counting {
    long live;          /* outstanding bytes */
    long calls;         /* alloc/realloc calls so far */
    long fail_at;       /* fail the call with this index (-1 = never) */
} counting;

static inline void *c_alloc(void *ctx, size_t size) {
    counting *c = (counting *)ctx;
    if (c->calls++ == c->fail_at) return NULL;
    c->live += (long)size;
    return malloc(size);
}

static inline void *c_realloc(void *ctx, void *p, size_t old_size, size_t new_size) {
    counting *c = (counting *)ctx;
    if (!p) {            /* the library promises not to do this (bzon.h, bzon_allocator) */
        fprintf(stderr, "realloc called with a NULL pointer\n");
        abort();
    }
    if (c->calls++ == c->fail_at) return NULL;
    void *q = realloc(p, new_size);
    if (q) c->live += (long)new_size - (long)old_size;
    return q;
}

static inline void c_free(void *ctx, void *p, size_t size) {
    counting *c = (counting *)ctx;
    c->live -= (long)size;
    free(p);
}

#endif /* BZON_TEST_H */
