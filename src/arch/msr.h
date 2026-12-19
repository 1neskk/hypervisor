#ifndef ARCH_MSR_H
#define ARCH_MSR_H

#include <stdint.h>

#define IA32_FEATURE_CONTROL                   0x03Au
#define IA32_FEATURE_CONTROL_LOCK              (1ull << 0)
#define IA32_FEATURE_CONTROL_VMXON_IN_SMX      (1ull << 1)
#define IA32_FEATURE_CONTROL_VMXON_OUTSIDE_SMX (1ull << 2)

// Reads the model-specific register (RDMSR takes the index in ECX and returns
// EDX:EAX). An index the processor doesn't implement raises #GP, so check the CPUID
// bit that enumerates an MSR before reading it.
static inline uint64_t rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr) : "memory", "cc");
    return ((uint64_t)hi << 32) | lo;
}

// Writes to it.
static inline void wrmsr(uint32_t msr, uint64_t value) {
    uint32_t lo = (uint32_t)value;
    uint32_t hi = (uint32_t)(value >> 32);
    __asm__ volatile("wrmsr" : : "c"(msr), "a"(lo), "d"(hi) : "memory", "cc");
}

#endif // ARCH_MSR_H
