#ifndef ARCH_MSR_H
#define ARCH_MSR_H

#include <stdbool.h>
#include <stdint.h>

// SDM Vol. 3A, "Local APIC Status and Location" and "Detecting and Enabling
// x2APIC Mode".
#define IA32_APIC_BASE           0x01Bu
#define IA32_APIC_BASE_EXTD      (1ull << 10) // x2APIC mode
#define IA32_APIC_BASE_ADDR_MASK 0x000FFFFFFFFFF000ull // the xAPIC's register page

// The x2APIC's Interrupt Command Register. Its fields are in arch/apic.h.
// SDM Vol. 3A, "x2APIC Register Address Space".
#define IA32_X2APIC_ICR 0x830u

#define IA32_FEATURE_CONTROL                   0x03Au
#define IA32_FEATURE_CONTROL_LOCK              (1ull << 0)
#define IA32_FEATURE_CONTROL_VMXON_IN_SMX      (1ull << 1)
#define IA32_FEATURE_CONTROL_VMXON_OUTSIDE_SMX (1ull << 2)

#define IA32_SYSENTER_CS  0x174u
#define IA32_SYSENTER_ESP 0x175u
#define IA32_SYSENTER_EIP 0x176u
#define IA32_DEBUGCTL     0x1D9u
#define IA32_PAT          0x277u

// IA32_PAT after power-up or reset: WB, WT, UC-, UC, repeated.
// SDM Vol. 3A, "IA32_PAT MSR".
#define IA32_PAT_RESET_VALUE 0x0007040600070406ull

// Each byte of IA32_PAT holds a memory type: 0 (UC), 1 (WC), 4 (WT), 5 (WP),
// 6 (WB) or 7 (UC-). Bit n of IA32_PAT_VALID_TYPES is set when type n is valid.
#define IA32_PAT_ENTRIES     8
#define IA32_PAT_ENTRY_BITS  8
#define IA32_PAT_TYPE_MASK   0x7u // bits 7:3 of each entry are reserved
#define IA32_PAT_VALID_TYPES 0xF3u

// IA32_DEBUGCTL bits on Intel Core processors, the i7-12700K among them:
// 63:16 and 5:3 are reserved. SDM Vol. 3B, "IA32_DEBUGCTL MSR".
#define IA32_DEBUGCTL_BTF           (1ull << 1) // TF single-steps branches, not instructions
#define IA32_DEBUGCTL_RESERVED_MASK 0xFFFFFFFFFFFF0038ull

// IA32_EFER. SDM Vol. 3A, "Extended Feature Enable Register".
#define IA32_EFER     0xC0000080u
#define IA32_EFER_SCE (1ull << 0)
#define IA32_EFER_LME (1ull << 8)  // IA-32e mode enable; takes effect when paging turns on
#define IA32_EFER_LMA (1ull << 10) // IA-32e mode active, set by the CPU
#define IA32_EFER_NXE (1ull << 11)
#define IA32_EFER_RESERVED_MASK 0xFFFFFFFFFFFFF2FEull // everything but SCE, LME, LMA and NXE, on Intel

// The full 64-bit FS and GS bases, which a selector load into FS or GS can't
// set (SDM Vol. 3A, "Segment Loading Instructions in IA-32e Mode"). Every CPU
// that runs in 64-bit mode has them. Indices from SDM Vol. 4, "Model-Specific
// Registers (MSRs)".
#define IA32_FS_BASE 0xC0000100u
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

// Writes to it, and returns false if the CPU raises #GP on the value. For values
// the VMM doesn't choose. wrmsr_checked.asm.
bool wrmsr_checked(uint32_t msr, uint64_t value);

// The WRMSR inside it, and where exception_dispatch() resumes when that faults.
extern const uint8_t wrmsr_checked_insn[];
extern const uint8_t wrmsr_checked_fault[];

#endif // ARCH_MSR_H
