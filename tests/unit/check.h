/* SPDX-License-Identifier: MIT
 * Tiny header-only test helpers for host unit tests. Each test program ends with
 * `return check_report("unit.<name>");`, which prints the [TEST] line the harness expects. */
#ifndef LUMEN_TEST_CHECK_H
#define LUMEN_TEST_CHECK_H
#include <stdio.h>
#include <string.h>

static int check_failures;
static const char *check_current = "";

#define CHECK_MSG(cond, ...)                                                    \
    do {                                                                        \
        if (!(cond)) {                                                          \
            check_failures++;                                                   \
            fprintf(stderr, "  FAIL %s:%d in %s: ", __FILE__, __LINE__, check_current); \
            fprintf(stderr, __VA_ARGS__);                                       \
            fputc('\n', stderr);                                                \
        }                                                                       \
    } while (0)
#define CHECK(cond) CHECK_MSG(cond, "%s", #cond)
#define CHECK_EQ(a, b)                                                          \
    do {                                                                        \
        long long _va = (long long)(a), _vb = (long long)(b);                   \
        CHECK_MSG(_va == _vb, "%s == %s (%lld vs %lld)", #a, #b, _va, _vb);     \
    } while (0)
#define CHECK_STR(a, b)                                                         \
    do {                                                                        \
        const char *_a = (a), *_b = (b);                                        \
        CHECK_MSG(_a && _b && strcmp(_a, _b) == 0, "%s == \"%s\" (got \"%s\")", #a, _b ? _b : "(null)", \
                  _a ? _a : "(null)");                                          \
    } while (0)
#define RUN(fn)                                                                 \
    do {                                                                        \
        check_current = #fn;                                                    \
        fn();                                                                   \
    } while (0)

#define RUN_ARG(fn, arg)                                                        \
    do {                                                                        \
        check_current = #fn;                                                    \
        fn(arg);                                                                \
    } while (0)

static inline int check_report(const char *name)
{
    printf("[TEST] %s %s\n", name, check_failures ? "FAIL" : "PASS");
    return check_failures ? 1 : 0;
}
#endif
