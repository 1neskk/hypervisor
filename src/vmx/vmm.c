#include "vmx/vmm.h"
#include "arch/apic.h"
#include "arch/clock.h"
#include "arch/cpuid.h"
#include "arch/cr.h"
#include "arch/idt.h"
#include "arch/mmu.h"
#include "arch/msr.h"
#include "arch/mtrr.h"
#include "arch/percpu.h"
#include "arch/tsc.h"
#include "console.h"
#include "guest/guest1.h"
#include "guest/interrupt.h"
#include "guest/switch.h"
#include "guest/vcpu.h"
#include "kernel.h"
#include "mem.h"
#include "mm/hhdm.h"
#include "mm/pagetable.h"
#include "mm/pmm.h"
#include "serial.h"
#include "vmx/caps.h"
#include "vmx/entry_check.h"
#include "vmx/ept.h"
#include "vmx/exit.h"
#include "vmx/instr.h"
#include "vmx/vmcs.h"

// The boot CPU's. Every core should report the same.
static vmx_caps_t vmx_caps;

// MAXPHYADDR, from CPUID.
static uint32_t phys_bits;

static guest_t guest0 = {.id = GUEST_0, .vpid = GUEST_0 + 1}; // the VMM's own TLB entries use VPID 0

// What every VMCS shares, worked out once on the boot CPU.
static struct {
    uint32_t pin;
    uint32_t proc;
    uint32_t proc2;
    uint32_t exit;
    uint32_t entry; // without "IA-32e mode guest", which follows each guest's EFER.LMA
    uint64_t apic_access_phys;
} vmcs_config;

// How often the boot CPU looks for blocked DMA: about 0.3 s on the target.
#define FAULT_POLL_TSC_TICKS (1ull << 30)

static kstatus_t check_cpu(void) {
    cpuid_regs_t regs = cpuid(CPUID_LEAF_VENDOR, 0);
    if (regs.ebx != CPUID_VENDOR_INTEL_EBX || regs.edx != CPUID_VENDOR_INTEL_EDX
        || regs.ecx != CPUID_VENDOR_INTEL_ECX) {
        char vendor[13];
        memcpy(&vendor[0], &regs.ebx, sizeof regs.ebx);
        memcpy(&vendor[4], &regs.edx, sizeof regs.edx);
        memcpy(&vendor[8], &regs.ecx, sizeof regs.ecx);
        vendor[12] = '\0';
        puts("[vmx] ERROR: The CPU vendor is ");
        puts(vendor);
        puts(", not GenuineIntel.\n");
        return KSTATUS_NOT_SUPPORTED;
    }

    regs = cpuid(CPUID_LEAF_FEATURES, 0);
    if ((regs.ecx & CPUID_FEATURES_ECX_VMX) == 0) {
        kv("[vmx] ERROR: The CPU has no VMX. CPUID.1:ECX = ", regs.ecx);
        return KSTATUS_NOT_SUPPORTED;
    }

    return KSTATUS_SUCCESS;
}

static kstatus_t check_feature_control(void) {
    uint64_t feature_control = rdmsr(IA32_FEATURE_CONTROL);
    kv("[vmx] IA32_FEATURE_CONTROL  ", feature_control);

    uint64_t wanted;
    if (kstatus_failed(vmx_feature_control_value(feature_control, &wanted))) {
        puts("[vmx] ERROR: Firmware locked VMXON off. Enable VT-x in firmware setup.\n");
        return KSTATUS_NOT_SUPPORTED;
    }

    if (wanted != feature_control) {
        puts("[vmx] IA32_FEATURE_CONTROL is unlocked: each processor enables VMXON and locks it before VMXON.\n");
    } else {
        puts("[vmx] Firmware enabled VMXON outside SMX and locked it.\n");
    }
    return KSTATUS_SUCCESS;
}

static void report_ctl(const char *name, vmx_ctl_cap_t cap) {
    puts("[vmx] ");
    puts(name);
    puts(" must be 1 ");
    puthex(cap.must_be_1);
    puts(", may be 1 ");
    puthex(cap.may_be_1);
    puts("\n");
}

static void report_caps(const vmx_caps_t *caps) {
    kv("[vmx] IA32_VMX_BASIC        ", caps->basic);
    kv("[vmx] VMCS revision ID      ", vmx_basic_revision(caps->basic));
    kv("[vmx] VMCS region size      ", vmx_basic_region_size(caps->basic));
    kv("[vmx] VMCS memory type      ", vmx_basic_mem_type(caps->basic));
    kv("[vmx] TRUE control MSRs     ", (caps->basic & VMX_BASIC_TRUE_CTLS) != 0);

    report_ctl("pin-based controls:  ", caps->pinbased);
    report_ctl("primary controls:    ", caps->procbased);
    report_ctl("secondary controls:  ", caps->procbased2);
    kv("[vmx] tertiary controls:    may be 1 ", caps->procbased3);
    report_ctl("VM-exit controls:    ", caps->exit);
    report_ctl("VM-entry controls:   ", caps->entry);

    kv("[vmx] IA32_VMX_MISC         ", caps->misc);
    kv("[vmx] preemption timer rate ", caps->misc & VMX_MISC_PREEMPTION_TIMER_RATE_MASK);
    kv("[vmx] CR0 fixed to 1        ", caps->cr0_fixed0);
    kv("[vmx] CR0 may be 1          ", caps->cr0_fixed1);
    kv("[vmx] CR4 fixed to 1        ", caps->cr4_fixed0);
    kv("[vmx] CR4 may be 1          ", caps->cr4_fixed1);
    kv("[vmx] IA32_VMX_EPT_VPID_CAP ", caps->ept_vpid_cap);
    kv("[vmx] IA32_VMX_VMFUNC       ", caps->vmfunc);

    if (!vmx_basic_usable(caps->basic)) {
        puts("[vmx] NO  required VMCS of one page or less, write-back, at any address\n");
    }
    for (size_t i = 0; i < vmx_feature_count; i++) {
        const vmx_feature_t *feature = &vmx_features[i];
        puts("[vmx] ");
        if (vmx_feature_supported(caps, feature)) {
            puts("yes ");
        } else {
            puts(feature->required ? "NO  " : "no  ");
        }
        puts(feature->required ? "required " : "optional ");
        puts(feature->name);
        puts("\n");
    }
}

