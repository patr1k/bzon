/* Minimal test harness: no dependencies, one executable per test file. */
#ifndef BZON_TEST_H
#define BZON_TEST_H

#include <stdio.h>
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

#endif /* BZON_TEST_H */
