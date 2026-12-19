#ifndef ARCH_CPUID_H
#define ARCH_CPUID_H

#include <stdint.h>

// CPUID leaves and feature bits the VMM reads.
#define CPUID_LEAF_VENDOR       0x00000000u // EBX, EDX, ECX: the vendor string, e.g. "GenuineIntel"
#define CPUID_LEAF_FEATURES     0x00000001u // ECX, EDX: feature flags
#define CPUID_LEAF_EXT_MAX      0x80000000u // EAX: the highest extended leaf the CPU implements
#define CPUID_LEAF_EXT_FEATURES 0x80000001u // ECX, EDX: extended feature flags

// "GenuineIntel", four ASCII bytes per register, lowest byte first, in the
// order EBX, EDX, ECX.
#define CPUID_VENDOR_INTEL_EBX 0x756E6547u // "Genu"
#define CPUID_VENDOR_INTEL_EDX 0x49656E69u // "ineI"
#define CPUID_VENDOR_INTEL_ECX 0x6C65746Eu // "ntel"

// SDM Vol. 3C, "Discovering Support for VMX".
#define CPUID_FEATURES_ECX_VMX (1u << 5) // the CPU implements VMX and its capability MSRs

#define CPUID_EXT_FEATURES_EDX_PAGE1GB (1u << 26) // 1 GiB pages with 4-level paging

typedef struct {
    uint32_t eax, ebx, ecx, edx;
} cpuid_regs_t;

static inline cpuid_regs_t cpuid(uint32_t leaf, uint32_t subleaf) {
    cpuid_regs_t regs;
    __asm__ volatile("cpuid"
                     : "=a"(regs.eax), "=b"(regs.ebx), "=c"(regs.ecx), "=d"(regs.edx)
                     : "a"(leaf), "c"(subleaf)
                     : "memory", "cc");
    return regs;
}

#endif // ARCH_CPUID_H