// MTRRs and guest 0's EPT -------------------------------------------------

static void report_mtrrs(const mtrr_state_t *mtrr) {
    // The raw registers, so a test fixture can be built from this report.
    kv("[mtrr] IA32_MTRRCAP          ", rdmsr(IA32_MTRRCAP));
    kv("[mtrr] IA32_MTRR_DEF_TYPE    ", rdmsr(IA32_MTRR_DEF_TYPE));
    if (mtrr->fixed_enabled) {
        kv("[mtrr] IA32_MTRR_FIX64K_00000 ", rdmsr(IA32_MTRR_FIX64K_00000));
        kv("[mtrr] IA32_MTRR_FIX16K_80000 ", rdmsr(IA32_MTRR_FIX16K_80000));
        kv("[mtrr] IA32_MTRR_FIX16K_A0000 ", rdmsr(IA32_MTRR_FIX16K_A0000));
        for (uint32_t msr = IA32_MTRR_FIX4K_C0000; msr <= IA32_MTRR_FIX4K_F8000; msr++) {
            puts("[mtrr] IA32_MTRR_FIX4K ");
            puthex(msr);
            puts(" ");
            puthex(rdmsr(msr));
            puts("\n");
        }
    }
    for (uint32_t i = 0; i < mtrr->variable_count; i++) {
        if (!mtrr->variable[i].valid) {
            continue;
        }
        puts("[mtrr] variable ");
        putdec(i);
        puts(": ");
        puthex(mtrr->variable[i].base);
        puts(" + ");
        puthex(mtrr->variable[i].size);
        puts(" ");
        puts(mtrr_type_name(mtrr->variable[i].type));
        puts(" (PHYSBASE ");
        puthex(rdmsr(IA32_MTRR_PHYSBASE(i)));
        puts(", PHYSMASK ");
        puthex(rdmsr(IA32_MTRR_PHYSMASK(i)));
        puts(")\n");
    }
    puts("[mtrr] ");
    puts(mtrr->enabled ? "enabled" : "disabled: everything is UC");
    puts(", default type ");
    puts(mtrr_type_name(mtrr->default_type));
    puts(mtrr->fixed_enabled ? ", fixed ranges on\n" : ", fixed ranges off\n");
}

static kstatus_t ept_alloc(uint64_t *phys_out) {
    return pmm_alloc(1, PAGE_SIZE, phys_out);
}

kstatus_t vmm_new_ept(pagetable_t *ept) {
    uint64_t max_page_size = PAGE_SIZE;
    if (vmx_caps.ept_vpid_cap & VMX_EPT_PAGE_1G) {
        max_page_size = PAGE_SIZE_1G;
    } else if (vmx_caps.ept_vpid_cap & VMX_EPT_PAGE_2M) {
        max_page_size = PAGE_SIZE_2M;
    }
    return pagetable_new(ept, &pt_format_ept, ept_alloc, phys_to_virt, max_page_size);
}

// Accesses to this page go to the virtual APIC, so nothing ever reads or writes
// the memory behind it. SDM Vol. 3C, "Virtualizing Memory-Mapped APIC Accesses"
kstatus_t vmm_map_apic(guest_t *guest) {
    return pagetable_map(&guest->ept, XAPIC_DEFAULT_PHYS, vmcs_config.apic_access_phys, XAPIC_SIZE,
                         EPTE_READ | EPTE_WRITE | (uint64_t)MTRR_TYPE_WB << EPTE_MEM_TYPE_SHIFT);
}

static kstatus_t build_guest0_ept(const phys_holes_t *holes) {
    if ((cpuid(CPUID_LEAF_FEATURES, 0).edx & CPUID_FEATURES_EDX_MTRR) == 0) {
        puts("[mtrr] ERROR: The CPU has no MTRRs to take guest 0's memory types from.\n");
        return KSTATUS_NOT_SUPPORTED;
    }
    mtrr_state_t mtrr;
    kstatus_t status = mtrr_read(&mtrr, rdmsr, phys_bits);
    if (kstatus_failed(status)) {
        puts("[mtrr] ERROR: The MTRRs hold a setting the VMM can't copy into the EPT: ");
        puts(kstatus_str(status));
        puts("\n");
        return status;
    }
    report_mtrrs(&mtrr);

    // The guest's own address of the APIC-access page. The page itself is among the
    // holes already.
    phys_holes_t unmapped = *holes;
    status = phys_holes_add(&unmapped, XAPIC_DEFAULT_PHYS, XAPIC_SIZE);
    if (kstatus_failed(status)) {
        puts("[ept] ERROR: Can't leave out the xAPIC page.\n");
        return status;
    }

    // Every address the CPU can put on the bus, up to the 2^47 the tree takes.
    uint32_t limit_bits = phys_bits < PT_LINEAR_BITS - 1 ? phys_bits : PT_LINEAR_BITS - 1;
    uint64_t limit = 1ull << limit_bits;

    status = vmm_new_ept(&guest0.ept);
    if (kstatus_succeeded(status)) {
        status = ept_map_identity(&guest0.ept, &mtrr, limit, &unmapped);
    }
    if (kstatus_succeeded(status)) {
        status = vmm_map_apic(&guest0);
    }
    if (kstatus_failed(status)) {
        puts("[ept] ERROR: Could not build guest 0's EPT: ");
        puts(kstatus_str(status));
        puts("\n");
        return status;
    }

    uint64_t hidden = 0;
    for (uint32_t i = 0; i < unmapped.count; i++) {
        hidden += unmapped.hole[i].size;
    }
    guest0.eptp = ept_pointer(&guest0.ept);
    puts("[ept] guest 0: identity map of [0, ");
    puthex(limit);
    puts(") less ");
    putdec(unmapped.count);
    puts(" holes, ");
    putdec(hidden / 1024);
    puts(" KiB, largest page ");
    putdec(guest0.ept.max_page_size / 1024);
    puts(" KiB\n");
    kv("[ept] EPTP ", guest0.eptp);
    return KSTATUS_SUCCESS;
}

// VMCS controls -----------------------------------------------------------

static kstatus_t ctl(const char *name, vmx_ctl_cap_t cap, uint32_t want_1, uint32_t want_0, uint32_t *out) {
    kstatus_t status = vmx_ctl_value(cap, want_1, want_0, out);
    if (kstatus_failed(status)) {
        puts("[vmx] ERROR: The CPU can't set the ");
        puts(name);
        puts(" the VMM needs.\n");
    }
    return status;
}

