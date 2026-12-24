#include "guest/vcpu.h"
#include "arch/clock.h"
#include "arch/cpuid.h"
#include "arch/cr.h"
#include "arch/msr.h"
#include "arch/tsc.h"
#include "mm/hhdm.h"
#include "mm/pmm.h"
#include "vmx/caps.h"
#include "vmx/instr.h"
#include "vmx/vmm.h"

#define VCPU_PAGES ((sizeof(vcpu_t) + PAGE_SIZE - 1) / PAGE_SIZE)

// pmm_alloc() returns zeroed frames.
kstatus_t vcpu_new(guest_t *guest, percpu_t *cpu, vcpu_t **out) {
    uint64_t vcpu_phys, apic_phys;
    kstatus_t status = pmm_alloc(VCPU_PAGES, PAGE_SIZE, &vcpu_phys);
    if (kstatus_failed(status)) {
        return status;
    }
    status = pmm_alloc(1, PAGE_SIZE, &apic_phys);
    if (kstatus_failed(status)) {
        pmm_free(vcpu_phys, VCPU_PAGES);
        return status;
    }
    vcpu_t *vcpu = phys_to_virt(vcpu_phys);
    vcpu->guest = guest;
    vcpu->cpu = cpu;
    vcpu->boot = cpu->boot_cpu;
    vcpu->apic = phys_to_virt(apic_phys);
    vcpu->apic_phys = apic_phys;
    *out = vcpu;
    return KSTATUS_SUCCESS;
}

uint64_t vcpu_tsc(const vcpu_t *vcpu) {
    return rdtsc() + vcpu_tsc_offset(vcpu);
}

void vcpu_move_tsc(vcpu_t *vcpu, uint64_t delta) {
    vapic_timer_tsc_moves(&vcpu->timer, vcpu_tsc(vcpu), delta);
    vcpu->tsc_adjust += delta;
    vcpu->tsc_offset += delta;
    vmcs_write(VMCS_TSC_OFFSET, vcpu_tsc_offset(vcpu));
    vcpu->timer_changed = true;
}

void vcpu_set_proc_control(vcpu_t *vcpu, uint32_t control, bool on) {
    uint32_t controls = on ? vcpu->proc_controls | control : vcpu->proc_controls & ~control;
    if (controls != vcpu->proc_controls) {
        vcpu->proc_controls = controls;
        vmcs_write(VMCS_PROC_CONTROLS, controls);
    }
}

void *guest_page_virt(const guest_t *guest, uint64_t page_phys) {
    uint64_t phys, size;
    if (kstatus_failed(pagetable_translate(&guest->ept, page_phys, &phys, &size)) || !hhdm_covers(phys, PAGE_SIZE)) {
        return nullptr;
    }
    return phys_to_virt(phys);
}

void vcpu_set_segment(uint32_t selector_field, uint16_t selector, uint64_t base, uint32_t limit,
                      uint32_t access_rights) {
    // These fields sit at fixed distances from the selector's.
    // SDM Vol. 3D, "Field Encoding in VMCS"
    uint32_t index = selector_field - VMCS_GUEST_ES_SEL;
    vmcs_write(selector_field, selector);
    vmcs_write(VMCS_GUEST_ES_BASE + index, base);
    vmcs_write(VMCS_GUEST_ES_LIMIT + index, limit);
    vmcs_write(VMCS_GUEST_ES_AR + index, access_rights);
}

// Real mode: 64 KiB segments, with CS at the vector's page.
static void set_real_mode_code(uint8_t vector) {
    const uint32_t code = VMX_AR_P | VMX_AR_S | VMX_AR_TYPE_CODE | VMX_AR_TYPE_WRITABLE | VMX_AR_TYPE_ACCESSED;
    vcpu_set_segment(VMCS_GUEST_CS_SEL, (uint16_t)(vector << SIPI_VECTOR_SELECTOR_SHIFT),
                     (uint64_t)vector << SIPI_VECTOR_BASE_SHIFT, RESET_SEGMENT_LIMIT, code);
}

