#ifndef TEST_H
#define TEST_H

// Minimal host test harness: CHECK and CHECK_EQ record a failure and keep
// going, and main() ends with `return test_result();`.

#include <stdint.h>
#include <stdio.h>

static int test_failures;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            test_failures++;                                                         \
        }                                                                            \
    } while (0)

// Compares as uint64_t and prints both values in hex on failure.
#define CHECK_EQ(actual, expected)                                                   \
    do {                                                                             \
        uint64_t check_actual_ = (uint64_t)(actual);                                 \
        uint64_t check_expected_ = (uint64_t)(expected);                             \
        if (check_actual_ != check_expected_) {                                      \
            fprintf(stderr, "%s:%d: CHECK_EQ(%s, %s) failed: 0x%llx != 0x%llx\n",    \
                    __FILE__, __LINE__, #actual, #expected,                          \
                    (unsigned long long)check_actual_,                               \
                    (unsigned long long)check_expected_);                            \
            test_failures++;                                                         \
        }                                                                            \
    } while (0)

static inline int test_result(void) {
    if (test_failures) {
        fprintf(stderr, "%d check(s) failed\n", test_failures);
        return 1;
    }
    return 0;
}

#endif // TEST_H
