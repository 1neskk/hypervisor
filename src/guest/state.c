#include "guest/state.h"
#include "arch/cpuid.h"
#include "arch/cr.h"
#include "arch/msr.h"
#include "arch/percpu.h"
#include "mem.h"
#include "mm/hhdm.h"
#include "mm/page.h"
#include "mm/pmm.h"
#include "vmx/instr.h"
#include "vmx/vmcs.h"

// What guest 1 can write, and what of guest 0's would still act on guest 1: its
// performance counters, processor trace, branch recording, CPUID faulting and #AC on
// split locks.
static const uint32_t switched_msrs[] = {
    IA32_STAR,
    IA32_LSTAR,
    IA32_CSTAR,
    IA32_FMASK,
    IA32_KERNEL_GS_BASE,
    IA32_TSC_AUX,
    IA32_SPEC_CTRL,
    IA32_XSS,
    IA32_UMWAIT_CONTROL,
    IA32_PERF_GLOBAL_CTRL,
    IA32_RTIT_CTL,
    IA32_LBR_CTL,
    MSR_MISC_FEATURES_ENABLES,
    MSR_MEMORY_CTRL,
};
_Static_assert(sizeof switched_msrs / sizeof switched_msrs[0] == SWITCHED_MSR_COUNT, "vcpu_state_t has a slot each");

// SDM Vol. 1, "Legacy Region of an XSAVE Area"
#define XSAVE_MXCSR_OFFSET 24u
#define MXCSR_RESET_VALUE  0x1F80u

static bool     has_ibpb;
static uint64_t components; // the same on P-cores and E-cores, as is the area's size
static uint32_t xsave_pages;

kstatus_t state_init(void) {
    if (!(cpuid(CPUID_LEAF_FEATURES, 0).ecx & CPUID_FEATURES_ECX_XSAVE)) {
        return KSTATUS_NOT_SUPPORTED;
    }
    cpuid_regs_t xsave = cpuid(CPUID_LEAF_XSAVE, 0);
    components = (uint64_t)xsave.edx << 32 | xsave.eax;
    xsave_pages = (uint32_t)((xsave.ecx + PAGE_SIZE - 1) / PAGE_SIZE);
    has_ibpb = cpuid(CPUID_LEAF_STRUCTURED_EXT, 0).edx & CPUID_STRUCTURED_EXT_EDX_SPEC_CTRL;
    return KSTATUS_SUCCESS;
}

void state_init_cpu(void) {
    percpu_t *cpu = this_cpu();
    for (uint32_t i = 0; i < SWITCHED_MSR_COUNT; i++) {
        uint64_t value;
        if (rdmsr_checked(switched_msrs[i], &value)) {
            cpu->switched_msrs |= 1u << i;
        }
    }
}

static bool has_msr(uint32_t i) {
    return this_cpu()->switched_msrs & (1u << i);
}

kstatus_t state_new(vcpu_state_t *state) {
    uint64_t phys;
    kstatus_t status = pmm_alloc(xsave_pages, PAGE_SIZE, &phys);
    if (kstatus_succeeded(status)) {
        state->xsave = phys_to_virt(phys);
    }
    return status;
}

// XRSTOR gives every component whose bit in the header is 0 its reset value, except
// MXCSR, which it always loads. SDM Vol. 1, "Standard Form of XRSTOR"
void state_reset(vcpu_state_t *state) {
    void *xsave = state->xsave;
    memset(xsave, 0, xsave_pages * PAGE_SIZE);
    const uint32_t mxcsr = MXCSR_RESET_VALUE;
    memcpy((uint8_t *)xsave + XSAVE_MXCSR_OFFSET, &mxcsr, sizeof mxcsr);
    *state = (vcpu_state_t){.dr6 = DR6_RESET_VALUE, .xcr0 = XCR0_X87, .xsave = xsave};
}

void state_save(vcpu_state_t *state, const guest_regs_t *regs) {
    state->regs = *regs;
    state->cr0_cache_bits = vmcs_read(VMCS_GUEST_CR0) & CR0_CACHE_BITS;
    state->cr2 = read_cr2();
    state->dr0 = read_dr0();
    state->dr1 = read_dr1();
    state->dr2 = read_dr2();
    state->dr3 = read_dr3();
    state->dr6 = read_dr6();
    state->xcr0 = xgetbv(XCR_XFEATURE_ENABLED_MASK);
    // Components the guest turned off again may still hold its data.
    xsetbv(XCR_XFEATURE_ENABLED_MASK, components);
    xsave(state->xsave, components);
    for (uint32_t i = 0; i < SWITCHED_MSR_COUNT; i++) {
        state->msrs[i] = has_msr(i) ? rdmsr(switched_msrs[i]) : 0;
    }
}

void state_load(const vcpu_state_t *state, const vcpu_state_t *saved, guest_regs_t *regs) {
    *regs = state->regs;
    load_cr0_cache_bits(state->cr0_cache_bits);
    write_cr2(state->cr2);
    write_dr0(state->dr0);
    write_dr1(state->dr1);
    write_dr2(state->dr2);
    write_dr3(state->dr3);
    write_dr6(state->dr6);
    xrstor(state->xsave, components);
    xsetbv(XCR_XFEATURE_ENABLED_MASK, state->xcr0);
    for (uint32_t i = 0; i < SWITCHED_MSR_COUNT; i++) {
        if (has_msr(i) && state->msrs[i] != saved->msrs[i]) {
            wrmsr(switched_msrs[i], state->msrs[i]);
        }
    }
    // The other guest's branches must not steer this one's.
    if (has_ibpb) {
        wrmsr(IA32_PRED_CMD, IA32_PRED_CMD_IBPB);
    }
}
