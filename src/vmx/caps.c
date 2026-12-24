#include "vmx/caps.h"
#include "arch/msr.h"
#include "mm/page.h"
#include "vmx/vmcs.h"

kstatus_t vmx_caps_read(vmx_caps_t *caps, msr_read_fn read_msr) {
    if (!caps || !read_msr) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    *caps = (vmx_caps_t){0};
    caps->basic = read_msr(IA32_VMX_BASIC);

    bool has_true = (caps->basic & VMX_BASIC_TRUE_CTLS) != 0;
    caps->pinbased  = vmx_ctl_cap(read_msr(has_true ? IA32_VMX_TRUE_PINBASED_CTLS : IA32_VMX_PINBASED_CTLS),
                                  VMX_PIN_DEFAULT1);
    caps->procbased = vmx_ctl_cap(read_msr(has_true ? IA32_VMX_TRUE_PROCBASED_CTLS : IA32_VMX_PROCBASED_CTLS),
                                  VMX_PROC_DEFAULT1);
    caps->exit      = vmx_ctl_cap(read_msr(has_true ? IA32_VMX_TRUE_EXIT_CTLS : IA32_VMX_EXIT_CTLS),
                                  VMX_EXIT_DEFAULT1);
    caps->entry     = vmx_ctl_cap(read_msr(has_true ? IA32_VMX_TRUE_ENTRY_CTLS : IA32_VMX_ENTRY_CTLS),
                                  VMX_ENTRY_DEFAULT1);

    caps->misc       = read_msr(IA32_VMX_MISC);
    caps->cr0_fixed0 = read_msr(IA32_VMX_CR0_FIXED0);
    caps->cr0_fixed1 = read_msr(IA32_VMX_CR0_FIXED1);
    caps->cr4_fixed0 = read_msr(IA32_VMX_CR4_FIXED0);
    caps->cr4_fixed1 = read_msr(IA32_VMX_CR4_FIXED1);

    // The remaining MSRs exist only on CPUs that support what they describe.
    if (vmx_ctl_may_be_1(caps->procbased, VMX_PROC_SECONDARY_CONTROLS)) {
        // Every secondary control may be 0, so there is no default1 class.
        caps->procbased2 = vmx_ctl_cap(read_msr(IA32_VMX_PROCBASED_CTLS2), 0);
    }

    if (vmx_ctl_may_be_1(caps->procbased, VMX_PROC_TERTIARY_CONTROLS)) {
        caps->procbased3 = read_msr(IA32_VMX_PROCBASED_CTLS3);
    }

    if (vmx_ctl_may_be_1(caps->procbased2, VMX_PROC2_EPT) || vmx_ctl_may_be_1(caps->procbased2, VMX_PROC2_VPID)) {
        caps->ept_vpid_cap = read_msr(IA32_VMX_EPT_VPID_CAP);
    }

    if (vmx_ctl_may_be_1(caps->procbased2, VMX_PROC2_VMFUNC)) {
        caps->vmfunc = read_msr(IA32_VMX_VMFUNC);
    }

    return KSTATUS_SUCCESS;
}

