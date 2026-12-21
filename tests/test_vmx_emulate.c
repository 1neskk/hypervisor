#include "arch/cpuid.h"
#include "arch/cr.h"
#include "arch/idt.h"
#include "arch/msr.h"
#include "test.h"
#include "vmx/emulate.h"
#include "vmx/vmcs.h"

// ---- CPUID ----

static const cpuid_regs_t all_ones = {.eax = ~0u, .ebx = ~0u, .ecx = ~0u, .edx = ~0u};
static const cpuid_regs_t all_zeros = {0};

static void check_regs(cpuid_regs_t actual, cpuid_regs_t expected) {
    CHECK_EQ(actual.eax, expected.eax);
    CHECK_EQ(actual.ebx, expected.ebx);
    CHECK_EQ(actual.ecx, expected.ecx);
    CHECK_EQ(actual.edx, expected.edx);
}

static void test_cpuid_features(void) {
    // Neither VMX nor SMX shows, and nothing else is hidden.
    cpuid_regs_t expected = all_ones;
    expected.ecx = ~(CPUID_FEATURES_ECX_VMX | CPUID_FEATURES_ECX_SMX);
    check_regs(guest_cpuid(CPUID_LEAF_FEATURES, 0, CR4_OSXSAVE, all_ones), expected);

    // OSXSAVE is the guest's CR4 bit, whatever the CPU says under the VMM's.
    expected.ecx &= ~CPUID_FEATURES_ECX_OSXSAVE;
    check_regs(guest_cpuid(CPUID_LEAF_FEATURES, 0, ~CR4_OSXSAVE, all_ones), expected);
    check_regs(guest_cpuid(CPUID_LEAF_FEATURES, 0, CR4_OSXSAVE, all_zeros),
               (cpuid_regs_t){.ecx = CPUID_FEATURES_ECX_OSXSAVE});

    // The leaf has no subleaves: ECX changes nothing.
    check_regs(guest_cpuid(CPUID_LEAF_FEATURES, 5, 0, all_ones), expected);
}

static void test_cpuid_structured_ext(void) {
    cpuid_regs_t expected = all_ones;
    expected.ecx = ~CPUID_STRUCTURED_EXT_ECX_OSPKE;
    check_regs(guest_cpuid(CPUID_LEAF_STRUCTURED_EXT, 0, ~CR4_PKE, all_ones), expected);
    check_regs(guest_cpuid(CPUID_LEAF_STRUCTURED_EXT, 0, CR4_PKE, all_zeros),
               (cpuid_regs_t){.ecx = CPUID_STRUCTURED_EXT_ECX_OSPKE});

    // Only subleaf 0 has OSPKE.
    check_regs(guest_cpuid(CPUID_LEAF_STRUCTURED_EXT, 1, 0, all_ones), all_ones);
}

static void test_cpuid_other_leaves(void) {
    check_regs(guest_cpuid(CPUID_LEAF_VENDOR, 0, 0, all_ones), all_ones);
    check_regs(guest_cpuid(CPUID_LEAF_XSAVE, 0, 0, all_ones), all_ones);
    check_regs(guest_cpuid(CPUID_LEAF_EXT_FEATURES, 0, 0, all_ones), all_ones);
}

// ---- Exceptions ----

// test_vmx_entry_check.c runs these values through the VM-entry checks.
static void test_exception_info(void) {
    const uint32_t hw = VMX_INTR_INFO_VALID | VMX_INTR_TYPE_HW_EXCEPTION << VMX_INTR_INFO_TYPE_SHIFT;

    CHECK_EQ(hw_exception_info(VECTOR_GP, true, CR0_PG | CR0_PE), hw | VMX_INTR_INFO_ERROR_CODE | VECTOR_GP);
    CHECK_EQ(hw_exception_info(VECTOR_GP, true, CR0_PE), hw | VMX_INTR_INFO_ERROR_CODE | VECTOR_GP);
    CHECK_EQ(hw_exception_info(VECTOR_UD, false, CR0_PE), hw | VECTOR_UD);

    // Real mode pushes no error code.
    CHECK_EQ(hw_exception_info(VECTOR_GP, true, CR0_RESET_VALUE), hw | VECTOR_GP);
    CHECK_EQ(hw_exception_info(VECTOR_UD, false, CR0_RESET_VALUE), hw | VECTOR_UD);
}

