#ifndef WARD_TEST_HARNESS_H
#define WARD_TEST_HARNESS_H

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int total;
    int passed;
    int failed;
    int current_failed;
    const char *current_name;
} WardTestState;

static WardTestState ward_test_state_ = {0, 0, 0, 0, NULL};

#define TEST(name) static void name(void)

#define RUN_TEST(name)                                                         \
    do {                                                                       \
        ward_test_state_.total++;                                              \
        ward_test_state_.current_failed = 0;                                   \
        ward_test_state_.current_name = #name;                                 \
        name();                                                                \
        if (ward_test_state_.current_failed == 0) {                            \
            ward_test_state_.passed++;                                         \
            printf("  [PASS] %s\n", #name);                                    \
        } else {                                                               \
            ward_test_state_.failed++;                                         \
            printf("  [FAIL] %s\n", #name);                                    \
        }                                                                      \
    } while (0)

#define WARD_TEST_FAIL_MSG_(msg)                                               \
    do {                                                                       \
        fprintf(stderr, "    %s:%d: in %s: %s\n", __FILE__, __LINE__,          \
                ward_test_state_.current_name ? ward_test_state_.current_name  \
                                              : "<unknown>",                   \
                (msg));                                                        \
        ward_test_state_.current_failed = 1;                                   \
        return;                                                                \
    } while (0)

#define WARD_TEST_FAIL_FMT_(fmt, ...)                                          \
    do {                                                                       \
        fprintf(stderr, "    %s:%d: in %s: " fmt "\n", __FILE__, __LINE__,     \
                ward_test_state_.current_name ? ward_test_state_.current_name  \
                                              : "<unknown>",                   \
                __VA_ARGS__);                                                  \
        ward_test_state_.current_failed = 1;                                   \
        return;                                                                \
    } while (0)

#define ASSERT_TRUE(cond)                                                      \
    do {                                                                       \
        if (!(cond)) {                                                         \
            WARD_TEST_FAIL_MSG_("expected true: " #cond);                      \
        }                                                                      \
    } while (0)

#define ASSERT_FALSE(cond)                                                     \
    do {                                                                       \
        if ((cond)) {                                                          \
            WARD_TEST_FAIL_MSG_("expected false: " #cond);                     \
        }                                                                      \
    } while (0)

#define ASSERT_EQ(actual, expected)                                            \
    do {                                                                       \
        if (!((actual) == (expected))) {                                       \
            WARD_TEST_FAIL_MSG_("expected equal: " #actual " == " #expected);  \
        }                                                                      \
    } while (0)

#define ASSERT_NE(actual, expected)                                            \
    do {                                                                       \
        if (!((actual) != (expected))) {                                       \
            WARD_TEST_FAIL_MSG_("expected not equal: " #actual                 \
                                " != " #expected);                             \
        }                                                                      \
    } while (0)

#define ASSERT_EQ_INT(actual, expected)                                        \
    do {                                                                       \
        int64_t ward_a_ = (int64_t)(actual);                                   \
        int64_t ward_e_ = (int64_t)(expected);                                 \
        if (ward_a_ != ward_e_) {                                              \
            WARD_TEST_FAIL_FMT_("expected %s == %s (got %" PRId64              \
                                ", expected %" PRId64 ")",                     \
                                #actual, #expected, ward_a_, ward_e_);         \
        }                                                                      \
    } while (0)

#define ASSERT_EQ_UINT(actual, expected)                                       \
    do {                                                                       \
        uint64_t ward_a_ = (uint64_t)(actual);                                 \
        uint64_t ward_e_ = (uint64_t)(expected);                               \
        if (ward_a_ != ward_e_) {                                              \
            WARD_TEST_FAIL_FMT_("expected %s == %s (got %" PRIu64              \
                                ", expected %" PRIu64 ")",                     \
                                #actual, #expected, ward_a_, ward_e_);         \
        }                                                                      \
    } while (0)

#define ASSERT_EQ_SIZE(actual, expected)                                       \
    do {                                                                       \
        size_t ward_a_ = (size_t)(actual);                                     \
        size_t ward_e_ = (size_t)(expected);                                   \
        if (ward_a_ != ward_e_) {                                              \
            WARD_TEST_FAIL_FMT_("expected %s == %s (got %zu, expected %zu)",   \
                                #actual, #expected, ward_a_, ward_e_);         \
        }                                                                      \
    } while (0)

#define ASSERT_EQ_PTR(actual, expected)                                        \
    do {                                                                       \
        const void *ward_a_ = (const void *)(actual);                          \
        const void *ward_e_ = (const void *)(expected);                        \
        if (ward_a_ != ward_e_) {                                              \
            WARD_TEST_FAIL_FMT_("expected %s == %s (got %p, expected %p)",     \
                                #actual, #expected, ward_a_, ward_e_);         \
        }                                                                      \
    } while (0)

#define ASSERT_NE_PTR(actual, expected)                                        \
    do {                                                                       \
        const void *ward_a_ = (const void *)(actual);                          \
        const void *ward_e_ = (const void *)(expected);                        \
        if (ward_a_ == ward_e_) {                                              \
            WARD_TEST_FAIL_FMT_("expected %s != %s (both %p)", #actual,        \
                                #expected, ward_a_);                           \
        }                                                                      \
    } while (0)

#define ASSERT_NULL(ptr) ASSERT_EQ_PTR((ptr), NULL)
#define ASSERT_NOT_NULL(ptr) ASSERT_NE_PTR((ptr), NULL)

#define ASSERT_STREQ(actual, expected)                                         \
    do {                                                                       \
        const char *ward_a_ = (actual);                                        \
        const char *ward_e_ = (expected);                                      \
        if (ward_a_ == NULL || ward_e_ == NULL ||                              \
            strcmp(ward_a_, ward_e_) != 0) {                                   \
            WARD_TEST_FAIL_FMT_("expected %s == %s (got \"%s\", expected "     \
                                "\"%s\")",                                     \
                                #actual, #expected,                            \
                                ward_a_ ? ward_a_ : "<NULL>",                  \
                                ward_e_ ? ward_e_ : "<NULL>");                 \
        }                                                                      \
    } while (0)

#define ASSERT_STR_CONTAINS(haystack, needle)                                  \
    do {                                                                       \
        const char *ward_h_ = (haystack);                                      \
        const char *ward_n_ = (needle);                                        \
        if (ward_h_ == NULL || ward_n_ == NULL ||                              \
            strstr(ward_h_, ward_n_) == NULL) {                                \
            WARD_TEST_FAIL_FMT_("expected \"%s\" to contain \"%s\"",           \
                                ward_h_ ? ward_h_ : "<NULL>",                  \
                                ward_n_ ? ward_n_ : "<NULL>");                 \
        }                                                                      \
    } while (0)

#define ASSERT_MEMEQ(actual, expected, len)                                    \
    do {                                                                       \
        const void *ward_a_ = (const void *)(actual);                          \
        const void *ward_e_ = (const void *)(expected);                        \
        size_t ward_len_ = (size_t)(len);                                      \
        if (ward_a_ == NULL || ward_e_ == NULL ||                              \
            memcmp(ward_a_, ward_e_, ward_len_) != 0) {                        \
            WARD_TEST_FAIL_FMT_("memory mismatch for %s vs %s (%zu bytes)",    \
                                #actual, #expected, ward_len_);                \
        }                                                                      \
    } while (0)

static inline int ward_test_report_(const char *suite_name) {
    printf("[%s] %d/%d passed", suite_name, ward_test_state_.passed,
           ward_test_state_.total);
    if (ward_test_state_.failed > 0) {
        printf(" (%d failed)\n", ward_test_state_.failed);
        return 1;
    }
    printf("\n");
    return 0;
}

#define TEST_REPORT(suite_name) ward_test_report_(suite_name)

#endif /* WARD_TEST_HARNESS_H */
