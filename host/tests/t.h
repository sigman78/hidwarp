/* Minimal test harness. */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int t_failures, t_checks;
static const char *t_current = "";

#define CHECK(cond)                                                                    \
    do {                                                                               \
        t_checks++;                                                                    \
        if (!(cond)) {                                                                 \
            t_failures++;                                                              \
            fprintf(stderr, "%s:%d: [%s] CHECK failed: %s\n", __FILE__, __LINE__,      \
                    t_current, #cond);                                                 \
        }                                                                              \
    } while (0)

#define CHECK_EQ(a, b)                                                                 \
    do {                                                                               \
        long long _a = (long long)(a), _b = (long long)(b);                            \
        t_checks++;                                                                    \
        if (_a != _b) {                                                                \
            t_failures++;                                                              \
            fprintf(stderr, "%s:%d: [%s] %s == %s failed: %lld != %lld\n", __FILE__,   \
                    __LINE__, t_current, #a, #b, _a, _b);                              \
        }                                                                              \
    } while (0)

#define RUN(fn)                                                                        \
    do {                                                                               \
        t_current = #fn;                                                               \
        fn();                                                                          \
    } while (0)

#define T_DONE()                                                                       \
    do {                                                                               \
        printf("%d checks, %d failures\n", t_checks, t_failures);                     \
        return t_failures ? 1 : 0;                                                     \
    } while (0)
