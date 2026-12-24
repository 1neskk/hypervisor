#include "arch/msr.h"
#include "guest/guest1_policy.h"
#include "test.h"

#define TSC_HZ 3609600000ull

static const cpuid_regs_t all = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};

static cpuid_regs_t ask(uint32_t leaf, uint32_t subleaf) {
    return guest1_cpuid(leaf, subleaf, all, TSC_HZ);
}

static bool none(cpuid_regs_t regs) {
    return !(regs.eax | regs.ebx | regs.ecx | regs.edx);
}

// Bit numbers from SDM Vol. 2A, "CPUID—CPU Identification", not from the masks.
static void test_features(void) {
    cpuid_regs_t regs = ask(1, 0);
    CHECK(!(regs.ecx & (1u << 3)));  // MONITOR
    CHECK(!(regs.ecx & (1u << 15))); // PDCM
    CHECK(regs.ecx & (1u << 31));    // a hypervisor is present
    CHECK(regs.ecx & (1u << 24));    // the TSC deadline
    CHECK(!(regs.edx & (1u << 7)));  // MCE
    CHECK(!(regs.edx & (1u << 14))); // MCA
    CHECK(regs.edx & (1u << 9));     // APIC
    CHECK(guest1_cpuid(1, 0, (cpuid_regs_t){0}, TSC_HZ).ecx == 1u << 31);

    regs = ask(7, 0);
    CHECK_EQ(regs.eax, UINT32_MAX);
    CHECK(!(regs.ebx & (1u << 2 | 1u << 12 | 1u << 15 | 1u << 25))); // SGX, RDT, PT
    CHECK(regs.ebx & (1u << 5));                                     // AVX2
    CHECK(!(regs.ecx & (1u << 7 | 1u << 16 | 1u << 31)));            // shadow stacks, LA57, PKS
    CHECK(regs.ecx & (1u << 2));                                     // UMIP
    CHECK(!(regs.edx & (1u << 5 | 1u << 18 | 1u << 19 | 1u << 20 | 1u << 30))); // UINTR, PCONFIG, LBR, IBT
    CHECK(regs.edx & (1u << 26));                                    // IBRS
    CHECK(regs.edx & (1u << 15));                                    // hybrid
    CHECK(!(ask(7, 1).eax & (1u << 17 | 1u << 26)));                 // FRED, LAM
    CHECK(none(ask(7, 3)));
}

static void test_leaves(void) {
    CHECK_EQ(ask(6, 0).eax, 1u << 2); // only that the APIC timer always runs
    CHECK_EQ(ask(6, 0).ecx, 0);
    static const uint32_t hidden[] = {5, 0xA, 0xF, 0x10, 0x12, 0x14, 0x19, 0x1B, 0x1C, 0x20, 0x23, 0x24};
    for (uint32_t i = 0; i < sizeof hidden / sizeof hidden[0]; i++) {
        CHECK(none(ask(hidden[i], 0)));
    }
    static const uint32_t passed[] = {0, 2, 4, 0xB, 0x16, 0x18, 0x1A, 0x1F, 0x80000000, 0x80000008};
    for (uint32_t i = 0; i < sizeof passed / sizeof passed[0]; i++) {
        CHECK_EQ(ask(passed[i], 0).edx, UINT32_MAX);
    }
    // XSAVE's user components stay, its supervisor ones don't.
    CHECK_EQ(ask(0xD, 0).eax, UINT32_MAX);
    CHECK_EQ(ask(0xD, 1).eax, 0xF);
    CHECK_EQ(ask(0xD, 1).ecx, 0);
    CHECK(none(ask(0xD, 11)));
    CHECK_EQ(guest1_cpuid(0xD, 2, (cpuid_regs_t){256, 576, 0, 0}, TSC_HZ).ebx, 576);
}

// Linux multiplies ECX / 1000 by EBX in 32 bits and divides by EAX.
static void test_tsc_frequency(void) {
    cpuid_regs_t regs = guest1_cpuid(0x15, 0, (cpuid_regs_t){2, 188, 0, 0}, TSC_HZ);
    CHECK_EQ(regs.ecx / 1000 * regs.ebx / regs.eax, TSC_HZ / 1000);
    regs = guest1_cpuid(0x15, 0, (cpuid_regs_t){2, 188, 38400000, 0}, TSC_HZ);
    CHECK_EQ(regs.eax, 2);
    CHECK_EQ(regs.ebx, 188);
    CHECK_EQ(regs.ecx, 38400000);
}

static bool reads_all_ones(uint32_t msr, uint64_t *value) {
    (void)msr;
    *value = UINT64_MAX;
    return true;
}

static bool faults(uint32_t msr, uint64_t *value) {
    (void)msr;
    (void)value;
    return false;
}

static void test_msrs(void) {
    uint64_t value = 1;
    // What could break the VMM or guest 0 always exits, and then faults.
    static const uint32_t denied[] = {IA32_PERF_GLOBAL_CTRL, IA32_RTIT_CTL, 0x79, 0x9E, 0x1FC, 0x610, 0x770, 0x774,
                                      0x6A0, 0x6E1, 0x800, 0x830, 0x480, 0xC80, 0x12345678};
    for (uint32_t i = 0; i < sizeof denied / sizeof denied[0]; i++) {
        CHECK_EQ(guest1_msr_access(denied[i]), MSR_DENIED);
        CHECK(!guest1_rdmsr(denied[i], reads_all_ones, &value));
        CHECK(!guest1_wrmsr(denied[i], 0));
    }
    CHECK_EQ(guest1_msr_access(IA32_LSTAR), MSR_READ | MSR_WRITE);
    CHECK_EQ(guest1_msr_access(IA32_TSC), MSR_READ); // a write moves the vCPU's offset
    CHECK_EQ(guest1_msr_access(IA32_APIC_BASE), MSR_DENIED);
    CHECK_EQ(guest1_msr_access(IA32_XSS), MSR_DENIED);

    CHECK(guest1_rdmsr(IA32_FEATURE_CONTROL, faults, &value));
    CHECK_EQ(value, 1);
    CHECK(guest1_rdmsr(IA32_ARCH_CAPABILITIES, reads_all_ones, &value));
    CHECK(value & 1ull << 0);     // RDCL_NO
    CHECK(value & 1ull << 62);    // ITS_NO
    CHECK(!(value & 1ull << 7));  // TSX_CTRL would name an MSR that isn't there
    CHECK(!(value & 1ull << 10)); // so would MISC_PACKAGE_CTLS
    CHECK(!(value & 1ull << 23)); // and OVERCLOCKING_STATUS
    CHECK(!guest1_rdmsr(IA32_ARCH_CAPABILITIES, faults, &value));

    CHECK(guest1_wrmsr(IA32_XSS, 0));
    CHECK(!guest1_wrmsr(IA32_XSS, 1u << 11));
    CHECK(!guest1_wrmsr(IA32_DEBUGCTL, 1));
}

int main(void) {
    test_features();
    test_leaves();
    test_tsc_frequency();
    test_msrs();
    return test_result();
}
