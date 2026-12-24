#include "guest/guest1_policy.h"
#include "arch/msr.h"
#include "arch/mtrr.h"

// CPUID.06H:EAX, the APIC timer runs in every C-state.
#define POWER_EAX_ARAT (1u << 2)

// SDM Vol. 2A, "CPUID—CPU Identification", leaf 07H. Kept, not removed, so a feature
// that a later CPU adds stays off until the switch can handle it.
#define EXT_EBX_KEPT  0xFDBF2FFBu // without SGX, RDT, MPX and Intel PT
#define EXT_ECX_KEPT  0x1A405F7Eu // without CET, 5-level paging, TME, bus lock detection, ENQCMD and PKS
#define EXT_EDX_KEPT  0xBC00C410u // FSRM, MD_CLEAR, SERIALIZE, hybrid, and the speculation controls
#define EXT1_EAX_KEPT 0x00001C30u // AVX-VNNI, AVX512-BF16 and the fast string operations
#define EXT2_EDX_KEPT 0x0000001Fu // the bits of IA32_SPEC_CTRL

#define XSAVE_FEATURES_SUBLEAF 1u
#define XSAVE_EAX_KEPT         0xFu       // XSAVEOPT, XSAVEC, XGETBV with ECX = 1 and XSAVES, but not XFD
#define XSAVE_ECX_SUPERVISOR   (1u << 0) // the component belongs to IA32_XSS

// What leaf 15H says for a CPU that doesn't: a 1 MHz crystal, and the TSC in kHz.
#define SYNTHETIC_CRYSTAL_HZ  1000000u
#define SYNTHETIC_DENOMINATOR 1000u

static cpuid_regs_t structured_features(uint32_t subleaf, cpuid_regs_t cpu) {
    switch (subleaf) {
    case 0:
        return (cpuid_regs_t){
            .eax = cpu.eax,
            .ebx = cpu.ebx & EXT_EBX_KEPT,
            .ecx = cpu.ecx & EXT_ECX_KEPT,
            .edx = cpu.edx & EXT_EDX_KEPT,
        };
    case 1:
        return (cpuid_regs_t){.eax = cpu.eax & EXT1_EAX_KEPT};
    case 2:
        return (cpuid_regs_t){.edx = cpu.edx & EXT2_EDX_KEPT};
    default:
        return (cpuid_regs_t){0};
    }
}

cpuid_regs_t guest1_cpuid(uint32_t leaf, uint32_t subleaf, cpuid_regs_t cpu, uint64_t tsc_hz) {
    if (leaf >= CPUID_LEAF_EXT_MAX) {
        return cpu;
    }
    switch (leaf) {
    case CPUID_LEAF_FEATURES:
        cpu.ecx &= ~(CPUID_FEATURES_ECX_DTES64 | CPUID_FEATURES_ECX_MONITOR | CPUID_FEATURES_ECX_DS_CPL
                     | CPUID_FEATURES_ECX_EIST | CPUID_FEATURES_ECX_TM2 | CPUID_FEATURES_ECX_SDBG
                     | CPUID_FEATURES_ECX_PDCM);
        cpu.ecx |= CPUID_FEATURES_ECX_HYPERVISOR; // Linux then leaves the microcode alone
        cpu.edx &= ~(CPUID_FEATURES_EDX_MCE | CPUID_FEATURES_EDX_MCA | CPUID_FEATURES_EDX_DS | CPUID_FEATURES_EDX_ACPI
                     | CPUID_FEATURES_EDX_TM | CPUID_FEATURES_EDX_PBE);
        return cpu;
    case CPUID_LEAF_POWER:
        return (cpuid_regs_t){.eax = cpu.eax & POWER_EAX_ARAT};
    case CPUID_LEAF_STRUCTURED_EXT:
        return structured_features(subleaf, cpu);
    case CPUID_LEAF_XSAVE:
        if (subleaf == XSAVE_FEATURES_SUBLEAF) {
            return (cpuid_regs_t){.eax = cpu.eax & XSAVE_EAX_KEPT, .ebx = cpu.ebx}; // nothing in IA32_XSS
        }
        if (subleaf > XSAVE_FEATURES_SUBLEAF && (cpu.ecx & XSAVE_ECX_SUPERVISOR)) {
            return (cpuid_regs_t){0};
        }
        return cpu;
    case CPUID_LEAF_TSC_CRYSTAL:
        if (cpu.eax && cpu.ebx && cpu.ecx) {
            return cpu;
        }
        return (cpuid_regs_t){
            .eax = SYNTHETIC_DENOMINATOR,
            .ebx = (uint32_t)(tsc_hz / SYNTHETIC_DENOMINATOR),
            .ecx = SYNTHETIC_CRYSTAL_HZ,
        };
    // The vendor, caches, topology, frequencies and core type.
    case CPUID_LEAF_VENDOR:
    case CPUID_LEAF_CACHE_DESCRIPTORS:
    case CPUID_LEAF_CACHE_PARAMETERS:
    case CPUID_LEAF_EXT_TOPOLOGY:
    case CPUID_LEAF_FREQUENCY:
    case CPUID_LEAF_TLB:
    case CPUID_LEAF_HYBRID:
    case CPUID_LEAF_TOPOLOGY_V2:
        return cpu;
    default:
        return (cpuid_regs_t){0};
    }
}