// ---- MOV to CR0 ----

// Access rights of a flat ring 0 code segment.
#define CS_AR_64 0xA09Bu // 64-bit code
#define CS_AR_32 0xC09Bu // 32-bit code, or compatibility mode under EFER.LMA
#define CS_AR_16 0x009Bu // real mode

// Linux's CR0 in 64-bit mode, and that without NE, which is the write that
// makes a MOV to CR0 exit.
#define CR0_LINUX 0x80050033ull
#define CR0_NO_NE (CR0_LINUX & ~CR0_NE)

#define UPPER_BITS 0xFFFFFFFF00000000ull

static const guest_mode_t long_mode = {
    .cr0 = CR0_LINUX, .cr4 = CR4_PAE, .efer = IA32_EFER_LME | IA32_EFER_LMA, .cs_ar = CS_AR_64,
};
static const guest_mode_t compat_mode = {
    .cr0 = CR0_LINUX, .cr4 = CR4_PAE, .efer = IA32_EFER_LME | IA32_EFER_LMA, .cs_ar = CS_AR_32,
};
static const guest_mode_t protected_mode = {.cr0 = CR0_PE | CR0_ET | CR0_NE, .cs_ar = CS_AR_32};
static const guest_mode_t real_mode = {.cr0 = CR0_RESET_VALUE | CR0_NE, .cs_ar = CS_AR_16};

static void expect_done(const guest_mode_t *guest, uint64_t operand, guest_cr0_t expected, int line) {
    guest_cr0_t out = {0};
    cr0_write_t result = guest_write_cr0(guest, operand, &out);
    if (result != CR0_WRITE_DONE || out.cr0 != expected.cr0 || out.efer != expected.efer
        || out.flush_tlb != expected.flush_tlb) {
        fprintf(stderr, "%s:%d: MOV to CR0 of 0x%llx: result %d, CR0 0x%llx, EFER 0x%llx, flush %d\n", __FILE__, line,
                (unsigned long long)operand, (int)result, (unsigned long long)out.cr0, (unsigned long long)out.efer,
                out.flush_tlb);
        test_failures++;
    }
}

// A write that doesn't go through must leave *out alone.
static void expect_refused(const guest_mode_t *guest, uint64_t operand, cr0_write_t expected, int line) {
    guest_cr0_t out = {.cr0 = 0x1234, .efer = 0x5678, .flush_tlb = true};
    cr0_write_t result = guest_write_cr0(guest, operand, &out);
    if (result != expected || out.cr0 != 0x1234 || out.efer != 0x5678 || !out.flush_tlb) {
        fprintf(stderr, "%s:%d: MOV to CR0 of 0x%llx: result %d, expected %d\n", __FILE__, line,
                (unsigned long long)operand, (int)result, (int)expected);
        test_failures++;
    }
}

#define EXPECT_DONE(guest, operand, ...) expect_done((guest), (operand), (guest_cr0_t){__VA_ARGS__}, __LINE__)
#define EXPECT_GP(guest, operand)        expect_refused((guest), (operand), CR0_WRITE_GP, __LINE__)
#define EXPECT_PAE(guest, operand)       expect_refused((guest), (operand), CR0_WRITE_PAE_PAGING, __LINE__)

static void test_cr0_plain_writes(void) {
    // The guest's own value comes back, without the NE the VMM keeps set.
    EXPECT_DONE(&long_mode, CR0_NO_NE, .cr0 = CR0_NO_NE, .efer = long_mode.efer);
    EXPECT_DONE(&real_mode, CR0_ET, .cr0 = CR0_ET);
    EXPECT_DONE(&real_mode, CR0_PE | CR0_ET, .cr0 = CR0_PE | CR0_ET);

    // WP flushes the TLB.
    EXPECT_DONE(&long_mode, CR0_NO_NE & ~CR0_WP, .cr0 = CR0_NO_NE & ~CR0_WP, .efer = long_mode.efer, .flush_tlb = true);
}

