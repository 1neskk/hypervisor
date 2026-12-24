#ifndef ARCH_CPUID_H
#define ARCH_CPUID_H

#include <stdint.h>

#define CPUID_LEAF_VENDOR       0x00000000u // EAX: the highest basic leaf; EBX, EDX, ECX: the vendor string
#define CPUID_LEAF_FEATURES     0x00000001u // EBX[31:24]: initial APIC ID; ECX, EDX: feature flags
#define CPUID_LEAF_STRUCTURED_EXT 0x00000007u // subleaf 0, EBX, ECX, EDX: structured extended feature flags
#define CPUID_LEAF_XSAVE        0x0000000Du // subleaf 0, EDX:EAX: the XCR0 bits the CPU supports
#define CPUID_LEAF_EXT_TOPOLOGY 0x0000000Bu // EDX: this logical processor's x2APIC ID
#define CPUID_LEAF_CACHE_DESCRIPTORS 0x00000002u
#define CPUID_LEAF_CACHE_PARAMETERS  0x00000004u
#define CPUID_LEAF_POWER        0x00000006u // thermal and power management
#define CPUID_LEAF_TSC_CRYSTAL  0x00000015u // EBX/EAX: the TSC's ratio to the crystal; ECX: the crystal's frequency in Hz
#define CPUID_LEAF_FREQUENCY    0x00000016u
#define CPUID_LEAF_TLB          0x00000018u
#define CPUID_LEAF_HYBRID       0x0000001Au // P-core or E-core
#define CPUID_LEAF_TOPOLOGY_V2  0x0000001Fu
// No Intel CPU, present or future, defines these leaves. Hypervisors answer them.
// SDM Vol. 2A, "CPUID—CPU Identification"
#define CPUID_LEAF_HYPERVISOR_FIRST 0x40000000u
#define CPUID_LEAF_HYPERVISOR_LAST  0x4FFFFFFFu
#define CPUID_LEAF_EXT_MAX      0x80000000u // EAX: the highest extended leaf the CPU implements
#define CPUID_LEAF_EXT_FEATURES 0x80000001u // ECX, EDX: extended feature flags
#define CPUID_LEAF_ADDRESS_SIZES 0x80000008u // EAX[7:0]: MAXPHYADDR, the physical-address width

// "GenuineIntel", lowest byte first, in the order EBX, EDX, ECX.
#define CPUID_VENDOR_INTEL_EBX 0x756E6547u // "Genu"
#define CPUID_VENDOR_INTEL_EDX 0x49656E69u // "ineI"
#define CPUID_VENDOR_INTEL_ECX 0x6C65746Eu // "ntel"

// SDM Vol. 3C, "Discovering Support for VMX"
#define CPUID_FEATURES_EDX_MTRR    (1u << 12) // the MTRRs and IA32_MTRRCAP exist
#define CPUID_FEATURES_ECX_VMX     (1u << 5)  // the CPU implements VMX and its capability MSRs
#define CPUID_FEATURES_ECX_SMX     (1u << 6)  // CR4.SMXE and GETSEC (SDM Vol. 2D, "Safer Mode Extensions Reference")
#define CPUID_FEATURES_ECX_DTES64  (1u << 2)
#define CPUID_FEATURES_ECX_MONITOR (1u << 3)
#define CPUID_FEATURES_ECX_DS_CPL  (1u << 4)
#define CPUID_FEATURES_ECX_EIST    (1u << 7)
#define CPUID_FEATURES_ECX_TM2     (1u << 8)
#define CPUID_FEATURES_ECX_SDBG    (1u << 11)
#define CPUID_FEATURES_ECX_PDCM    (1u << 15) // IA32_PERF_CAPABILITIES exists
#define CPUID_FEATURES_ECX_HYPERVISOR (1u << 31) // always 0 on a CPU, so hypervisors set it
#define CPUID_FEATURES_EDX_MCE     (1u << 7)
#define CPUID_FEATURES_EDX_MCA     (1u << 14)
#define CPUID_FEATURES_EDX_DS      (1u << 21)
#define CPUID_FEATURES_EDX_ACPI    (1u << 22) // thermal monitor and clock control MSRs
#define CPUID_FEATURES_EDX_TM      (1u << 29)
#define CPUID_FEATURES_EDX_PBE     (1u << 31)
#define CPUID_FEATURES_ECX_X2APIC  (1u << 21) // the local APIC has an x2APIC mode
#define CPUID_FEATURES_ECX_XSAVE   (1u << 26) // XSAVE, XRSTOR, XSETBV and XGETBV, and XCR0
#define CPUID_FEATURES_ECX_OSXSAVE (1u << 27) // a copy of CR4.OSXSAVE
#define CPUID_STRUCTURED_EXT_ECX_OSPKE (1u << 4) // a copy of CR4.PKE
#define CPUID_STRUCTURED_EXT_EBX_TSC_ADJUST (1u << 1) // IA32_TSC_ADJUST exists

#define CPUID_STRUCTURED_EXT_EDX_SPEC_CTRL (1u << 26) // IA32_SPEC_CTRL and IA32_PRED_CMD exist

#define CPUID_EXT_FEATURES_EDX_PAGE1GB (1u << 26) // 1 GiB pages with 4-level paging

// The initial APIC ID, only 8 bits wide. SDM Vol. 3A, "Local APIC ID"
#define CPUID_FEATURES_EBX_APIC_ID_SHIFT 24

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

// MAXPHYADDR is 36 on a CPU without leaf 80000008H.
// SDM Vol. 3A, "Enumeration of Paging Features by CPUID"
#define CPUID_ADDRESS_SIZES_PHYS_MASK 0xFFu
#define CPUID_DEFAULT_PHYS_BITS       36u

static inline uint32_t cpuid_phys_bits(void) {
    if (cpuid(CPUID_LEAF_EXT_MAX, 0).eax >= CPUID_LEAF_ADDRESS_SIZES) {
        return cpuid(CPUID_LEAF_ADDRESS_SIZES, 0).eax & CPUID_ADDRESS_SIZES_PHYS_MASK;
    }
    return CPUID_DEFAULT_PHYS_BITS;
}

// Leaf 0BH has all 32 bits and exists if its EBX is nonzero. Leaf 1 has only the
// low 8 bits. SDM Vol. 3A, "Consistency of APIC IDs and CPUID"
static inline uint32_t cpuid_apic_id(void) {
    if (cpuid(CPUID_LEAF_VENDOR, 0).eax >= CPUID_LEAF_EXT_TOPOLOGY) {
        cpuid_regs_t regs = cpuid(CPUID_LEAF_EXT_TOPOLOGY, 0);
        if (regs.ebx != 0) {
            return regs.edx;
        }
    }
    return cpuid(CPUID_LEAF_FEATURES, 0).ebx >> CPUID_FEATURES_EBX_APIC_ID_SHIFT;
}

#endif // ARCH_CPUID_H