msr_access_t guest1_msr_access(uint32_t msr) {
    switch (msr) {
    case IA32_TSC: // an exit on writes
    case IA32_PLATFORM_ID:
        return MSR_READ;
    case IA32_PRED_CMD:
    case IA32_FLUSH_CMD:
        return MSR_WRITE;
    case IA32_SPEC_CTRL:
    case IA32_UMWAIT_CONTROL:
    case IA32_SYSENTER_CS:
    case IA32_SYSENTER_ESP:
    case IA32_SYSENTER_EIP:
    case IA32_PAT:
    case IA32_EFER:
    case IA32_STAR:
    case IA32_LSTAR:
    case IA32_CSTAR:
    case IA32_FMASK:
    case IA32_FS_BASE:
    case IA32_GS_BASE:
    case IA32_KERNEL_GS_BASE:
    case IA32_TSC_AUX:
        return MSR_READ | MSR_WRITE;
    default:
        return MSR_DENIED;
    }
}

// No variable or fixed ranges, and everything is write-back.
#define MTRR_DEF_TYPE_WB (IA32_MTRR_DEF_TYPE_E | MTRR_TYPE_WB)

bool guest1_rdmsr(uint32_t msr, msr_try_read_fn read, uint64_t *value) {
    switch (msr) {
    case IA32_BIOS_SIGN_ID:
        return read(msr, value);
    case IA32_ARCH_CAPABILITIES:
        if (!read(msr, value)) {
            return false;
        }
        *value &= IA32_ARCH_CAPABILITIES_IMMUNITIES;
        return true;
    case IA32_FEATURE_CONTROL:
        *value = IA32_FEATURE_CONTROL_LOCK; // no VMX
        return true;
    case IA32_MISC_ENABLE:
        *value = IA32_MISC_ENABLE_FAST_STRINGS | IA32_MISC_ENABLE_BTS_UNAVAIL | IA32_MISC_ENABLE_PEBS_UNAVAIL;
        return true;
    case IA32_MTRR_DEF_TYPE:
        *value = MTRR_DEF_TYPE_WB;
        return true;
    case IA32_MTRRCAP:
    case MSR_PLATFORM_INFO:
    case MSR_MISC_FEATURES_ENABLES:
    case IA32_DEBUGCTL:
    case IA32_XSS:
        *value = 0;
        return true;
    default:
        return false;
    }
}

bool guest1_wrmsr(uint32_t msr, uint64_t value) {
    switch (msr) {
    case IA32_BIOS_SIGN_ID: // 0, before CPUID loads the revision
    case IA32_MISC_ENABLE:
    case IA32_MTRR_DEF_TYPE:
        return true;
    case MSR_MISC_FEATURES_ENABLES:
    case IA32_DEBUGCTL:
    case IA32_XSS:
        return value == 0;
    default:
        return false;
    }
}