static uint32_t optional(vmx_ctl_cap_t cap, uint32_t controls) {
    return controls & cap.may_be_1;
}

// Guest 0 runs almost as on bare metal, so little exits (exit.c lists it).
// SDM Vol. 3C, "Pin-Based VM-Execution Controls", "Processor-Based VM-Execution
// Controls", "VM-Exit Controls" and "VM-Entry Controls"
static kstatus_t choose_controls(void) {
    const vmx_caps_t *caps = &vmx_caps;
    kstatus_t status = ctl("pin-based controls", caps->pinbased,
                           VMX_PIN_EXTERNAL_INTERRUPT_EXITING | VMX_PIN_NMI_EXITING | VMX_PIN_VIRTUAL_NMIS
                               | VMX_PIN_POSTED_INTERRUPTS,
                           VMX_PIN_PREEMPTION_TIMER, &vmcs_config.pin);
    if (kstatus_succeeded(status)) {
        status = ctl("primary controls", caps->procbased,
                     VMX_PROC_MSR_BITMAPS | VMX_PROC_IO_BITMAPS | VMX_PROC_SECONDARY_CONTROLS
                         | VMX_PROC_TSC_OFFSETTING | VMX_PROC_TPR_SHADOW,
                     VMX_PROC_INTERRUPT_WINDOW_EXITING | VMX_PROC_HLT_EXITING
                         | VMX_PROC_INVLPG_EXITING | VMX_PROC_MWAIT_EXITING | VMX_PROC_RDPMC_EXITING
                         | VMX_PROC_RDTSC_EXITING | VMX_PROC_CR3_LOAD_EXITING | VMX_PROC_CR3_STORE_EXITING
                         | VMX_PROC_TERTIARY_CONTROLS | VMX_PROC_CR8_LOAD_EXITING | VMX_PROC_CR8_STORE_EXITING
                         | VMX_PROC_NMI_WINDOW_EXITING | VMX_PROC_MOV_DR_EXITING
                         | VMX_PROC_UNCONDITIONAL_IO_EXITING | VMX_PROC_MONITOR_TRAP_FLAG
                         | VMX_PROC_MONITOR_EXITING | VMX_PROC_PAUSE_EXITING,
                     &vmcs_config.proc);
    }
    if (kstatus_succeeded(status)) {
        // The optional instructions raise #UD in the guest unless their control is
        // set, and VPID keeps guest TLB entries across exits.
        uint32_t want = VMX_PROC2_EPT | VMX_PROC2_UNRESTRICTED_GUEST | VMX_PROC2_VIRTUALIZE_APIC_ACCESSES
                        | VMX_PROC2_APIC_REGISTER_VIRT | VMX_PROC2_VIRTUAL_INTERRUPT_DELIVERY
                        | optional(caps->procbased2, VMX_PROC2_VPID | VMX_PROC2_RDTSCP | VMX_PROC2_INVPCID
                                                         | VMX_PROC2_XSAVES | VMX_PROC2_USER_WAIT_PAUSE);
        status = ctl("secondary controls", caps->procbased2, want, 0, &vmcs_config.proc2);
    }
    if (kstatus_succeeded(status)) {
        status = ctl("VM-exit controls", caps->exit,
                     VMX_EXIT_SAVE_DEBUG_CONTROLS | VMX_EXIT_HOST_ADDRESS_SPACE_SIZE | VMX_EXIT_SAVE_PAT
                         | VMX_EXIT_LOAD_PAT | VMX_EXIT_SAVE_EFER | VMX_EXIT_LOAD_EFER
                         | VMX_EXIT_ACK_INTERRUPT_ON_EXIT,
                     VMX_EXIT_LOAD_PERF_GLOBAL_CTRL | VMX_EXIT_SAVE_PREEMPTION_TIMER | VMX_EXIT_LOAD_CET_STATE,
                     &vmcs_config.exit);
    }
    if (kstatus_succeeded(status)) {
        status = ctl("VM-entry controls", caps->entry,
                     VMX_ENTRY_LOAD_DEBUG_CONTROLS | VMX_ENTRY_LOAD_PAT | VMX_ENTRY_LOAD_EFER
                         | optional(caps->entry, VMX_ENTRY_LOAD_CET_STATE),
                     VMX_ENTRY_IA32E_MODE_GUEST | VMX_ENTRY_TO_SMM | VMX_ENTRY_DEACTIVATE_DUAL_MONITOR
                         | VMX_ENTRY_LOAD_PERF_GLOBAL_CTRL,
                     &vmcs_config.entry);
    }
    if (kstatus_failed(status)) {
        return status;
    }

    // The exit handlers need "IA-32e mode guest" to follow the guest's EFER.LMA.
    if (!(caps->misc & VMX_MISC_STORES_LMA)) {
        puts("[vmx] ERROR: The CPU doesn't store EFER.LMA on exits.\n");
        return KSTATUS_NOT_SUPPORTED;
    }

    kv("[vmx] pin-based controls   ", vmcs_config.pin);
    kv("[vmx] primary controls     ", vmcs_config.proc);
    kv("[vmx] secondary controls   ", vmcs_config.proc2);
    kv("[vmx] VM-exit controls     ", vmcs_config.exit);
    kv("[vmx] VM-entry controls    ", vmcs_config.entry);
    return KSTATUS_SUCCESS;
}

static void trap_msr(uint8_t *bitmap, uint32_t msr, bool read) {
    if (read) {
        bitmap[VMX_MSR_BITMAP_READ_LOW + msr / 8] |= 1u << (msr % 8);
    }
    bitmap[VMX_MSR_BITMAP_WRITE_LOW + msr / 8] |= 1u << (msr % 8);
}

