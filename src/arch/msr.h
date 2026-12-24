#ifndef ARCH_MSR_H
#define ARCH_MSR_H

#include <stdbool.h>
#include <stdint.h>

// SDM Vol. 3A, "Local APIC Status and Location" and "Detecting and Enabling
// x2APIC Mode"
#define IA32_APIC_BASE           0x01Bu
#define IA32_APIC_BASE_BSP       (1ull << 8)  // the bootstrap processor
#define IA32_APIC_BASE_EXTD      (1ull << 10) // x2APIC mode
#define IA32_APIC_BASE_ENABLE    (1ull << 11)
#define IA32_APIC_BASE_ADDR_MASK 0x000FFFFFFFFFF000ull // the xAPIC's register page

// One MSR per register of arch/apic.h.
// SDM Vol. 3A, "x2APIC Register Address Space"
#define IA32_X2APIC_FIRST 0x800u
#define IA32_X2APIC_LAST  0x8FFu

// SDM Vol. 3B, "Time-Stamp Counter", and Vol. 3A, "TSC-Deadline Mode"
#define IA32_TSC          0x010u
#define IA32_TSC_ADJUST   0x03Bu // what software added to the TSC since reset
#define IA32_TSC_DEADLINE 0x6E0u

// SDM Vol. 4, "Architectural MSRs"
#define IA32_S_CET                    0x6A2u // supervisor-mode control-flow enforcement
#define IA32_S_CET_RESERVED_MASK      0x3C0ull // bits 9:6
#define IA32_S_CET_SUPPRESS           (1ull << 10)
#define IA32_S_CET_TRACKER            (1ull << 11)
#define SSP_ALIGN_MASK                3ull // of the shadow-stack pointer
#define IA32_INTERRUPT_SSP_TABLE_ADDR 0x6A8u

#define IA32_FEATURE_CONTROL                   0x03Au
#define IA32_FEATURE_CONTROL_LOCK              (1ull << 0)
#define IA32_FEATURE_CONTROL_VMXON_IN_SMX      (1ull << 1)
#define IA32_FEATURE_CONTROL_VMXON_OUTSIDE_SMX (1ull << 2)

#define IA32_SYSENTER_CS  0x174u
#define IA32_SYSENTER_ESP 0x175u
#define IA32_SYSENTER_EIP 0x176u
#define IA32_DEBUGCTL     0x1D9u
#define IA32_PAT          0x277u

// WB, WT, UC-, UC, repeated. SDM Vol. 3A, "IA32_PAT MSR"
#define IA32_PAT_RESET_VALUE 0x0007040600070406ull

// Each byte holds a memory type: UC 0, WC 1, WT 4, WP 5, WB 6 or UC- 7. Bit n of
// IA32_PAT_VALID_TYPES is set when type n is valid.
#define IA32_PAT_ENTRIES     8
#define IA32_PAT_ENTRY_BITS  8
#define IA32_PAT_TYPE_MASK   0x7u // bits 7:3 of each entry are reserved
#define IA32_PAT_VALID_TYPES 0xF3u

// Reserved bits as on Intel Core processors, the i7-12700K among them.
// SDM Vol. 3B, "IA32_DEBUGCTL MSR"
#define IA32_DEBUGCTL_BTF           (1ull << 1) // TF single-steps branches, not instructions
#define IA32_DEBUGCTL_RESERVED_MASK 0xFFFFFFFFFFFF0038ull

// SDM Vol. 3A, "Extended Feature Enable Register"
#define IA32_EFER     0xC0000080u
#define IA32_EFER_SCE (1ull << 0)
#define IA32_EFER_LME (1ull << 8)  // IA-32e mode enable; takes effect when paging turns on
#define IA32_EFER_LMA (1ull << 10) // IA-32e mode active, set by the CPU
#define IA32_EFER_NXE (1ull << 11)
#define IA32_EFER_RESERVED_MASK 0xFFFFFFFFFFFFF2FEull // everything but SCE, LME, LMA and NXE, on Intel

// The full 64-bit bases, which loading a selector into FS or GS can't set.
// SDM Vol. 3A, "Segment Loading Instructions in IA-32e Mode"
#define IA32_FS_BASE 0xC0000100u
#define IA32_GS_BASE 0xC0000101u

// The kernel passes rdmsr(), and host tests pass a fake.
typedef uint64_t (*msr_read_fn)(uint32_t msr);

// An MSR the CPU doesn't implement raises #GP, so check the CPUID bit that
// enumerates it first.
static inline uint64_t rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr) : "memory", "cc");
    return ((uint64_t)hi << 32) | lo;
}

static inline void wrmsr(uint32_t msr, uint64_t value) {
    uint32_t lo = (uint32_t)value;
    uint32_t hi = (uint32_t)(value >> 32);
    __asm__ volatile("wrmsr" : : "c"(msr), "a"(lo), "d"(hi) : "memory", "cc");
}

// For values the VMM doesn't choose: returns false if the CPU raises #GP.
bool wrmsr_checked(uint32_t msr, uint64_t value);

// The WRMSR inside it, and where exception_dispatch() resumes when it faults.
extern const uint8_t wrmsr_checked_insn[];
extern const uint8_t wrmsr_checked_fault[];

#endif // ARCH_MSR_H
