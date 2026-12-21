#ifndef VMX_CAPS_H
#define VMX_CAPS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "arch/msr.h"
#include "status.h"

// The VMX capability MSRs
#define IA32_VMX_BASIC               0x480u
#define IA32_VMX_PINBASED_CTLS       0x481u
#define IA32_VMX_PROCBASED_CTLS      0x482u
#define IA32_VMX_EXIT_CTLS           0x483u
#define IA32_VMX_ENTRY_CTLS          0x484u
#define IA32_VMX_MISC                0x485u
#define IA32_VMX_CR0_FIXED0          0x486u
#define IA32_VMX_CR0_FIXED1          0x487u
#define IA32_VMX_CR4_FIXED0          0x488u
#define IA32_VMX_CR4_FIXED1          0x489u
#define IA32_VMX_VMCS_ENUM           0x48Au
#define IA32_VMX_PROCBASED_CTLS2     0x48Bu // exists if the primary controls allow "activate secondary controls"
#define IA32_VMX_EPT_VPID_CAP        0x48Cu // exists if the secondary controls allow "enable EPT" or "enable VPID"
#define IA32_VMX_TRUE_PINBASED_CTLS  0x48Du // the four TRUE MSRs exist if IA32_VMX_BASIC has VMX_BASIC_TRUE_CTLS
#define IA32_VMX_TRUE_PROCBASED_CTLS 0x48Eu
#define IA32_VMX_TRUE_EXIT_CTLS      0x48Fu
#define IA32_VMX_TRUE_ENTRY_CTLS     0x490u
#define IA32_VMX_VMFUNC              0x491u // exists if the secondary controls allow "enable VM functions"
#define IA32_VMX_PROCBASED_CTLS3     0x492u // exists if the primary controls allow "activate tertiary controls"

// IA32_VMX_BASIC
#define VMX_BASIC_REVISION_MASK     0x7FFFFFFFull // bits 30:0: the VMCS revision ID, written to the start of the VMXON region and of each VMCS
#define VMX_BASIC_REGION_SIZE_SHIFT 32            // bits 44:32: bytes to allocate for the VMXON region and each VMCS, 1 to 4096
#define VMX_BASIC_REGION_SIZE_MASK  0x1FFFull
#define VMX_BASIC_PHYS_ADDR_32      (1ull << 48)  // VMX structures must sit below 4 GiB; always 0 on CPUs with Intel 64
#define VMX_BASIC_MEM_TYPE_SHIFT    50            // bits 53:50: memory type for the VMCS and the structures it points at
#define VMX_BASIC_MEM_TYPE_MASK     0xFull
#define VMX_BASIC_INS_OUTS_INFO     (1ull << 54)  // INS and OUTS exits report instruction information
#define VMX_BASIC_TRUE_CTLS         (1ull << 55)  // the IA32_VMX_TRUE_*_CTLS MSRs exist and say which default1 controls may be 0
#define VMX_BASIC_NO_ERROR_CODE_CHECK (1ull << 56) // VM entry doesn't check the deliver-error-code bit against the vector
#define VMX_BASIC_NESTED_EXCEPTION    (1ull << 58) // the injected-event nested-exception bit may be 1

// Memory types in IA32_VMX_BASIC
#define VMX_MEM_TYPE_UC 0
#define VMX_MEM_TYPE_WB 6

// IA32_VMX_MISC
#define VMX_MISC_PREEMPTION_TIMER_RATE_MASK 0x1Full    // bits 4:0: the timer counts down once each time this TSC bit changes
#define VMX_MISC_STORES_LMA                 (1ull << 5) // exits store IA32_EFER.LMA into "IA-32e mode guest"
#define VMX_MISC_ACTIVITY_HLT               (1ull << 6) // VM entry can put the guest in the HLT activity state
#define VMX_MISC_ACTIVITY_SHUTDOWN          (1ull << 7)
#define VMX_MISC_ACTIVITY_WAIT_FOR_SIPI     (1ull << 8) // VM entry can park a vCPU until a SIPI exits
#define VMX_MISC_CR3_TARGETS_SHIFT          16          // bits 24:16: how many CR3-target values the VMCS holds
#define VMX_MISC_CR3_TARGETS_MASK           0x1FFull
#define VMX_MISC_VMWRITE_ALL_FIELDS         (1ull << 29) // VMWRITE can also write the VM-exit information fields
#define VMX_MISC_ZERO_LENGTH_INJECTION      (1ull << 30) // software events may be injected with instruction length 0