// Guest 0 reaches every MSR in the bitmap's two ranges except its virtual APIC's and
// its TSC's. RDMSR of IA32_TSC follows the TSC offset by itself.
// SDM Vol. 3C, "Changes to Instruction Behavior in VMX Non-Root Operation"
static kstatus_t build_guest0_msr_bitmap(void) {
    kstatus_t status = pmm_alloc(1, PAGE_SIZE, &guest0.msr_bitmap_phys);
    if (kstatus_failed(status)) {
        puts("[vmx] ERROR: No memory for the MSR bitmap.\n");
        return status;
    }
    uint8_t *bitmap = phys_to_virt(guest0.msr_bitmap_phys);
    trap_msr(bitmap, IA32_APIC_BASE, true);
    trap_msr(bitmap, IA32_TSC, false);
    trap_msr(bitmap, IA32_TSC_ADJUST, true);
    trap_msr(bitmap, IA32_TSC_DEADLINE, true);
    for (uint32_t msr = IA32_X2APIC_FIRST; msr <= IA32_X2APIC_LAST; msr++) {
        trap_msr(bitmap, msr, true);
    }
    return KSTATUS_SUCCESS;
}

kstatus_t vmm_init(const phys_holes_t *holes, uint64_t apic_access_phys) {
    kstatus_t status = check_cpu();
    if (kstatus_failed(status)) {
        return status;
    }

    // The capability MSRs are readable even with VMXON locked off, so the
    // report still comes out in that case.
    kstatus_t feature_control_status = check_feature_control();

    status = vmx_caps_read(&vmx_caps, rdmsr);
    if (kstatus_failed(status)) {
        return status;
    }
    report_caps(&vmx_caps);

    size_t missing = vmx_caps_missing(&vmx_caps);
    if (missing) {
        kv("[vmx] ERROR: Required VMX features missing: ", missing);
        return KSTATUS_NOT_SUPPORTED;
    }
    if (kstatus_failed(feature_control_status)) {
        return feature_control_status;
    }

    puts("[vmx] The CPU has every VMX feature the design requires.\n");

    phys_bits = cpuid_phys_bits();
    kv("[vmx] MAXPHYADDR ", phys_bits);
    vmcs_config.apic_access_phys = apic_access_phys;
    status = choose_controls();
    if (kstatus_succeeded(status)) {
        status = build_guest0_ept(holes);
    }
    if (kstatus_failed(status)) {
        return status;
    }

    return build_guest0_msr_bitmap();
}

const vmx_caps_t *vmm_caps(void) {
    return &vmx_caps;
}

guest_t *vmm_guest0(void) {
    return &guest0;
}

bool vmm_loads_cet(void) {
    return vmcs_config.entry & VMX_ENTRY_LOAD_CET_STATE;
}

static uint64_t fault_poll_timer_value(void) {
    return FAULT_POLL_TSC_TICKS >> (vmx_caps.misc & VMX_MISC_PREEMPTION_TIMER_RATE_MASK);
}

void vmm_restart_fault_poll(void) {
    vmcs_write(VMCS_GUEST_PREEMPTION_TIMER, fault_poll_timer_value());
}

void vmm_flush_guest_tlb(void) {
    if (!(vmcs_config.proc2 & VMX_PROC2_VPID)) {
        return;
    }
    uint64_t type = (vmx_caps.ept_vpid_cap & VMX_VPID_INVVPID_SINGLE_CONTEXT) ? VMX_INVVPID_SINGLE_CONTEXT
                                                                              : VMX_INVVPID_ALL_CONTEXT;
    if (kstatus_failed(vmx_invvpid(type, this_vcpu()->guest->vpid, 0))) {
        panic("[vmx] INVVPID failed");
    }
}

// A field this CPU lacks reads as 0, after vmx_check() reported it.
static uint64_t vmcs_read_for_check(uint32_t field) {
    uint64_t value = 0;
    if (kstatus_failed(vmx_vmread(field, &value))) {
        value = 0;
    }
    return value;
}

void vmm_report_entry_failure(void) {
    vmx_entry_problem_t problem;
    if (!vmx_entry_check(&vmx_caps, phys_bits, vmcs_read_for_check, &problem)) {
        puts("[vmx] The entry checker finds nothing wrong with this VMCS.\n");
        return;
    }
    puts("[vmx] entry check failed: ");
    puts(problem.check);
    puts("\n[vmx]   SDM Vol. 3C, \"");
    puts(problem.section);
    puts("\"\n");
    if (problem.field != 0) {
        puts("[vmx]   field ");
        puthex(problem.field);
        puts(" = ");
        puthex(problem.value);
        puts("\n");
    }
}

static void put_cpu(const percpu_t *cpu) {
    puts("processor ");
    putdec(cpu->index);
    puts(", APIC ID ");
    putdec(cpu->apic_id);
}

kstatus_t vmm_cpu_on(void) {
    percpu_t *cpu = this_cpu();

    kstatus_t status = check_cpu();
    if (kstatus_failed(status)) {
        return status;
    }

    // Each core has its own copy, so each one checks its own.
    uint64_t feature_control = rdmsr(IA32_FEATURE_CONTROL);
    uint64_t wanted;
    status = vmx_feature_control_value(feature_control, &wanted);
    if (kstatus_failed(status)) {
        puts("[vmx] ERROR: Firmware locked VMXON off on ");
        put_cpu(cpu);
        puts(".\n");
        return status;
    }
    if (wanted != feature_control) {
        wrmsr(IA32_FEATURE_CONTROL, wanted); // the lock holds until the next reset
    }

    vmx_caps_t caps;
    status = vmx_caps_read(&caps, rdmsr);
    if (kstatus_failed(status)) {
        return status;
    }
    if (vmx_caps_missing(&caps)) {
        puts("[vmx] ERROR: Required VMX features are missing on ");
        put_cpu(cpu);
        puts(".\n");
        return KSTATUS_NOT_SUPPORTED;
    }
    // The design builds one set of controls from the boot CPU's capabilities and
    // uses it on P-cores and E-cores alike.
    if (!vmx_caps_equal(&caps, &vmx_caps)) {
        puts("[vmx] WARNING: The VMX capabilities of ");
        put_cpu(cpu);
        puts(" differ from the boot CPU's.\n");
    }

    write_cr0(vmx_cr_value(read_cr0(), caps.cr0_fixed0, caps.cr0_fixed1));
    write_cr4(vmx_cr_value(read_cr4() | CR4_VMXE, caps.cr4_fixed0, caps.cr4_fixed1));

    uint64_t region_phys;
    status = pmm_alloc(1, PAGE_SIZE, &region_phys);
    if (kstatus_failed(status)) {
        puts("[vmx] ERROR: No memory for the VMXON region.\n");
        return status;
    }

    *(volatile uint32_t *)phys_to_virt(region_phys) = vmx_basic_revision(caps.basic);

    status = vmx_vmxon(region_phys);
    if (kstatus_failed(status)) {
        puts("[vmx] ERROR: ");
        put_cpu(cpu);
        puts(" is not in VMX root operation.\n");
        pmm_free(region_phys, 1);
        return status;
    }
    cpu->vmxon_phys = region_phys;

    puts("[vmx] ");
    put_cpu(cpu);
    puts(": VMX root operation, VMXON region at ");
    puthex(region_phys);
    puts("\n");
    return KSTATUS_SUCCESS;
}

