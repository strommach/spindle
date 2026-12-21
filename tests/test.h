/*
 * test.h - Minimal C99 unit test macros for Spindle.
 */
#ifndef SPINDLE_TEST_H
#define SPINDLE_TEST_H

#include <stdio.h>
#include <string.h>

static int test__total   = 0;
static int test__failed  = 0;
static int test__asserts = 0;
static int test__cur_err = 0;

#define TEST_FAIL(...) do {                                                    \
    test__cur_err = 1;                                                         \
    fprintf(stderr, "  [FAIL] %s:%d: ", __FILE__, __LINE__);                   \
    fprintf(stderr, __VA_ARGS__);                                              \
    fprintf(stderr, "\n");                                                     \
    return;                                                                    \
} while (0)

#define ASSERT_TRUE(expr) do {                                                 \
    test__asserts++;                                                           \
    if (!(expr)) TEST_FAIL("Expected true: (%s)", #expr);                      \
} while (0)

#define ASSERT_FALSE(expr) do {                                                \
    test__asserts++;                                                           \
    if ((expr)) TEST_FAIL("Expected false: (%s)", #expr);                      \
} while (0)

#define ASSERT_EQ(exp, act) do {                                               \
    test__asserts++;                                                           \
    long long _e = (long long)(exp);                                           \
    long long _a = (long long)(act);                                           \
    if (_e != _a) {                                                            \
        TEST_FAIL("Expected %lld, got %lld (%s == %s)", _e, _a, #exp, #act);   \
    }                                                                          \
} while (0)

#define ASSERT_STR_EQ(exp, act) do {                                           \
    test__asserts++;                                                           \
    const char *_e = (exp);                                                    \
    const char *_a = (act);                                                    \
    if (!_e || !_a || strcmp(_e, _a) != 0) {                                   \
        TEST_FAIL("Expected \"%s\", got \"%s\"",                               \
                  _e ? _e : "(NULL)", _a ? _a : "(NULL)");                     \
    }                                                                          \
} while (0)

#define ASSERT_MEM_EQ(exp, act, len) do {                                      \
    test__asserts++;                                                           \
    if (memcmp((exp), (act), (len)) != 0) {                                    \
        TEST_FAIL("Memory mismatch (%zu bytes)", (size_t)(len));               \
    }                                                                          \
} while (0)

#define TEST(name) static void test_##name(void)

#define RUN_TEST(name) do {                                                    \
    test__total++;                                                             \
    test__cur_err = 0;                                                         \
    test_##name();                                                             \
    if (test__cur_err) {                                                       \
        test__failed++;                                                        \
    } else {                                                                   \
        printf("  [PASS] %s\n", #name);                                        \
    }                                                                          \
} while (0)

#define TEST_SUMMARY() (                                                       \
    printf("Summary: %d/%d passed (%d asserts)\n",                             \
           test__total - test__failed, test__total, test__asserts),            \
    (test__failed != 0)                                                        \
)

#endif /* SPINDLE_TEST_H */
