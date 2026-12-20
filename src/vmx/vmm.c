#include "vmx/vmm.h"
#include "arch/cpuid.h"
#include "arch/cr.h"
#include "arch/msr.h"
#include "arch/percpu.h"
#include "mem.h"
#include "mm/hhdm.h"
#include "mm/pmm.h"
#include "serial.h"
#include "vmx/caps.h"
#include "vmx/instr.h"

// The boot CPU's VMX capabilities. Every core should report the same.
static vmx_caps_t vmx_caps;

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

kstatus_t vmm_init(void) {
    kstatus_t status = check_cpu();
    if (kstatus_failed(status)) {
        return status;
    }

    // The capability MSRs are readable even when firmware locked VMXON off,
    // so the report still comes out in that case.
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
    return KSTATUS_SUCCESS;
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

    // Firmware sets IA32_FEATURE_CONTROL on every core, but each core has its
    // own copy, so each one checks its own.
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
    // The design assumes every core has the same VMX features, P-cores and
    // E-cores alike, and builds one set of controls from the boot CPU's.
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