// Guest 0's launch ---------------------------------------------------------

// A selector and its descriptor cache. SDM Vol. 3C, "Guest Register State"
typedef struct {
    uint16_t selector;
    uint64_t base;
    uint32_t limit;
    uint32_t access_rights;
} segment_t;

// The descriptor behind selector, in VMX's format. `system` marks a 16-byte LDT
// or TSS descriptor, and a null selector gives an unusable segment. The GDT is
// firmware data, so every read is checked.
static kstatus_t firmware_segment(const boot_caller_state_t *caller, uint16_t selector, bool system,
                                  segment_t *out) {
    *out = (segment_t){.selector = selector, .access_rights = VMX_AR_UNUSABLE};
    uint64_t offset = selector & SELECTOR_INDEX_MASK;
    if (offset == 0) {
        return KSTATUS_SUCCESS;
    }

    tss_desc_t descriptor = {0};
    uint64_t size = system ? sizeof(tss_desc_t) : sizeof(gdt_entry_t);
    uint64_t descriptor_phys = caller->gdtr_base + offset;
    if ((selector & SELECTOR_TI) != 0 || offset + size - 1 > caller->gdtr_limit
        || !hhdm_covers(descriptor_phys, size)) {
        kv("[vmx] ERROR: The firmware's GDT can't hold selector ", selector);
        return KSTATUS_MALFORMED;
    }
    memcpy(&descriptor, phys_to_virt(descriptor_phys), size);

    uint32_t limit = descriptor.limit_low
                     | (uint32_t)(descriptor.flags_limit_high & DESC_LIMIT_HIGH_MASK) << DESC_LIMIT_HIGH_SHIFT;
    if (descriptor.flags_limit_high & DESC_FLAG_G) {
        limit = (limit << DESC_PAGE_LIMIT_SHIFT) | DESC_PAGE_LIMIT_LOW;
    }
    uint64_t base = descriptor.base_low | (uint64_t)descriptor.base_mid << 16 | (uint64_t)descriptor.base_high << 24;
    if (system) {
        base |= (uint64_t)descriptor.base_upper << 32;
    }
    uint32_t access_rights = descriptor.access_byte
                             | (uint32_t)(descriptor.flags_limit_high & DESC_FLAGS_MASK) << VMX_AR_DESC_FLAGS_SHIFT;
    if (!(access_rights & VMX_AR_P)) {
        kv("[vmx] ERROR: The firmware's descriptor is not present, selector ", selector);
        return KSTATUS_MALFORMED;
    }

    *out = (segment_t){.selector = selector, .base = base, .limit = limit, .access_rights = access_rights};
    return KSTATUS_SUCCESS;
}

// VM entry needs accessed code and data segments, and a busy TSS in TR. Firmware
// with no TSS, as OVMF's boot CPU, gets a minimal one at 0 that nothing reads.
// SDM Vol. 3C, "Checks on Guest Segment Registers"
static kstatus_t firmware_segments(const boot_caller_state_t *caller, segment_t *cs, segment_t *ss, segment_t *ds,
                                   segment_t *es, segment_t *fs, segment_t *gs, segment_t *tr, segment_t *ldtr) {
    struct {
        segment_t *segment;
        uint16_t selector;
    } code_data[] = {{cs, caller->cs}, {ss, caller->ss}, {ds, caller->ds},
                     {es, caller->es}, {fs, caller->fs}, {gs, caller->gs}};
    for (size_t i = 0; i < sizeof(code_data) / sizeof(code_data[0]); i++) {
        kstatus_t status = firmware_segment(caller, code_data[i].selector, false, code_data[i].segment);
        if (kstatus_failed(status)) {
            return status;
        }
        if (!(code_data[i].segment->access_rights & VMX_AR_UNUSABLE)) {
            code_data[i].segment->access_rights |= VMX_AR_TYPE_ACCESSED;
        }
    }
    fs->base = caller->fs_base;
    gs->base = caller->gs_base;

    kstatus_t status = firmware_segment(caller, caller->ldtr, true, ldtr);
    if (kstatus_succeeded(status)) {
        status = firmware_segment(caller, caller->tr, true, tr);
    }
    if (kstatus_failed(status)) {
        return status;
    }
    if (tr->access_rights & VMX_AR_UNUSABLE) {
        *tr = (segment_t){.limit = sizeof(tss64_t) - 1, .access_rights = VMX_AR_P | VMX_AR_TYPE_TSS_BUSY};
    } else {
        tr->access_rights = (tr->access_rights & ~VMX_AR_TYPE_MASK) | VMX_AR_TYPE_TSS_BUSY;
    }
    return KSTATUS_SUCCESS;
}

typedef struct {
    uint32_t field;
    uint64_t value;
} vmcs_field_t;

static kstatus_t vmcs_write_all(const vmcs_field_t *fields, size_t count) {
    for (size_t i = 0; i < count; i++) {
        kstatus_t status = vmx_vmwrite(fields[i].field, fields[i].value);
        if (kstatus_failed(status)) {
            kv("[vmx] ERROR: VMWRITE failed on field ", fields[i].field);
            return status;
        }
    }
    return KSTATUS_SUCCESS;
}

#define FIELD_COUNT(fields) (sizeof(fields) / sizeof((fields)[0]))

static inline uint64_t read_idtr_base(void) {
    gdt_ptr_t idtr;
    __asm__ volatile("sidt %0" : "=m"(idtr) : : "memory");
    return idtr.base;
}

