#ifndef ARCH_TSC_H
#define ARCH_TSC_H

#include <stdint.h>

// The time-stamp counter. On CPUs with an invariant TSC, the target among them,
// it ticks at one rate in every power state (SDM Vol. 3B, "Invariant TSC").
static inline uint64_t rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

#endif // ARCH_TSC_H