// IA32_VMX_EPT_VPID_CAP
#define VMX_EPT_EXECUTE_ONLY              (1ull << 0)
#define VMX_EPT_WALK_LENGTH_4             (1ull << 6)  // four-level EPT
#define VMX_EPT_WALK_LENGTH_5             (1ull << 7)  // five-level EPT
#define VMX_EPT_MEM_TYPE_UC               (1ull << 8)  // the EPT paging structures may be uncacheable
#define VMX_EPT_MEM_TYPE_WB               (1ull << 14) // the EPT paging structures may be write-back
#define VMX_EPT_PAGE_2M                   (1ull << 16) // an EPT PDE may map a 2 MiB page
#define VMX_EPT_PAGE_1G                   (1ull << 17) // an EPT PDPTE may map a 1 GiB page
#define VMX_EPT_INVEPT                    (1ull << 20)
#define VMX_EPT_ACCESSED_DIRTY            (1ull << 21)
#define VMX_EPT_ADVANCED_EXIT_INFO        (1ull << 22)
#define VMX_EPT_INVEPT_SINGLE_CONTEXT     (1ull << 25) // INVEPT can flush one EPT's translations
#define VMX_EPT_INVEPT_ALL_CONTEXT        (1ull << 26) // INVEPT can flush every EPT's translations
#define VMX_VPID_INVVPID                  (1ull << 32)
#define VMX_VPID_INVVPID_ADDRESS          (1ull << 40) // INVVPID can flush one linear address of one VPID
#define VMX_VPID_INVVPID_SINGLE_CONTEXT   (1ull << 41) // INVVPID can flush one VPID
#define VMX_VPID_INVVPID_ALL_CONTEXT      (1ull << 42) // INVVPID can flush every VPID
#define VMX_VPID_INVVPID_SINGLE_CONTEXT_GLOBALS (1ull << 43)

// What one 32-bit control field may hold, from a capability MSR: the low half
// gives the allowed 0-settings (a 1 there means the control must be 1), the
// high half the allowed 1-settings (a 0 there means the control must be 0).
// SDM Vol. 3D, "VM-Execution Controls".
typedef struct {
    uint32_t must_be_1;
    uint32_t may_be_1;
    uint32_t default1; // the default1 class (VMX_*_DEFAULT1): 1 unless software knows it wants the control at 0
} vmx_ctl_cap_t;

// The VMX capability MSRs of one CPU, decoded. A capability whose MSR doesn't
// exist reads as zero: nothing may be set.
typedef struct {
    uint64_t      basic;
    vmx_ctl_cap_t pinbased;   // from the TRUE MSR when the CPU has them
    vmx_ctl_cap_t procbased;  // likewise
    vmx_ctl_cap_t procbased2;
    uint64_t      procbased3; // allowed 1-settings of the 64 tertiary controls; all may be 0
    vmx_ctl_cap_t exit;       // from the TRUE MSR when the CPU has them
    vmx_ctl_cap_t entry;      // likewise
    uint64_t      misc;
    uint64_t      cr0_fixed0; // a 1 here: CR0 bit must be 1 in VMX operation
    uint64_t      cr0_fixed1; // a 0 here: CR0 bit must be 0 in VMX operation
    uint64_t      cr4_fixed0;
    uint64_t      cr4_fixed1;
    uint64_t      ept_vpid_cap;
    uint64_t      vmfunc;
} vmx_caps_t;

static inline vmx_ctl_cap_t vmx_ctl_cap(uint64_t msr, uint32_t default1) {
    return (vmx_ctl_cap_t){
        .must_be_1 = (uint32_t)msr,
        .may_be_1  = (uint32_t)(msr >> 32),
        .default1  = default1,
    };
}

static inline bool vmx_ctl_may_be_1(vmx_ctl_cap_t cap, uint32_t control) {
    return (cap.may_be_1 & control) == control;
}

