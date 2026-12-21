#ifndef ARCH_MSR_H
#define ARCH_MSR_H

#include <stdint.h>

#define IA32_FEATURE_CONTROL                   0x03Au
#define IA32_FEATURE_CONTROL_LOCK              (1ull << 0)
#define IA32_FEATURE_CONTROL_VMXON_IN_SMX      (1ull << 1)
#define IA32_FEATURE_CONTROL_VMXON_OUTSIDE_SMX (1ull << 2)

// The full 64-bit GS base, which a selector load into GS can't set (SDM Vol. 3A,
// "Segment Loading Instructions in IA-32e Mode"). Every CPU that runs in 64-bit
// mode has it. Index from SDM Vol. 4, "Model-Specific Registers (MSRs)".
#define IA32_GS_BASE 0xC0000101u

// Reads one MSR. The kernel passes rdmsr(); host tests of code that reads MSRs
// pass a fake.
typedef uint64_t (*msr_read_fn)(uint32_t msr);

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
