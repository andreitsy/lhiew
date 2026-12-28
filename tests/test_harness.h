#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int _tests_run    = 0;
static int _tests_passed = 0;
static int _tests_failed = 0;

#define ASSERT(cond)                                                         \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);\
            _tests_failed++;                                                 \
            return;                                                          \
        }                                                                    \
    } while (0)

#define ASSERT_EQ(a, b)                                                      \
    do {                                                                     \
        if ((a) != (b)) {                                                    \
            fprintf(stderr, "  FAIL %s:%d: %s != %s\n",                     \
                    __FILE__, __LINE__, #a, #b);                             \
            _tests_failed++;                                                 \
            return;                                                          \
        }                                                                    \
    } while (0)

#define ASSERT_STR_EQ(a, b)                                                  \
    do {                                                                     \
        if (strcmp((a), (b)) != 0) {                                         \
            fprintf(stderr, "  FAIL %s:%d: \"%s\" != \"%s\"\n",             \
                    __FILE__, __LINE__, (a), (b));                           \
            _tests_failed++;                                                 \
            return;                                                          \
        }                                                                    \
    } while (0)

#define ASSERT_NE(a, b)                                                      \
    do {                                                                     \
        if ((a) == (b)) {                                                    \
            fprintf(stderr, "  FAIL %s:%d: %s == %s\n",                     \
                    __FILE__, __LINE__, #a, #b);                             \
            _tests_failed++;                                                 \
            return;                                                          \
        }                                                                    \
    } while (0)

#define ASSERT_GT(a, b)                                                      \
    do {                                                                     \
        if (!((a) > (b))) {                                                  \
            fprintf(stderr, "  FAIL %s:%d: %s not > %s\n",                  \
                    __FILE__, __LINE__, #a, #b);                             \
            _tests_failed++;                                                 \
            return;                                                          \
        }                                                                    \
    } while (0)

#define RUN_TEST(fn)                                                         \
    do {                                                                     \
        int _prev = _tests_failed;                                           \
        _tests_run++;                                                        \
        fn();                                                                \
        if (_tests_failed == _prev) {                                        \
            _tests_passed++;                                                 \
            printf("  PASS %s\n", #fn);                                     \
        }                                                                    \
    } while (0)

/* For tests that need to know how wide a character is, which FTLC's C library does not. */
#ifdef __FTLC__
#define RUN_WIDTH_TEST(fn) ((void)(fn))
#else
#define RUN_WIDTH_TEST(fn) RUN_TEST(fn)
#endif

#define TEST_REPORT()                                                        \
    do {                                                                     \
        printf("\n%d/%d passed", _tests_passed, _tests_run);                 \
        if (_tests_failed) printf(", %d FAILED", _tests_failed);             \
        printf("\n");                                                        \
        return _tests_failed ? EXIT_FAILURE : EXIT_SUCCESS;                  \
    } while (0)

/* Temporary files carry the process ID, so that two builds can run their tests
   at the same time. Declare with TEST_PATH, then call test_path() in main. */
#define TEST_PATH(name) static char name[96]
#define test_path(name, file)                                                \
    snprintf((name), sizeof(name), "/tmp/lhiew-test-%ld-%s", (long)getpid(), (file))

/* Zero out global_cfg for a clean test */
#define RESET_GLOBAL_CFG()                                                   \
    memset(&global_cfg, 0, sizeof(global_cfg))
