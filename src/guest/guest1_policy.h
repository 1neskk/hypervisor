#ifndef GUEST_GUEST1_POLICY_H
#define GUEST_GUEST1_POLICY_H

#include <stdbool.h>
#include <stdint.h>
#include "arch/cpuid.h"

// Which of the CPU's features guest 1 sees. It gets nothing that is shared with guest 0
// or that the switch doesn't save: no PMU, power management, machine checks, CET or
// supervisor protection keys. Touches no hardware.

// cpu is the CPU's own answer, after guest_cpuid(). tsc_hz fills in a missing
// frequency, since guest 1 has no other clock to measure the TSC with.
cpuid_regs_t guest1_cpuid(uint32_t leaf, uint32_t subleaf, cpuid_regs_t cpu, uint64_t tsc_hz);

typedef enum {
    MSR_DENIED = 0,
    MSR_READ = 1 << 0,
    MSR_WRITE = 1 << 1,
} msr_access_t;

// The MSRs guest 1 reaches without an exit. The world switch saves every one that
// it can write, and the VMCS holds the rest.
msr_access_t guest1_msr_access(uint32_t msr);

// The kernel passes rdmsr_checked().
typedef bool (*msr_try_read_fn)(uint32_t msr, uint64_t *value_out);

// For the others. Return false for a #GP.
bool guest1_rdmsr(uint32_t msr, msr_try_read_fn read, uint64_t *value);
bool guest1_wrmsr(uint32_t msr, uint64_t value);

#endif // GUEST_GUEST1_POLICY_H