static inline bool vmx_ctl_may_be_0(vmx_ctl_cap_t cap, uint32_t control) {
    return (cap.must_be_1 & control) == 0;
}

static inline uint32_t vmx_basic_revision(uint64_t basic) {
    return (uint32_t)(basic & VMX_BASIC_REVISION_MASK);
}

static inline uint32_t vmx_basic_region_size(uint64_t basic) {
    return (uint32_t)((basic >> VMX_BASIC_REGION_SIZE_SHIFT) & VMX_BASIC_REGION_SIZE_MASK);
}

static inline uint32_t vmx_basic_mem_type(uint64_t basic) {
    return (uint32_t)((basic >> VMX_BASIC_MEM_TYPE_SHIFT) & VMX_BASIC_MEM_TYPE_MASK);
}

// Reads every capability MSR the CPU has, and none it doesn't: each optional
// MSR is read only once the MSRs before it say it exists.
kstatus_t vmx_caps_read(vmx_caps_t *caps, msr_read_fn read_msr);

// The value for one control field
kstatus_t vmx_ctl_value(vmx_ctl_cap_t cap, uint32_t want_1, uint32_t want_0, uint32_t *value_out);

// Whether the VMM can use the VMXON region and VMCS layout IA32_VMX_BASIC describes.
bool vmx_basic_usable(uint64_t basic);

// Whether two CPUs report the same VMX capabilities.
bool vmx_caps_equal(const vmx_caps_t *a, const vmx_caps_t *b);

// What IA32_FEATURE_CONTROL has to hold before VMXON outside SMX, given what it
// holds now. Firmware that locked it with VMXON allowed outside SMX leaves
// nothing to do: the value comes back unchanged. Unlocked, it gets VMXON outside
// SMX and the lock bit, its other bits kept, and the caller writes it. Locked
// with VMXON off, only a reset unlocks it: KSTATUS_NOT_SUPPORTED. SDM Vol. 3C,
// "Enabling and Entering VMX Operation".
kstatus_t vmx_feature_control_value(uint64_t current, uint64_t *value_out);

// A CR0 or CR4 value with the VMX-fixed bits applied: each bit FIXED0 has at 1
// is set, each bit FIXED1 has at 0 is cleared, and the rest keep their value.
// VMXON fails unless CR0 and CR4 hold these, and they can't change while the
// CPU is in VMX operation (SDM Vol. 3C, "Restrictions on VMX Operation"; SDM
// Vol. 3D, "VMX-Fixed Bits in CR0" and "VMX-Fixed Bits in CR4").
static inline uint64_t vmx_cr_value(uint64_t cr, uint64_t fixed0, uint64_t fixed1) {
    return (cr | fixed0) & fixed1;
}

// Where a feature's bit lives.
typedef enum {
    VMX_FEATURE_PIN,        // a pin-based control
    VMX_FEATURE_PROC,       // a primary processor-based control
    VMX_FEATURE_PROC2,      // a secondary processor-based control
    VMX_FEATURE_PROC3,      // a tertiary processor-based control
    VMX_FEATURE_EXIT,       // a VM-exit control
    VMX_FEATURE_ENTRY,      // a VM-entry control
    VMX_FEATURE_EPT_VPID,   // a bit of IA32_VMX_EPT_VPID_CAP
    VMX_FEATURE_MISC,       // a bit of IA32_VMX_MISC
} vmx_feature_kind_t;

// One VMX feature the design relies on, as the report lists it.
typedef struct {
    const char        *name;
    vmx_feature_kind_t kind;
    uint64_t           bit;      // the control or capability bit, as a mask
    bool               want_0;   // the design needs this control at 0 (an exit it doesn't want), not at 1
    bool               required; // without it the design doesn't work; otherwise there is a slower fallback
} vmx_feature_t;

extern const vmx_feature_t vmx_features[];
extern const size_t vmx_feature_count;

bool vmx_feature_supported(const vmx_caps_t *caps, const vmx_feature_t *feature);

// How many required features `caps` lacks, counting an unusable
// IA32_VMX_BASIC as one.
size_t vmx_caps_missing(const vmx_caps_t *caps);

#endif // VMX_CAPS_H