// SDM Vol. 3C, "VM-Execution Control Fields"
static kstatus_t write_controls(vcpu_t *vcpu) {
    const vmx_caps_t *caps = &vmx_caps;
    const guest_t *guest = vcpu->guest;

    // The VMM owns the bits VMX fixes, except CR0.PE and PG. Guest reads get the
    // guest's own values from the shadows, and guest writes that change them exit.
    // SDM Vol. 3C, "Guest/Host Masks and Read Shadows for CR0 and CR4"
    uint64_t cr0_mask = (caps->cr0_fixed0 | ~caps->cr0_fixed1) & ~(CR0_PE | CR0_PG);
    uint64_t cr4_mask = caps->cr4_fixed0 | ~caps->cr4_fixed1;

    // Only the boot CPU polls for blocked DMA. The timer keeps its count over other
    // exits, and vmx_caps_missing() checked that both controls exist.
    bool polls = vcpu->cpu->boot_cpu;
    vcpu->proc_controls = vmcs_config.proc;
    const vmcs_field_t fields[] = {
        {VMCS_PIN_CONTROLS, vmcs_config.pin | (polls ? VMX_PIN_PREEMPTION_TIMER : 0)},
        {VMCS_PROC_CONTROLS, vmcs_config.proc},
        {VMCS_PROC_CONTROLS2, vmcs_config.proc2},
        {VMCS_EXIT_CONTROLS, vmcs_config.exit | (polls ? VMX_EXIT_SAVE_PREEMPTION_TIMER : 0)},
        {VMCS_ENTRY_CONTROLS, vmcs_config.entry},
        {VMCS_EXCEPTION_BITMAP, 0},
        {VMCS_PF_ERROR_MASK, 0},
        {VMCS_PF_ERROR_MATCH, 0},
        {VMCS_CR3_TARGET_COUNT, 0},
        {VMCS_EXIT_MSR_STORE_COUNT, 0},
        {VMCS_EXIT_MSR_LOAD_COUNT, 0},
        {VMCS_ENTRY_MSR_LOAD_COUNT, 0},
        {VMCS_ENTRY_INTR_INFO, 0},
        {VMCS_MSR_BITMAP, guest->msr_bitmap_phys},
        {VMCS_IO_BITMAP_A, guest->io_bitmap_phys},
        {VMCS_IO_BITMAP_B, guest->io_bitmap_phys + PAGE_SIZE},
        {VMCS_EPT_POINTER, guest->eptp},
        {VMCS_TSC_OFFSET, vcpu_tsc_offset(vcpu)},
        {VMCS_VIRTUAL_APIC_ADDR, vcpu->apic_phys},
        {VMCS_APIC_ACCESS_ADDR, vmcs_config.apic_access_phys},
        {VMCS_TPR_THRESHOLD, 0},
        {VMCS_POSTED_INTR_VECTOR, HOST_VECTOR_POSTED},
        {VMCS_POSTED_INTR_DESC, virt_to_phys(&vcpu->posted)},
        {VMCS_EOI_EXIT_BITMAP(0), 0},
        {VMCS_EOI_EXIT_BITMAP(1), 0},
        {VMCS_EOI_EXIT_BITMAP(2), 0},
        {VMCS_EOI_EXIT_BITMAP(3), 0},
        {VMCS_GUEST_INTR_STATUS, 0},
        {VMCS_CR0_GUEST_HOST_MASK, cr0_mask},
        {VMCS_CR4_GUEST_HOST_MASK, cr4_mask},
        {VMCS_LINK_POINTER, VMCS_LINK_POINTER_NONE},
    };
    kstatus_t status = vmcs_write_all(fields, FIELD_COUNT(fields));
    if (kstatus_succeeded(status) && (vmcs_config.proc2 & VMX_PROC2_VPID)) {
        status = vmx_vmwrite(VMCS_VPID, guest->vpid);
    }
    if (kstatus_succeeded(status) && (vmcs_config.proc2 & VMX_PROC2_XSAVES)) {
        status = vmx_vmwrite(VMCS_XSS_EXITING_BITMAP, 0); // no XSAVES or XRSTORS exits
    }
    if (kstatus_succeeded(status) && polls) {
        status = vmx_vmwrite(VMCS_GUEST_PREEMPTION_TIMER, fault_poll_timer_value());
    }
    return status;
}

// What every VM exit on this CPU loads. CR4.OSXSAVE lets handlers run XSETBV for
// the guest. CET and PKS would need state the VMM doesn't load.
// SDM Vol. 3C, "Host-State Area"
static kstatus_t write_host_state(percpu_t *cpu) {
    uint64_t host_cr4 = read_cr4() & ~(CR4_CET | CR4_PKS);
    if (cpuid(CPUID_LEAF_FEATURES, 0).ecx & CPUID_FEATURES_ECX_XSAVE) {
        host_cr4 |= CR4_OSXSAVE;
    }

    const vmcs_field_t fields[] = {
        {VMCS_HOST_CR0, read_cr0() & ~(uint64_t)(CR0_TS | CR0_EM)}, // the world switch runs XSAVE
        {VMCS_HOST_CR3, read_cr3()},
        {VMCS_HOST_CR4, host_cr4},
        {VMCS_HOST_CS_SEL, GDT_KERNEL_CODE_SELECTOR},
        {VMCS_HOST_SS_SEL, GDT_KERNEL_DATA_SELECTOR},
        {VMCS_HOST_DS_SEL, GDT_KERNEL_DATA_SELECTOR},
        {VMCS_HOST_ES_SEL, GDT_KERNEL_DATA_SELECTOR},
        {VMCS_HOST_FS_SEL, GDT_KERNEL_DATA_SELECTOR},
        {VMCS_HOST_GS_SEL, GDT_KERNEL_DATA_SELECTOR},
        {VMCS_HOST_TR_SEL, GDT_TSS_SELECTOR},
        {VMCS_HOST_FS_BASE, 0},
        {VMCS_HOST_GS_BASE, (uint64_t)cpu},
        {VMCS_HOST_TR_BASE, (uint64_t)&cpu->tss},
        {VMCS_HOST_GDTR_BASE, (uint64_t)&cpu->gdt},
        {VMCS_HOST_IDTR_BASE, read_idtr_base()},
        {VMCS_HOST_SYSENTER_CS, 0},
        {VMCS_HOST_SYSENTER_ESP, 0},
        {VMCS_HOST_SYSENTER_EIP, 0},
        {VMCS_HOST_PAT, rdmsr(IA32_PAT)},
        {VMCS_HOST_EFER, rdmsr(IA32_EFER)},
        {VMCS_HOST_RSP, (uint64_t)(cpu->host_stack + HOST_STACK_SIZE)},
        {VMCS_HOST_RIP, (uint64_t)vmx_exit_entry},
    };
    return vmcs_write_all(fields, FIELD_COUNT(fields));
}