kstatus_t vmx_ctl_value(vmx_ctl_cap_t cap, uint32_t want_1, uint32_t want_0, uint32_t *value_out) {
    if (!value_out || (want_1 & want_0)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    if ((want_1 & ~cap.may_be_1) || (want_0 & cap.must_be_1)) {
        return KSTATUS_NOT_SUPPORTED;
    }

    uint32_t defaults = cap.must_be_1 | (cap.default1 & cap.may_be_1);
    *value_out = (defaults & ~want_0) | want_1;
    return KSTATUS_SUCCESS;
}

bool vmx_basic_usable(uint64_t basic) {
    uint32_t size = vmx_basic_region_size(basic);

    return size != 0 && size <= PAGE_SIZE
           && vmx_basic_mem_type(basic) == VMX_MEM_TYPE_WB
           && (basic & VMX_BASIC_PHYS_ADDR_32) == 0;
}

static bool ctl_cap_equal(vmx_ctl_cap_t a, vmx_ctl_cap_t b) {
    return a.must_be_1 == b.must_be_1 && a.may_be_1 == b.may_be_1 && a.default1 == b.default1;
}

// Field by field, because memcmp would compare the struct's padding too.
bool vmx_caps_equal(const vmx_caps_t *a, const vmx_caps_t *b) {
    return a->basic == b->basic
           && ctl_cap_equal(a->pinbased, b->pinbased)
           && ctl_cap_equal(a->procbased, b->procbased)
           && ctl_cap_equal(a->procbased2, b->procbased2)
           && a->procbased3 == b->procbased3
           && ctl_cap_equal(a->exit, b->exit)
           && ctl_cap_equal(a->entry, b->entry)
           && a->misc == b->misc
           && a->cr0_fixed0 == b->cr0_fixed0 && a->cr0_fixed1 == b->cr0_fixed1
           && a->cr4_fixed0 == b->cr4_fixed0 && a->cr4_fixed1 == b->cr4_fixed1
           && a->ept_vpid_cap == b->ept_vpid_cap
           && a->vmfunc == b->vmfunc;
}

kstatus_t vmx_feature_control_value(uint64_t current, uint64_t *value_out) {
    if (!value_out) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    if ((current & IA32_FEATURE_CONTROL_LOCK) == 0) {
        *value_out = current | IA32_FEATURE_CONTROL_LOCK | IA32_FEATURE_CONTROL_VMXON_OUTSIDE_SMX;
        return KSTATUS_SUCCESS;
    }
    if ((current & IA32_FEATURE_CONTROL_VMXON_OUTSIDE_SMX) == 0) {
        return KSTATUS_NOT_SUPPORTED;
    }
    *value_out = current;
    return KSTATUS_SUCCESS;
}

// What docs/architecture.md relies on. A required feature has no fallback. An
// optional one has a slower path, or matters only to a later milestone.
const vmx_feature_t vmx_features[] = {
    // The switch IPI must exit even while the guest has interrupts off, and the
    // exit must say which vector it was.
    {"external-interrupt exiting",          VMX_FEATURE_PIN,   VMX_PIN_EXTERNAL_INTERRUPT_EXITING, false, true},
    {"acknowledge interrupt on exit",       VMX_FEATURE_EXIT,  VMX_EXIT_ACK_INTERRUPT_ON_EXIT,     false, true},

    // An NMI goes to guest 0, whichever guest it interrupts. A window exit says when
    // the guest can take one, or an interrupt from the 8259.
    {"NMI exiting",                         VMX_FEATURE_PIN,   VMX_PIN_NMI_EXITING,                false, true},
    {"virtual NMIs",                        VMX_FEATURE_PIN,   VMX_PIN_VIRTUAL_NMIS,               false, true},
    {"interrupt-window exiting",            VMX_FEATURE_PROC,  VMX_PROC_INTERRUPT_WINDOW_EXITING,  false, true},
    {"NMI-window exiting",                  VMX_FEATURE_PROC,  VMX_PROC_NMI_WINDOW_EXITING,        false, true},

    // MSR and port accesses exit only where a bitmap says so, an idle guest
    // halts the real core, and with EPT, CR3 accesses need no exit.
    {"use MSR bitmaps",                     VMX_FEATURE_PROC,  VMX_PROC_MSR_BITMAPS,               false, true},
    {"use I/O bitmaps",                     VMX_FEATURE_PROC,  VMX_PROC_IO_BITMAPS,                false, true},
    {"HLT exiting off",                     VMX_FEATURE_PROC,  VMX_PROC_HLT_EXITING,               true,  true},
    {"CR3-load and CR3-store exiting off",  VMX_FEATURE_PROC,  VMX_PROC_CR3_LOAD_EXITING | VMX_PROC_CR3_STORE_EXITING, true, true},
    {"activate secondary controls",         VMX_FEATURE_PROC,  VMX_PROC_SECONDARY_CONTROLS,        false, true},

    // Each guest sees the host TSC plus its own offset.
    {"use TSC offsetting",                  VMX_FEATURE_PROC,  VMX_PROC_TSC_OFFSETTING,            false, true},

    // One four-level, write-back EPT per guest. Unrestricted guest lets INIT and
    // SIPI restart a vCPU in real mode.
    {"enable EPT",                          VMX_FEATURE_PROC2, VMX_PROC2_EPT,                      false, true},
    {"unrestricted guest",                  VMX_FEATURE_PROC2, VMX_PROC2_UNRESTRICTED_GUEST,       false, true},
    {"EPT four-level walk",                 VMX_FEATURE_EPT_VPID, VMX_EPT_WALK_LENGTH_4,           false, true},
    {"EPT write-back paging structures",    VMX_FEATURE_EPT_VPID, VMX_EPT_MEM_TYPE_WB,             false, true},
    {"INVEPT",                              VMX_FEATURE_EPT_VPID, VMX_EPT_INVEPT,                  false, true},
    {"INVEPT single-context",               VMX_FEATURE_EPT_VPID, VMX_EPT_INVEPT_SINGLE_CONTEXT,   false, false},
    {"EPT 2 MiB pages",                     VMX_FEATURE_EPT_VPID, VMX_EPT_PAGE_2M,                 false, false},
    {"EPT 1 GiB pages",                     VMX_FEATURE_EPT_VPID, VMX_EPT_PAGE_1G,                 false, false},

    // Without a VPID per guest, every VM entry and exit flushes the TLB.
    {"enable VPID",                         VMX_FEATURE_PROC2, VMX_PROC2_VPID,                     false, false},
    {"INVVPID single-context",              VMX_FEATURE_EPT_VPID, VMX_VPID_INVVPID_SINGLE_CONTEXT, false, false},

    // A 64-bit host, 64-bit guests, and each side's EFER and PAT. The world
    // switch saves the rest by hand.
    {"64-bit host",                         VMX_FEATURE_EXIT,  VMX_EXIT_HOST_ADDRESS_SPACE_SIZE,   false, true},
    {"IA-32e mode guest",                   VMX_FEATURE_ENTRY, VMX_ENTRY_IA32E_MODE_GUEST,         false, true},
    {"save and load IA32_EFER on exit",     VMX_FEATURE_EXIT,  VMX_EXIT_SAVE_EFER | VMX_EXIT_LOAD_EFER, false, true},
    {"load IA32_EFER on entry",             VMX_FEATURE_ENTRY, VMX_ENTRY_LOAD_EFER,                false, true},
    {"save and load IA32_PAT on exit",      VMX_FEATURE_EXIT,  VMX_EXIT_SAVE_PAT | VMX_EXIT_LOAD_PAT, false, true},
    {"load IA32_PAT on entry",              VMX_FEATURE_ENTRY, VMX_ENTRY_LOAD_PAT,                 false, true},

    // A virtual xAPIC whose accesses, deliveries, IPIs and EOIs mostly don't exit.
    {"use TPR shadow",                      VMX_FEATURE_PROC,  VMX_PROC_TPR_SHADOW,                false, true},
    {"virtualize APIC accesses",            VMX_FEATURE_PROC2, VMX_PROC2_VIRTUALIZE_APIC_ACCESSES, false, true},
    {"APIC-register virtualization",        VMX_FEATURE_PROC2, VMX_PROC2_APIC_REGISTER_VIRT,       false, true},
    {"virtual-interrupt delivery",          VMX_FEATURE_PROC2, VMX_PROC2_VIRTUAL_INTERRUPT_DELIVERY, false, true},
    {"process posted interrupts",           VMX_FEATURE_PIN,   VMX_PIN_POSTED_INTERRUPTS,          false, true},
    {"IPI virtualization",                  VMX_FEATURE_PROC3, VMX_PROC3_IPI_VIRTUALIZATION,       false, false},

    // Parks a vCPU until its SIPI.
    {"HLT activity state",                  VMX_FEATURE_MISC,  VMX_MISC_ACTIVITY_HLT,              false, true},

    // These raise #UD in the guest unless enabled. Without the control, the
    // CPUID exit has to hide the feature.
    {"enable RDTSCP",                       VMX_FEATURE_PROC2, VMX_PROC2_RDTSCP,                   false, false},
    {"enable INVPCID",                      VMX_FEATURE_PROC2, VMX_PROC2_INVPCID,                  false, false},
    {"enable XSAVES/XRSTORS",               VMX_FEATURE_PROC2, VMX_PROC2_XSAVES,                   false, false},
    {"enable user wait and pause",          VMX_FEATURE_PROC2, VMX_PROC2_USER_WAIT_PAUSE,          false, false},

    // The boot CPU's clock for polling the VT-d units for blocked DMA.
    {"VMX-preemption timer",                VMX_FEATURE_PIN,   VMX_PIN_PREEMPTION_TIMER,           false, true},
    {"save VMX-preemption timer value",     VMX_FEATURE_EXIT,  VMX_EXIT_SAVE_PREEMPTION_TIMER,     false, true},
};

const size_t vmx_feature_count = sizeof vmx_features / sizeof vmx_features[0];

bool vmx_feature_supported(const vmx_caps_t *caps, const vmx_feature_t *feature) {
    vmx_ctl_cap_t cap;

    switch (feature->kind) {
    case VMX_FEATURE_PIN:   cap = caps->pinbased;   break;
    case VMX_FEATURE_PROC:  cap = caps->procbased;  break;
    case VMX_FEATURE_PROC2: cap = caps->procbased2; break;
    case VMX_FEATURE_EXIT:  cap = caps->exit;       break;
    case VMX_FEATURE_ENTRY: cap = caps->entry;      break;

    case VMX_FEATURE_PROC3:
        return feature->want_0 || (caps->procbased3 & feature->bit) == feature->bit;
    case VMX_FEATURE_EPT_VPID:
        return (caps->ept_vpid_cap & feature->bit) == feature->bit;
    case VMX_FEATURE_MISC:
        return (caps->misc & feature->bit) == feature->bit;

    default:
        return false;
    }

    uint32_t control = (uint32_t)feature->bit;
    return feature->want_0 ? vmx_ctl_may_be_0(cap, control) : vmx_ctl_may_be_1(cap, control);
}

size_t vmx_caps_missing(const vmx_caps_t *caps) {
    size_t missing = vmx_basic_usable(caps->basic) ? 0 : 1;

    for (size_t i = 0; i < vmx_feature_count; i++) {
        if (vmx_features[i].required && !vmx_feature_supported(caps, &vmx_features[i])) {
            missing++;
        }
    }
    return missing;
}
