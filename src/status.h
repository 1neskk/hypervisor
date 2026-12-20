#ifndef STATUS_H
#define STATUS_H

#include <stdbool.h>
#include <stdint.h>

#define KSTATUS_LIST(X)                       \
    X(KSTATUS_SUCCESS,                   0)   \
    X(KSTATUS_FAILURE,                  -1)   \
    X(KSTATUS_INVALID_ARGUMENT,         -2)   \
    X(KSTATUS_OUT_OF_MEMORY,            -3)   \
    X(KSTATUS_NOT_IMPLEMENTED,          -4)   \
    X(KSTATUS_NOT_FOUND,                -5)   \
    X(KSTATUS_ALREADY_EXISTS,           -6)   \
    X(KSTATUS_PERMISSION_DENIED,        -7)   \
    X(KSTATUS_IO_ERROR,                 -8)   \
    X(KSTATUS_UNKNOWN_ERROR,            -9)   \
    X(KSTATUS_NOT_SUPPORTED,            -10)  \
    X(KSTATUS_BAD_CHECKSUM,             -11)  \
    X(KSTATUS_MALFORMED,                -12)  \
    X(KSTATUS_VMX_FAIL_INVALID,         -13)  \
    X(KSTATUS_VMX_FAIL_VALID,           -14)

#define KSTATUS_ENUMERATOR(name, value) name = (value),
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wattributes"
enum [[nodiscard]] kstatus : int64_t {
    KSTATUS_LIST(KSTATUS_ENUMERATOR)
};
#pragma GCC diagnostic pop
#undef KSTATUS_ENUMERATOR

typedef enum kstatus kstatus_t;

_Static_assert(sizeof(kstatus_t) == sizeof(int64_t), "kstatus_t must be 64-bit");

static inline bool kstatus_failed(kstatus_t status) {
    return status < 0;
}

static inline bool kstatus_succeeded(kstatus_t status) {
    return status >= 0;
}

static inline bool kstatus_is_warning(kstatus_t status) {
    return status > 0;
}

static inline const char *kstatus_str(kstatus_t status) {
#define KSTATUS_CASE(name, value) case name: return #name;
    switch (status) {
        KSTATUS_LIST(KSTATUS_CASE)
    }
#undef KSTATUS_CASE
    return "KSTATUS_<unknown>";
}

#endif // STATUS_H
