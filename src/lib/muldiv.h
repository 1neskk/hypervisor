#ifndef LIB_MULDIV_H
#define LIB_MULDIV_H

#include <stdint.h>

// value * mul / div with a 128-bit product, rounded down, or UINT64_MAX if the
// quotient doesn't fit. In asm, because the C division calls libgcc.
// SDM Vol. 2A, "DIV—Unsigned Divide"
static inline uint64_t mul_div(uint64_t value, uint64_t mul, uint64_t div) {
    uint64_t low, high;
    __asm__("mulq %[mul]" : "=a"(low), "=d"(high) : "a"(value), [mul] "r"(mul) : "cc");
    if (high >= div) {
        return UINT64_MAX; // also when div is 0
    }
    uint64_t quotient, remainder;
    __asm__("divq %[div]" : "=a"(quotient), "=d"(remainder) : "a"(low), "d"(high), [div] "r"(div) : "cc");
    return quotient;
}

#endif // LIB_MULDIV_H