static void test_cr0_invalid_combinations(void) {
    EXPECT_GP(&protected_mode, CR0_PG | CR0_ET);          // PG without PE
    EXPECT_GP(&protected_mode, CR0_PE | CR0_ET | CR0_NW); // NW without CD
    EXPECT_DONE(&protected_mode, CR0_PE | CR0_ET | CR0_NW | CR0_CD, .cr0 = CR0_PE | CR0_ET | CR0_NW | CR0_CD);
}

static void test_cr0_paging(void) {
    const uint64_t paging = CR0_PG | CR0_PE | CR0_ET;
    guest_mode_t guest = protected_mode;

    // 32-bit paging, on and off.
    EXPECT_DONE(&guest, paging, .cr0 = paging, .flush_tlb = true);
    guest.cr0 |= CR0_PG;
    EXPECT_DONE(&guest, CR0_PE | CR0_ET, .cr0 = CR0_PE | CR0_ET, .flush_tlb = true);

    // Into IA-32e mode, which needs PAE.
    guest = protected_mode;
    guest.efer = IA32_EFER_LME;
    EXPECT_GP(&guest, paging);
    guest.cr4 = CR4_PAE;
    EXPECT_DONE(&guest, paging, .cr0 = paging, .efer = IA32_EFER_LME | IA32_EFER_LMA, .flush_tlb = true);

    // Out of it, which 64-bit code can't do.
    EXPECT_DONE(&compat_mode, CR0_PE | CR0_ET, .cr0 = CR0_PE | CR0_ET, .efer = IA32_EFER_LME, .flush_tlb = true);
    EXPECT_GP(&long_mode, CR0_PE | CR0_ET);

    // PAE paging outside IA-32e mode loads PDPTEs when PG, CD or NW changes.
    guest = protected_mode;
    guest.cr4 = CR4_PAE;
    EXPECT_PAE(&guest, paging);
    guest.cr0 |= CR0_PG;
    EXPECT_PAE(&guest, paging | CR0_CD);
    EXPECT_DONE(&guest, paging, .cr0 = paging);
}

// Outside 64-bit mode the instruction takes 32 bits of the register, and the
// rest can hold anything 64-bit code left there.
static void test_cr0_operand_size(void) {
    EXPECT_DONE(&compat_mode, UPPER_BITS | CR0_NO_NE, .cr0 = CR0_NO_NE, .efer = compat_mode.efer);
    EXPECT_DONE(&protected_mode, UPPER_BITS | CR0_PE | CR0_ET, .cr0 = CR0_PE | CR0_ET);
    EXPECT_DONE(&real_mode, UPPER_BITS | CR0_ET, .cr0 = CR0_ET);

    // CS.L means nothing outside IA-32e mode.
    guest_mode_t guest = protected_mode;
    guest.cs_ar = CS_AR_64;
    EXPECT_DONE(&guest, UPPER_BITS | CR0_PE | CR0_ET, .cr0 = CR0_PE | CR0_ET);

    // The 32 bits are still checked.
    EXPECT_GP(&compat_mode, UPPER_BITS | CR0_PG | CR0_ET);

    // 64-bit code writes all 64 bits, and bits 63:32 are reserved.
    EXPECT_GP(&long_mode, UPPER_BITS | CR0_NO_NE);
    EXPECT_GP(&long_mode, (1ull << 32) | CR0_NO_NE);
}

static void test_cr0_pcide(void) {
    guest_mode_t guest = compat_mode;
    guest.cr4 |= CR4_PCIDE;
    EXPECT_GP(&guest, CR0_PE | CR0_ET);

    // Only clearing PG faults.
    EXPECT_DONE(&guest, CR0_NO_NE, .cr0 = CR0_NO_NE, .efer = guest.efer);
}

static void test_cr0_cet(void) {
    guest_mode_t guest = long_mode;
    guest.cr4 |= CR4_CET;
    EXPECT_GP(&guest, CR0_NO_NE & ~CR0_WP);

    // Only clearing WP faults.
    EXPECT_DONE(&guest, CR0_NO_NE, .cr0 = CR0_NO_NE, .efer = guest.efer);
}

int main(void) {
    test_cpuid_features();
    test_cpuid_structured_ext();
    test_cpuid_other_leaves();
    test_exception_info();
    test_cr0_plain_writes();
    test_cr0_invalid_combinations();
    test_cr0_paging();
    test_cr0_operand_size();
    test_cr0_pcide();
    test_cr0_cet();
    return test_result();
}