static void segment_fields(vmcs_field_t *fields, uint32_t selector_field, const segment_t *segment) {
    // These fields sit at fixed distances from the selector's.
    // SDM Vol. 3D, "Field Encoding in VMCS"
    uint32_t index = selector_field - VMCS_GUEST_ES_SEL;
    fields[0] = (vmcs_field_t){selector_field, segment->selector};
    fields[1] = (vmcs_field_t){VMCS_GUEST_ES_BASE + index, segment->base};
    fields[2] = (vmcs_field_t){VMCS_GUEST_ES_LIMIT + index, segment->limit};
    fields[3] = (vmcs_field_t){VMCS_GUEST_ES_AR + index, segment->access_rights};
}

// The firmware as it stood in EnterKernel(). The kernel never changed the MSRs
// and DR7 read here. RFLAGS is 2, because EnterKernel() pops the caller's own.
// SDM Vol. 3C, "Guest-State Area"
static kstatus_t write_guest_state(const boot_caller_state_t *caller, uint64_t guest_efer) {
    const vmx_caps_t *caps = &vmx_caps;
    segment_t cs, ss, ds, es, fs, gs, tr, ldtr;
    kstatus_t status = firmware_segments(caller, &cs, &ss, &ds, &es, &fs, &gs, &tr, &ldtr);
    if (kstatus_failed(status)) {
        return status;
    }

    vmcs_field_t segments[8 * 4];
    segment_fields(&segments[0], VMCS_GUEST_CS_SEL, &cs);
    segment_fields(&segments[4], VMCS_GUEST_SS_SEL, &ss);
    segment_fields(&segments[8], VMCS_GUEST_DS_SEL, &ds);
    segment_fields(&segments[12], VMCS_GUEST_ES_SEL, &es);
    segment_fields(&segments[16], VMCS_GUEST_FS_SEL, &fs);
    segment_fields(&segments[20], VMCS_GUEST_GS_SEL, &gs);
    segment_fields(&segments[24], VMCS_GUEST_TR_SEL, &tr);
    segment_fields(&segments[28], VMCS_GUEST_LDTR_SEL, &ldtr);
    status = vmcs_write_all(segments, FIELD_COUNT(segments));
    if (kstatus_failed(status)) {
        return status;
    }

    if (vmm_loads_cet()) {
        const vmcs_field_t cet[] = {
            {VMCS_GUEST_S_CET, rdmsr(IA32_S_CET)},
            {VMCS_GUEST_SSP, 0},
            {VMCS_GUEST_SSP_TABLE, rdmsr(IA32_INTERRUPT_SSP_TABLE_ADDR)},
        };
        status = vmcs_write_all(cet, FIELD_COUNT(cet));
        if (kstatus_failed(status)) {
            return status;
        }
    }

    uint64_t cr0_fixed0 = caps->cr0_fixed0 & ~(CR0_PE | CR0_PG);
    const vmcs_field_t fields[] = {
        {VMCS_ENTRY_CONTROLS, vmcs_config.entry | ((guest_efer & IA32_EFER_LMA) ? VMX_ENTRY_IA32E_MODE_GUEST : 0)},
        {VMCS_CR0_READ_SHADOW, caller->cr0},
        {VMCS_CR4_READ_SHADOW, caller->cr4},
        {VMCS_GUEST_CR0, vmx_cr_value(caller->cr0, cr0_fixed0, caps->cr0_fixed1)},
        {VMCS_GUEST_CR3, caller->cr3},
        {VMCS_GUEST_CR4, vmx_cr_value(caller->cr4, caps->cr4_fixed0, caps->cr4_fixed1)},
        {VMCS_GUEST_DR7, read_dr7()},
        {VMCS_GUEST_RSP, caller->resume_rsp},
        {VMCS_GUEST_RIP, caller->resume_rip},
        {VMCS_GUEST_RFLAGS, RFLAGS_RESERVED_1},
        {VMCS_GUEST_GDTR_BASE, caller->gdtr_base},
        {VMCS_GUEST_GDTR_LIMIT, caller->gdtr_limit},
        {VMCS_GUEST_IDTR_BASE, caller->idtr_base},
        {VMCS_GUEST_IDTR_LIMIT, caller->idtr_limit},
        {VMCS_GUEST_DEBUGCTL, rdmsr(IA32_DEBUGCTL)},
        {VMCS_GUEST_SYSENTER_CS, rdmsr(IA32_SYSENTER_CS)},
        {VMCS_GUEST_SYSENTER_ESP, rdmsr(IA32_SYSENTER_ESP)},
        {VMCS_GUEST_SYSENTER_EIP, rdmsr(IA32_SYSENTER_EIP)},
        {VMCS_GUEST_PAT, rdmsr(IA32_PAT)},
        {VMCS_GUEST_EFER, guest_efer},
        {VMCS_GUEST_INTERRUPTIBILITY, 0},
        {VMCS_GUEST_ACTIVITY, VMX_ACTIVITY_ACTIVE},
        {VMCS_GUEST_PENDING_DBG, 0},
    };
    return vmcs_write_all(fields, FIELD_COUNT(fields));
}

static kstatus_t flush_guest_translations(void) {
    // Drop translations that earlier software left under this EPTP or VPID.
    // SDM Vol. 3A, "Invalidation of TLBs and Paging-Structure Caches", Vol. 3C,
    // "Guidelines for Use of the INVEPT Instruction"
    kstatus_t status = KSTATUS_SUCCESS;
    if (vmx_caps.ept_vpid_cap & VMX_EPT_INVEPT_ALL_CONTEXT) {
        status = vmx_invept(VMX_INVEPT_ALL_CONTEXT, 0);
    } else if (vmx_caps.ept_vpid_cap & VMX_EPT_INVEPT_SINGLE_CONTEXT) {
        status = vmx_invept(VMX_INVEPT_SINGLE_CONTEXT, this_vcpu()->guest->eptp);
    }
    if (kstatus_succeeded(status) && (vmcs_config.proc2 & VMX_PROC2_VPID)
        && (vmx_caps.ept_vpid_cap & VMX_VPID_INVVPID_ALL_CONTEXT)) {
        status = vmx_invvpid(VMX_INVVPID_ALL_CONTEXT, 0, 0);
    }
    return status;
}

