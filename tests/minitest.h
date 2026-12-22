/* A tiny test harness: about 40 lines, no dependencies.
 *
 * Each test file defines functions "static void test_xxx(void)" and a public
 * "void run_xxx_tests(void)" that calls RUN(test_xxx) for each one.
 * CHECK(cond) records a failure and keeps going; REQUIRE(cond) returns from the
 * current test at once (use it when the next lines would crash).
 */
#ifndef CANLITE_MINITEST_H
#define CANLITE_MINITEST_H

#include <stdio.h>

extern int mt_tests_run;
extern int mt_checks;
extern int mt_failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        mt_checks++;                                                                               \
        if (!(cond)) {                                                                             \
            mt_failures++;                                                                         \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                \
        }                                                                                          \
    } while (0)

#define REQUIRE(cond)                                                                              \
    do {                                                                                           \
        mt_checks++;                                                                               \
        if (!(cond)) {                                                                             \
            mt_failures++;                                                                         \
            printf("  FAIL %s:%d: %s (required)\n", __FILE__, __LINE__, #cond);                    \
            return;                                                                                \
        }                                                                                          \
    } while (0)

#define RUN(fn)                                                                                    \
    do {                                                                                           \
        int before_ = mt_failures;                                                                 \
        mt_tests_run++;                                                                            \
        fn();                                                                                      \
        printf("%s %s\n", (mt_failures == before_) ? "ok  " : "FAIL", #fn);                        \
    } while (0)

#endif