// INIT resets the registers and the local APIC, but not CR0.CD and NW, MSRs, MTRRs, x87
// or SIMD state, apart from EFER, XCR0 and CET. SDM Vol. 3A, "Processor State After Reset"
// (INIT column) and "Local APIC State After an INIT Reset"
void vcpu_init(vcpu_t *vcpu, guest_regs_t *regs) {
    const vmx_caps_t *caps = vmm_caps();

    vapic_reset(vcpu->apic, (uint8_t)vcpu->cpu->apic_id);
    vcpu->timer = (vapic_timer_t){.lvt = vapic_get(vcpu->apic, APIC_LVT_TIMER)};
    vcpu->timer_changed = true;
    for (uint32_t i = 0; i < EOI_EXIT_WORDS; i++) {
        vcpu->eoi_exits[i] = 0;
    }
    vcpu->eoi_exits_changed = true;
    vcpu->requests_changed = true;
    vcpu->nmi_pending = false;
    vcpu->extint_pending = false;
    vcpu->extint_held = false;
    vmcs_write(VMCS_GUEST_INTR_STATUS, 0);
    vmcs_write(VMCS_ENTRY_INTR_INFO, 0);
    vmcs_write(VMCS_GUEST_INTERRUPTIBILITY, 0);
    vmcs_write(VMCS_GUEST_PENDING_DBG, 0);

    uint64_t cr0_fixed0 = caps->cr0_fixed0 & ~(CR0_PE | CR0_PG);
    uint64_t cr0 = (CR0_RESET_VALUE & ~CR0_CACHE_BITS) | (read_cr0() & CR0_CACHE_BITS);
    vmcs_write(VMCS_GUEST_CR0, vmx_cr_value(cr0, cr0_fixed0, caps->cr0_fixed1));
    vmcs_write(VMCS_CR0_READ_SHADOW, cr0);
    vmcs_write(VMCS_GUEST_CR3, 0);
    vmcs_write(VMCS_GUEST_CR4, vmx_cr_value(0, caps->cr4_fixed0, caps->cr4_fixed1));
    vmcs_write(VMCS_CR4_READ_SHADOW, 0);
    vmcs_write(VMCS_GUEST_DR7, DR7_RESET_VALUE);
    vmcs_write(VMCS_GUEST_DEBUGCTL, 0);
    vmcs_write(VMCS_GUEST_EFER, 0);
    vmcs_write(VMCS_ENTRY_CONTROLS, vmcs_read(VMCS_ENTRY_CONTROLS) & ~(uint64_t)VMX_ENTRY_IA32E_MODE_GUEST);

    vmcs_write(VMCS_GUEST_RSP, 0);
    vmcs_write(VMCS_GUEST_RFLAGS, RFLAGS_RESET_VALUE);
    for (uint32_t gpr = 0; gpr < GPR_COUNT; gpr++) {
        regs->gpr[gpr] = 0;
    }
    regs->gpr[GPR_RDX] = cpuid(CPUID_LEAF_FEATURES, 0).eax; // the processor signature

    const uint32_t data = VMX_AR_P | VMX_AR_S | VMX_AR_TYPE_WRITABLE | VMX_AR_TYPE_ACCESSED;
    set_real_mode_code(0);
    vcpu_set_segment(VMCS_GUEST_SS_SEL, 0, 0, RESET_SEGMENT_LIMIT, data);
    vcpu_set_segment(VMCS_GUEST_DS_SEL, 0, 0, RESET_SEGMENT_LIMIT, data);
    vcpu_set_segment(VMCS_GUEST_ES_SEL, 0, 0, RESET_SEGMENT_LIMIT, data);
    vcpu_set_segment(VMCS_GUEST_FS_SEL, 0, 0, RESET_SEGMENT_LIMIT, data);
    vcpu_set_segment(VMCS_GUEST_GS_SEL, 0, 0, RESET_SEGMENT_LIMIT, data);
    vcpu_set_segment(VMCS_GUEST_LDTR_SEL, 0, 0, RESET_SEGMENT_LIMIT, VMX_AR_P | VMX_AR_TYPE_LDT);
    vcpu_set_segment(VMCS_GUEST_TR_SEL, 0, 0, RESET_SEGMENT_LIMIT, VMX_AR_P | VMX_AR_TYPE_TSS_BUSY);
    vmcs_write(VMCS_GUEST_GDTR_BASE, 0);
    vmcs_write(VMCS_GUEST_GDTR_LIMIT, RESET_SEGMENT_LIMIT);
    vmcs_write(VMCS_GUEST_IDTR_BASE, 0);
    vmcs_write(VMCS_GUEST_IDTR_LIMIT, RESET_SEGMENT_LIMIT);
    vmcs_write(VMCS_GUEST_RIP, 0);
    if (vmm_loads_cet()) {
        vmcs_write(VMCS_GUEST_S_CET, 0);
        vmcs_write(VMCS_GUEST_SSP, 0);
    }

    // XCR0, CR2 and DR0 to DR6 are live registers that VM exits leave alone.
    if (cpuid(CPUID_LEAF_FEATURES, 0).ecx & CPUID_FEATURES_ECX_XSAVE) {
        xsetbv(XCR_XFEATURE_ENABLED_MASK, XCR0_X87);
    }
    write_cr2(0);
    write_dr0(0);
    write_dr1(0);
    write_dr2(0);
    write_dr3(0);
    write_dr6(DR6_RESET_VALUE);
    vmm_flush_guest_tlb();

    // Halted with interrupts off, so that nothing but an exit wakes it. The CPU's own
    // wait-for-SIPI state would hold back the VMM's IPIs too.
    vmcs_write(VMCS_GUEST_ACTIVITY, VMX_ACTIVITY_HLT);
    vcpu->parked = true;
}

void vcpu_start(vcpu_t *vcpu, uint8_t vector) {
    set_real_mode_code(vector);
    vmcs_write(VMCS_GUEST_ACTIVITY, VMX_ACTIVITY_ACTIVE);
    vcpu->parked = false;
}