static uint32_t launched_count(void) {
    uint32_t launched = 0;
    for (uint32_t i = 0; i < percpu_count(); i++) {
        launched += __atomic_load_n(&percpu_get(i)->guest_launched, __ATOMIC_RELAXED);
    }
    return launched;
}

kstatus_t vmm_vcpu_prepare(vcpu_t *vcpu) {
    kstatus_t status = pmm_alloc(1, PAGE_SIZE, &vcpu->vmcs_phys);
    if (kstatus_failed(status)) {
        puts("[vmx] ERROR: No memory for the VMCS.\n");
        return status;
    }
    // VMCLEAR initializes the rest and VMPTRLD makes it current.
    // SDM Vol. 3C, "VMCS Region"
    *(volatile uint32_t *)phys_to_virt(vcpu->vmcs_phys) = vmx_basic_revision(vmx_caps.basic);
    status = vmx_vmclear(vcpu->vmcs_phys);
    if (kstatus_succeeded(status)) {
        status = vmx_vmptrld(vcpu->vmcs_phys);
    }
    if (kstatus_failed(status)) {
        return status;
    }
    vcpu->cpu->vcpus[vcpu->guest->id] = vcpu;
    vcpu->cpu->current = vcpu;
    status = write_controls(vcpu);
    if (kstatus_succeeded(status)) {
        status = write_host_state(vcpu->cpu);
    }
    if (kstatus_succeeded(status)) {
        status = flush_guest_translations();
    }
    return status;
}

// Guest 0 goes on with the APIC, timer and TSC settings the firmware made, now in
// its virtual APIC, and the VMM takes the real one.
static kstatus_t take_over_apic(vcpu_t *vcpu) {
    uint64_t base = rdmsr(IA32_APIC_BASE);
    uint64_t deadline = 0;
    if (kstatus_failed(apic_read_firmware(vcpu->apic))) {
        kv("[vmx] ERROR: The firmware must hand over an enabled local APIC in xAPIC mode. IA32_APIC_BASE = ", base);
        return KSTATUS_NOT_SUPPORTED;
    }
    vapic_adopt(vcpu->apic);
    if (vcpu->cpu->vcpus[GUEST_1]) {
        vapic_set(vcpu->cpu->vcpus[GUEST_1]->apic, APIC_VERSION, vapic_get(vcpu->apic, APIC_VERSION));
    }
    vcpu->timer.lvt = vapic_get(vcpu->apic, APIC_LVT_TIMER);
    if ((vcpu->timer.lvt & APIC_LVT_TIMER_MODE_MASK) == APIC_LVT_TIMER_TSC_DEADLINE) {
        deadline = rdmsr(IA32_TSC_DEADLINE);
    }

    apic_take_over();
    if (vcpu->cpu->boot_cpu) {
        clock_init_apic_timer();
    }
    vapic_timer_start(&vcpu->timer, vcpu->apic, clock_rates(), vcpu_tsc(vcpu));
    vapic_timer_set_deadline(&vcpu->timer, vcpu->apic, deadline);
    vcpu->timer_changed = true;
    interrupt_set_local_sources(vcpu);

    if (cpuid(CPUID_LEAF_VENDOR, 0).eax >= CPUID_LEAF_STRUCTURED_EXT
        && (cpuid(CPUID_LEAF_STRUCTURED_EXT, 0).ebx & CPUID_STRUCTURED_EXT_EBX_TSC_ADJUST)) {
        vcpu->tsc_adjust = rdmsr(IA32_TSC_ADJUST);
    }
    return KSTATUS_SUCCESS;
}

kstatus_t vmm_cpu_launch(const boot_caller_state_t *caller) {
    percpu_t *cpu = this_cpu();
    vcpu_t *vcpu;
    kstatus_t status = vcpu_new(&guest0, cpu, &vcpu);
    // Guest 1's first, so that guest 0's VMCS stays the current one.
    if (kstatus_succeeded(status) && guest1_exists()) {
        state_init_cpu();
        status = vmm_vcpu_prepare(cpu->vcpus[GUEST_1]);
        if (kstatus_succeeded(status)) {
            status = state_new(&vcpu->state);
        }
    }
    if (kstatus_succeeded(status)) {
        status = vmm_vcpu_prepare(vcpu);
    }
    if (kstatus_succeeded(status)) {
        status = write_guest_state(caller, rdmsr(IA32_EFER));
    }
    if (kstatus_succeeded(status)) {
        status = take_over_apic(vcpu);
    }
    if (kstatus_failed(status)) {
        return status;
    }

    // Only a warning: the hardware has the last word on VM entry, and the
    // checker just explains a refusal.
    vmx_entry_problem_t problem;
    if (vmx_entry_check(&vmx_caps, phys_bits, vmcs_read_for_check, &problem)) {
        puts("[vmx] WARNING: The entry checker expects VMLAUNCH to fail:\n");
        vmm_report_entry_failure();
    }

    puts("[vmx] ");
    put_cpu(cpu);
    puts(": VMCS at ");
    puthex(vcpu->vmcs_phys);
    puts(", resuming the firmware at ");
    puthex(caller->resume_rip);
    puts(" as guest 0\n");

    __atomic_store_n(&cpu->guest_launched, true, __ATOMIC_RELEASE);
    uint32_t launched = launched_count();
    if (launched == percpu_count()) {
        puts("[vmx] ");
        putdec(launched);
        puts(" of ");
        putdec(percpu_count());
        puts(" processors run guest 0.\n");
        puts("[kernel] SUCCESS: Kernel initialized successfully.\n");
    }
    console_unlock();

    // The first entry skips vmx_exit_handler(), which does this for all others. A
    // kick makes the guest exit at once if anything came in too late.
    interrupt_prepare_entry(vcpu);
    vcpu->launched = true;
    __atomic_store_n(&cpu->in_guest, true, __ATOMIC_SEQ_CST);
    if (interrupt_waiting(vcpu) || switch_pending()) {
        apic_send_ipi(cpu->apic_id, HOST_VECTOR_KICK);
    }
    status = vmx_vmlaunch();

    console_lock();
    __atomic_store_n(&cpu->guest_launched, false, __ATOMIC_RELEASE);
    puts("[vmx] ERROR: ");
    put_cpu(cpu);
    puts(": VMLAUNCH failed.\n");
    vmm_report_entry_failure();
    return status;
}
