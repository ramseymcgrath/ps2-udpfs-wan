/* Minimal host test harness. */
#ifndef CHECK_H
#define CHECK_H
#include <stdio.h>

static int check_total, check_failed;

#define CHECK(c)                                                         \
    do {                                                                 \
        check_total++;                                                   \
        if (!(c)) {                                                      \
            check_failed++;                                              \
            if (check_failed <= 50)                                      \
                printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);    \
        }                                                                \
    } while (0)

#define CHECK_EQ(a, b)                                                   \
    do {                                                                 \
        unsigned long long _a = (unsigned long long)(a);                 \
        unsigned long long _b = (unsigned long long)(b);                 \
        check_total++;                                                   \
        if (_a != _b) {                                                  \
            check_failed++;                                              \
            if (check_failed <= 50)                                      \
                printf("  FAIL %s:%d: %s == %s (%llu != %llu)\n",        \
                       __FILE__, __LINE__, #a, #b, _a, _b);              \
        }                                                                \
    } while (0)

#define RUN(t)                                                           \
    do {                                                                 \
        int _f = check_failed;                                           \
        t();                                                             \
        printf("%s %s\n", check_failed == _f ? "ok  " : "FAIL", #t);     \
    } while (0)

#define DONE(name)                                                       \
    (printf("%s: %d checks, %d failed\n", name, check_total, check_failed), \
     check_failed ? 1 : 0)

#endif
