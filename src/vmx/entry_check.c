#include "vmx/entry_check.h"
#include "arch/cr.h"
#include "arch/idt.h"
#include "arch/msr.h"
#include "kernel.h"
#include "mm/page.h"
#include "mm/pagetable.h"
#include "vmx/vmcs.h"

// SDM Vol. 3C section titles, in the order VM entry makes the checks.
static const char SEC_EXEC[]         = "VM-Execution Control Fields";
static const char SEC_EXIT[]         = "VM-Exit Control Fields";
static const char SEC_ENTRY[]        = "VM-Entry Control Fields";
static const char SEC_HOST_CR[]      = "Checks on Host Control Registers, MSRs, and SSP";
static const char SEC_HOST_SEG[]     = "Checks on Host Segment and Descriptor-Table Registers";
static const char SEC_HOST_SIZE[]    = "Checks Related to Address-Space Size";
static const char SEC_GUEST_CR[]     = "Checks on Guest Control Registers, Debug Registers, and MSRs";
static const char SEC_GUEST_SEG[]    = "Checks on Guest Segment Registers";
static const char SEC_GUEST_DT[]     = "Checks on Guest Descriptor-Table Registers";
static const char SEC_GUEST_RIP[]    = "Checks on Guest RIP, RFLAGS, and SSP";
static const char SEC_GUEST_NONREG[] = "Checks on Guest Non-Register State";
static const char SEC_GUEST_PDPTE[]  = "Checks on Guest Page-Directory-Pointer-Table Entries";

// Controls this file has rules for, plus those that need none. Any other set
// control is reported, because its rules go unchecked here.
#define PIN_COVERED (VMX_PIN_DEFAULT1 | VMX_PIN_EXTERNAL_INTERRUPT_EXITING | VMX_PIN_NMI_EXITING \
                     | VMX_PIN_VIRTUAL_NMIS | VMX_PIN_PREEMPTION_TIMER | VMX_PIN_POSTED_INTERRUPTS)
#define PROC_COVERED (VMX_PROC_DEFAULT1 | VMX_PROC_INTERRUPT_WINDOW_EXITING | VMX_PROC_TSC_OFFSETTING     \
                      | VMX_PROC_HLT_EXITING | VMX_PROC_INVLPG_EXITING | VMX_PROC_MWAIT_EXITING            \
                      | VMX_PROC_RDPMC_EXITING | VMX_PROC_RDTSC_EXITING | VMX_PROC_CR3_LOAD_EXITING        \
                      | VMX_PROC_CR3_STORE_EXITING | VMX_PROC_TERTIARY_CONTROLS | VMX_PROC_CR8_LOAD_EXITING \
                      | VMX_PROC_CR8_STORE_EXITING | VMX_PROC_NMI_WINDOW_EXITING | VMX_PROC_MOV_DR_EXITING \
                      | VMX_PROC_UNCONDITIONAL_IO_EXITING | VMX_PROC_IO_BITMAPS | VMX_PROC_MONITOR_TRAP_FLAG \
                      | VMX_PROC_MSR_BITMAPS | VMX_PROC_MONITOR_EXITING | VMX_PROC_PAUSE_EXITING           \
                      | VMX_PROC_SECONDARY_CONTROLS | VMX_PROC_TPR_SHADOW)
#define PROC2_COVERED (VMX_PROC2_EPT | VMX_PROC2_DESCRIPTOR_TABLE_EXITING | VMX_PROC2_RDTSCP | VMX_PROC2_VPID \
                       | VMX_PROC2_WBINVD_EXITING | VMX_PROC2_UNRESTRICTED_GUEST | VMX_PROC2_PAUSE_LOOP_EXITING \
                       | VMX_PROC2_RDRAND_EXITING | VMX_PROC2_INVPCID | VMX_PROC2_XSAVES                      \
                       | VMX_PROC2_MODE_BASED_EPT_EXECUTE | VMX_PROC2_USER_WAIT_PAUSE                          \
                       | VMX_PROC2_VIRTUALIZE_APIC_ACCESSES | VMX_PROC2_VIRTUALIZE_X2APIC                    \
                       | VMX_PROC2_APIC_REGISTER_VIRT | VMX_PROC2_VIRTUAL_INTERRUPT_DELIVERY)
#define PROC3_COVERED 0ull
#define EXIT_COVERED (VMX_EXIT_DEFAULT1 | VMX_EXIT_SAVE_DEBUG_CONTROLS | VMX_EXIT_HOST_ADDRESS_SPACE_SIZE \
                      | VMX_EXIT_ACK_INTERRUPT_ON_EXIT | VMX_EXIT_SAVE_PAT | VMX_EXIT_LOAD_PAT             \
                      | VMX_EXIT_SAVE_EFER | VMX_EXIT_LOAD_EFER | VMX_EXIT_SAVE_PREEMPTION_TIMER)
#define ENTRY_COVERED (VMX_ENTRY_DEFAULT1 | VMX_ENTRY_LOAD_DEBUG_CONTROLS | VMX_ENTRY_IA32E_MODE_GUEST     \
                       | VMX_ENTRY_TO_SMM | VMX_ENTRY_DEACTIVATE_DUAL_MONITOR | VMX_ENTRY_LOAD_PAT         \
                       | VMX_ENTRY_LOAD_EFER | VMX_ENTRY_LOAD_CET_STATE)

// The hardware exceptions that push an error code.
// SDM Vol. 3C, "VM-Entry Control Fields"
#define ERROR_CODE_VECTORS (1u << VECTOR_DF | 1u << VECTOR_TS | 1u << VECTOR_NP | 1u << VECTOR_SS \
                            | 1u << VECTOR_GP | 1u << VECTOR_PF | 1u << VECTOR_AC)

// What one walk carries between groups of checks. The control words are checked
// first, so later groups can trust them to say which fields exist.
typedef struct {
    const vmx_caps_t    *caps;
    uint32_t             phys_bits;
    vmcs_read_fn         read;
    vmx_entry_problem_t *problem;
    uint32_t             pin;
    uint32_t             proc;
    uint32_t             proc2; // 0 unless "activate secondary controls" is 1
    uint64_t             proc3; // 0 unless "activate tertiary controls" is 1
    uint32_t             exit;
    uint32_t             entry;
} walk_t;

static bool fail(walk_t *w, const char *section, const char *check, uint32_t field, uint64_t value) {
    *w->problem = (vmx_entry_problem_t){.check = check, .section = section, .field = field, .value = value};
    return true;
}

static uint32_t read32(const walk_t *w, uint32_t field) {
    return (uint32_t)w->read(field);
}

static bool fits_phys(const walk_t *w, uint64_t addr) {
    return w->phys_bits >= 64 || (addr >> w->phys_bits) == 0;
}

static bool page_aligned_phys(const walk_t *w, uint64_t addr) {
    return (addr & PAGE_MASK) == 0 && fits_phys(w, addr);
}

// Bits 63:47 must be equal. On a CPU with 57-bit addresses this is stricter than
// the hardware, never laxer.
static bool canonical(uint64_t addr) {
    uint64_t high = addr >> (PT_LINEAR_BITS - 1);
    return high == 0 || high == (UINT64_MAX >> (PT_LINEAR_BITS - 1));
}

// Bits 63:48 must be equal. VM entry asks only this of a 64-bit guest RIP, which
// bit 47 may leave non-canonical.
static bool high_bits_identical(uint64_t addr) {
    uint64_t high = addr >> PT_LINEAR_BITS;
    return high == 0 || high == (UINT64_MAX >> PT_LINEAR_BITS);
}

// Checks against IA32_VMX_CRn_FIXED0 and FIXED1, ignoring the bits in exempt.
static bool cr_fixed_ok(uint64_t cr, uint64_t fixed0, uint64_t fixed1, uint64_t exempt) {
    return (((~cr & fixed0) | (cr & ~fixed1)) & ~exempt) == 0;
}

static bool pat_valid(uint64_t pat) {
    for (unsigned i = 0; i < IA32_PAT_ENTRIES; i++) {
        uint8_t type = (uint8_t)(pat >> (i * IA32_PAT_ENTRY_BITS));
        if ((type & ~IA32_PAT_TYPE_MASK) || ((IA32_PAT_VALID_TYPES >> type) & 1) == 0) {
            return false;
        }
    }
    return true;
}

static bool event_valid(uint32_t intr_info) {
    return (intr_info & VMX_INTR_INFO_VALID) != 0;
}

static uint32_t event_type(uint32_t intr_info) {
    return (intr_info & VMX_INTR_INFO_TYPE_MASK) >> VMX_INTR_INFO_TYPE_SHIFT;
}

// Every required bit must be set, and no bit that the capability doesn't allow
// or this checker has no rules for.
static bool check_control_word(walk_t *w, const char *section, uint32_t field, uint64_t value,
                               uint64_t must_be_1, uint64_t may_be_1, uint64_t covered) {
    if (~value & must_be_1) {
        return fail(w, section, "a control the capability MSR requires at 1 is 0", field, value);
    }
    if (value & ~may_be_1) {
        return fail(w, section, "a control the capability MSR allows only at 0 is 1", field, value);
    }
    if (value & ~covered & ~must_be_1) {
        return fail(w, section,
                    "a control is 1 that this checker does not cover (see *_COVERED in vmx/entry_check.c); "
                    "check its rules in the SDM by hand",
                    field, value);
    }
    return false;
}

// SDM Vol. 3C, "VM-Execution Control Fields"
static bool check_eptp(walk_t *w) {
    uint64_t eptp = w->read(VMCS_EPT_POINTER);
    uint64_t cap = w->caps->ept_vpid_cap;
    uint64_t type = eptp & VMX_EPTP_MEM_TYPE_MASK;
    uint64_t levels = ((eptp & VMX_EPTP_WALK_LENGTH_MASK) >> VMX_EPTP_WALK_LENGTH_SHIFT) + 1;

    bool type_ok = (type == VMX_EPTP_MEM_TYPE_UC && (cap & VMX_EPT_MEM_TYPE_UC))
                   || (type == VMX_EPTP_MEM_TYPE_WB && (cap & VMX_EPT_MEM_TYPE_WB));
    if (!type_ok) {
        return fail(w, SEC_EXEC, "EPTP bits 2:0 must be a memory type IA32_VMX_EPT_VPID_CAP allows: UC (bit 8) or WB (bit 14)",
                    VMCS_EPT_POINTER, eptp);
    }
    bool walk_ok = (levels == 4 && (cap & VMX_EPT_WALK_LENGTH_4)) || (levels == 5 && (cap & VMX_EPT_WALK_LENGTH_5));
    if (!walk_ok) {
        return fail(w, SEC_EXEC, "EPTP bits 5:3 must hold a supported page-walk length minus 1: 3 for four levels, 4 for five",
                    VMCS_EPT_POINTER, eptp);
    }
    if ((eptp & VMX_EPTP_ACCESSED_DIRTY) && !(cap & VMX_EPT_ACCESSED_DIRTY)) {
        return fail(w, SEC_EXEC, "EPTP bit 6 enables EPT accessed and dirty flags, which IA32_VMX_EPT_VPID_CAP bit 21 says the CPU lacks",
                    VMCS_EPT_POINTER, eptp);
    }
    if (eptp & VMX_EPTP_RESERVED_LOW_MASK) {
        return fail(w, SEC_EXEC, "EPTP bits 11:7 are reserved and must be 0", VMCS_EPT_POINTER, eptp);
    }
    if (!fits_phys(w, eptp)) {
        return fail(w, SEC_EXEC, "the EPT PML4 address in the EPTP must be within the physical-address width",
                    VMCS_EPT_POINTER, eptp);
    }
    return false;
}

// SDM Vol. 3C, "VM-Execution Control Fields"
static bool check_apic_controls(walk_t *w) {
    if (w->proc & VMX_PROC_TPR_SHADOW) {
        uint64_t addr = w->read(VMCS_VIRTUAL_APIC_ADDR);
        if (!page_aligned_phys(w, addr)) {
            return fail(w, SEC_EXEC, "with \"use TPR shadow\", the virtual-APIC address must be 4 KiB aligned and within the physical-address width",
                        VMCS_VIRTUAL_APIC_ADDR, addr);
        }
        uint32_t threshold = read32(w, VMCS_TPR_THRESHOLD);
        if (!(w->proc2 & VMX_PROC2_VIRTUAL_INTERRUPT_DELIVERY) && (threshold & VMX_TPR_THRESHOLD_RESERVED_MASK)) {
            return fail(w, SEC_EXEC, "with \"use TPR shadow\" and no \"virtual-interrupt delivery\", TPR threshold bits 31:4 must be 0",
                        VMCS_TPR_THRESHOLD, threshold);
        }
    } else if (w->proc2 & (VMX_PROC2_VIRTUALIZE_X2APIC | VMX_PROC2_APIC_REGISTER_VIRT
                           | VMX_PROC2_VIRTUAL_INTERRUPT_DELIVERY)) {
        return fail(w, SEC_EXEC, "\"virtualize x2APIC mode\", \"APIC-register virtualization\" and \"virtual-interrupt delivery\" need \"use TPR shadow\"",
                    VMCS_PROC_CONTROLS2, w->proc2);
    }
    if (w->proc2 & VMX_PROC2_VIRTUALIZE_APIC_ACCESSES) {
        if (w->proc2 & VMX_PROC2_VIRTUALIZE_X2APIC) {
            return fail(w, SEC_EXEC, "\"virtualize x2APIC mode\" and \"virtualize APIC accesses\" exclude each other",
                        VMCS_PROC_CONTROLS2, w->proc2);
        }
        uint64_t addr = w->read(VMCS_APIC_ACCESS_ADDR);
        if (!page_aligned_phys(w, addr)) {
            return fail(w, SEC_EXEC, "with \"virtualize APIC accesses\", the APIC-access address must be 4 KiB aligned and within the physical-address width",
                        VMCS_APIC_ACCESS_ADDR, addr);
        }
    }
    if ((w->proc2 & VMX_PROC2_VIRTUAL_INTERRUPT_DELIVERY) && !(w->pin & VMX_PIN_EXTERNAL_INTERRUPT_EXITING)) {
        return fail(w, SEC_EXEC, "\"virtual-interrupt delivery\" needs \"external-interrupt exiting\"", VMCS_PIN_CONTROLS, w->pin);
    }
    if (!(w->pin & VMX_PIN_POSTED_INTERRUPTS)) {
        return false;
    }
    if (!(w->proc2 & VMX_PROC2_VIRTUAL_INTERRUPT_DELIVERY)) {
        return fail(w, SEC_EXEC, "\"process posted interrupts\" needs \"virtual-interrupt delivery\"", VMCS_PIN_CONTROLS, w->pin);
    }
    uint64_t vector = w->read(VMCS_POSTED_INTR_VECTOR);
    if (vector > UINT8_MAX) {
        return fail(w, SEC_EXEC, "the posted-interrupt notification vector must be at most 255", VMCS_POSTED_INTR_VECTOR, vector);
    }
    uint64_t descriptor = w->read(VMCS_POSTED_INTR_DESC);
    if ((descriptor & VMX_POSTED_INTR_DESC_ALIGN_MASK) || !fits_phys(w, descriptor)) {
        return fail(w, SEC_EXEC, "the posted-interrupt descriptor must be 64-byte aligned and within the physical-address width",
                    VMCS_POSTED_INTR_DESC, descriptor);
    }
    return false;
}

// SDM Vol. 3C, "VM-Execution Control Fields"
static bool check_execution_controls(walk_t *w) {
    const vmx_caps_t *caps = w->caps;

    w->pin = read32(w, VMCS_PIN_CONTROLS);
    if (check_control_word(w, SEC_EXEC, VMCS_PIN_CONTROLS, w->pin,
                           caps->pinbased.must_be_1, caps->pinbased.may_be_1, PIN_COVERED)) {
        return true;
    }
    w->proc = read32(w, VMCS_PROC_CONTROLS);
    if (check_control_word(w, SEC_EXEC, VMCS_PROC_CONTROLS, w->proc,
                           caps->procbased.must_be_1, caps->procbased.may_be_1, PROC_COVERED)) {
        return true;
    }
    // Without its activating control, a later word acts as all zeros, and its
    // field may not exist.
    if (w->proc & VMX_PROC_SECONDARY_CONTROLS) {
        w->proc2 = read32(w, VMCS_PROC_CONTROLS2);
        if (check_control_word(w, SEC_EXEC, VMCS_PROC_CONTROLS2, w->proc2,
                               caps->procbased2.must_be_1, caps->procbased2.may_be_1, PROC2_COVERED)) {
            return true;
        }
    }
    if (w->proc & VMX_PROC_TERTIARY_CONTROLS) {
        w->proc3 = w->read(VMCS_PROC_CONTROLS3);
        if (check_control_word(w, SEC_EXEC, VMCS_PROC_CONTROLS3, w->proc3, 0, caps->procbased3, PROC3_COVERED)) {
            return true;
        }
    }

    uint32_t cr3_targets = read32(w, VMCS_CR3_TARGET_COUNT);
    if (cr3_targets > ((caps->misc >> VMX_MISC_CR3_TARGETS_SHIFT) & VMX_MISC_CR3_TARGETS_MASK)) {
        return fail(w, SEC_EXEC, "the CR3-target count is above what IA32_VMX_MISC bits 24:16 allow",
                    VMCS_CR3_TARGET_COUNT, cr3_targets);
    }
    if (w->proc & VMX_PROC_IO_BITMAPS) {
        static const uint32_t bitmaps[] = {VMCS_IO_BITMAP_A, VMCS_IO_BITMAP_B};
        for (unsigned i = 0; i < sizeof bitmaps / sizeof bitmaps[0]; i++) {
            uint64_t addr = w->read(bitmaps[i]);
            if (!page_aligned_phys(w, addr)) {
                return fail(w, SEC_EXEC, "with \"use I/O bitmaps\", each I/O-bitmap address must be 4 KiB aligned and within the physical-address width",
                            bitmaps[i], addr);
            }
        }
    }
    if (w->proc & VMX_PROC_MSR_BITMAPS) {
        uint64_t addr = w->read(VMCS_MSR_BITMAP);
        if (!page_aligned_phys(w, addr)) {
            return fail(w, SEC_EXEC, "with \"use MSR bitmaps\", the MSR-bitmap address must be 4 KiB aligned and within the physical-address width",
                        VMCS_MSR_BITMAP, addr);
        }
    }
    if ((w->pin & VMX_PIN_VIRTUAL_NMIS) && !(w->pin & VMX_PIN_NMI_EXITING)) {
        return fail(w, SEC_EXEC, "\"virtual NMIs\" needs \"NMI exiting\"", VMCS_PIN_CONTROLS, w->pin);
    }
    if ((w->proc & VMX_PROC_NMI_WINDOW_EXITING) && !(w->pin & VMX_PIN_VIRTUAL_NMIS)) {
        return fail(w, SEC_EXEC, "\"NMI-window exiting\" needs \"virtual NMIs\"", VMCS_PROC_CONTROLS, w->proc);
    }
    if (check_apic_controls(w)) {
        return true;
    }
    if (w->proc2 & VMX_PROC2_VPID) {
        uint64_t vpid = w->read(VMCS_VPID);
        if (vpid == 0) {
            return fail(w, SEC_EXEC, "with \"enable VPID\", the VPID must not be 0, which VMX root operation uses",
                        VMCS_VPID, vpid);
        }
    }
    if ((w->proc2 & VMX_PROC2_EPT) && check_eptp(w)) {
        return true;
    }
    if ((w->proc2 & (VMX_PROC2_UNRESTRICTED_GUEST | VMX_PROC2_MODE_BASED_EPT_EXECUTE)) && !(w->proc2 & VMX_PROC2_EPT)) {
        return fail(w, SEC_EXEC, "\"unrestricted guest\" and \"mode-based execute control for EPT\" need \"enable EPT\"",
                    VMCS_PROC_CONTROLS2, w->proc2);
    }
    return false;
}

// 16-byte aligned, with the first and last byte within the physical-address
// width. SDM Vol. 3C, "VM-Exit Control Fields" and "VM-Entry Control Fields"
static bool check_msr_area(walk_t *w, const char *section, uint32_t count_field, uint32_t addr_field) {
    uint32_t count = read32(w, count_field);
    if (count == 0) {
        return false;
    }
    uint64_t addr = w->read(addr_field);
    if ((addr & VMX_MSR_AREA_ALIGN_MASK) || !fits_phys(w, addr)) {
        return fail(w, section, "an MSR-load or MSR-store area address must be 16-byte aligned and within the physical-address width",
                    addr_field, addr);
    }
    if (!fits_phys(w, addr + (uint64_t)count * VMX_MSR_ENTRY_SIZE - 1)) {
        return fail(w, section, "an MSR-load or MSR-store area must end within the physical-address width",
                    count_field, count);
    }
    return false;
}

// SDM Vol. 3C, "VM-Exit Control Fields"
static bool check_exit_controls(walk_t *w) {
    w->exit = read32(w, VMCS_EXIT_CONTROLS);
    if (check_control_word(w, SEC_EXIT, VMCS_EXIT_CONTROLS, w->exit,
                           w->caps->exit.must_be_1, w->caps->exit.may_be_1, EXIT_COVERED)) {
        return true;
    }
    if ((w->exit & VMX_EXIT_SAVE_PREEMPTION_TIMER) && !(w->pin & VMX_PIN_PREEMPTION_TIMER)) {
        return fail(w, SEC_EXIT, "\"save VMX-preemption timer value\" needs \"activate VMX-preemption timer\"",
                    VMCS_EXIT_CONTROLS, w->exit);
    }
    if ((w->pin & VMX_PIN_POSTED_INTERRUPTS) && !(w->exit & VMX_EXIT_ACK_INTERRUPT_ON_EXIT)) {
        return fail(w, SEC_EXEC, "\"process posted interrupts\" needs \"acknowledge interrupt on exit\"",
                    VMCS_EXIT_CONTROLS, w->exit);
    }
    return check_msr_area(w, SEC_EXIT, VMCS_EXIT_MSR_STORE_COUNT, VMCS_EXIT_MSR_STORE_ADDR)
           || check_msr_area(w, SEC_EXIT, VMCS_EXIT_MSR_LOAD_COUNT, VMCS_EXIT_MSR_LOAD_ADDR);
}

// SDM Vol. 3C, "VM-Entry Control Fields"
static bool check_event_injection(walk_t *w) {
    uint32_t info = read32(w, VMCS_ENTRY_INTR_INFO);
    if (!event_valid(info)) {
        return false;
    }
    uint32_t type = event_type(info);
    uint32_t vector = info & VMX_INTR_INFO_VECTOR_MASK;
    uint64_t basic = w->caps->basic;
    bool mtf_supported = vmx_ctl_may_be_1(w->caps->procbased, VMX_PROC_MONITOR_TRAP_FLAG);

    if (type == VMX_INTR_TYPE_RESERVED || (type == VMX_INTR_TYPE_OTHER && !mtf_supported)) {
        return fail(w, SEC_ENTRY, "the injected event type (bits 10:8) is reserved: 1 always, 7 without monitor trap flag",
                    VMCS_ENTRY_INTR_INFO, info);
    }
    if (type == VMX_INTR_TYPE_NMI && vector != VECTOR_NMI) {
        return fail(w, SEC_ENTRY, "an injected NMI must have vector 2", VMCS_ENTRY_INTR_INFO, info);
    }
    if (type == VMX_INTR_TYPE_HW_EXCEPTION && vector >= EXCEPTION_VECTORS) {
        return fail(w, SEC_ENTRY, "an injected hardware exception must have a vector of at most 31", VMCS_ENTRY_INTR_INFO, info);
    }
    if (type == VMX_INTR_TYPE_OTHER && vector != 0) {
        return fail(w, SEC_ENTRY, "an injected \"other event\" must have vector 0, a pending MTF VM exit",
                    VMCS_ENTRY_INTR_INFO, info);
    }

    // Unrestricted guest is the only way into real mode, where no exception
    // pushes an error code.
    bool deliver = (info & VMX_INTR_INFO_ERROR_CODE) != 0;
    bool protected_mode = !(w->proc2 & VMX_PROC2_UNRESTRICTED_GUEST) || (w->read(VMCS_GUEST_CR0) & CR0_PE);
    if (deliver && (type != VMX_INTR_TYPE_HW_EXCEPTION || !protected_mode)) {
        return fail(w, SEC_ENTRY, "only a hardware exception injected into protected mode may deliver an error code (bit 11)",
                    VMCS_ENTRY_INTR_INFO, info);
    }
    if (type == VMX_INTR_TYPE_HW_EXCEPTION && protected_mode && !(basic & VMX_BASIC_NO_ERROR_CODE_CHECK)
        && deliver != (((ERROR_CODE_VECTORS >> vector) & 1) != 0)) {
        return fail(w, SEC_ENTRY, "bit 11 must deliver an error code exactly for #DF, #TS, #NP, #SS, #GP, #PF and #AC on this CPU (IA32_VMX_BASIC bit 56 is 0)",
                    VMCS_ENTRY_INTR_INFO, info);
    }
    if ((info & VMX_INTR_INFO_NESTED_EXCEPTION)
        && (type != VMX_INTR_TYPE_HW_EXCEPTION || !(basic & VMX_BASIC_NESTED_EXCEPTION))) {
        return fail(w, SEC_ENTRY, "the nested-exception bit (13) needs a hardware exception and IA32_VMX_BASIC bit 58",
                    VMCS_ENTRY_INTR_INFO, info);
    }
    if (info & VMX_INTR_INFO_RESERVED_MASK) {
        return fail(w, SEC_ENTRY, "VM-entry interruption-information bits 30:14 and 12 are reserved and must be 0",
                    VMCS_ENTRY_INTR_INFO, info);
    }
    if (deliver) {
        uint32_t error = read32(w, VMCS_ENTRY_EXCEPTION_ERROR);
        if (error & VMX_INTR_ERROR_CODE_RESERVED) {
            return fail(w, SEC_ENTRY, "an injected error code must fit in bits 15:0", VMCS_ENTRY_EXCEPTION_ERROR, error);
        }
    }
    if (type == VMX_INTR_TYPE_SW_INTERRUPT || type == VMX_INTR_TYPE_PRIV_SW_EXCEPTION || type == VMX_INTR_TYPE_SW_EXCEPTION) {
        uint32_t length = read32(w, VMCS_ENTRY_INSTR_LENGTH);
        if (length > X86_MAX_INSTRUCTION_LENGTH || (length == 0 && !(w->caps->misc & VMX_MISC_ZERO_LENGTH_INJECTION))) {
            return fail(w, SEC_ENTRY, "an injected software event needs an instruction length of 1 to 15 (0 only with IA32_VMX_MISC bit 30)",
                        VMCS_ENTRY_INSTR_LENGTH, length);
        }
    }
    return false;
}

// SDM Vol. 3C, "VM-Entry Control Fields"
static bool check_entry_controls(walk_t *w) {
    w->entry = read32(w, VMCS_ENTRY_CONTROLS);
    if (check_control_word(w, SEC_ENTRY, VMCS_ENTRY_CONTROLS, w->entry,
                           w->caps->entry.must_be_1, w->caps->entry.may_be_1, ENTRY_COVERED)) {
        return true;
    }
    if (check_event_injection(w) || check_msr_area(w, SEC_ENTRY, VMCS_ENTRY_MSR_LOAD_COUNT, VMCS_ENTRY_MSR_LOAD_ADDR)) {
        return true;
    }
    if (w->entry & (VMX_ENTRY_TO_SMM | VMX_ENTRY_DEACTIVATE_DUAL_MONITOR)) {
        return fail(w, SEC_ENTRY, "\"entry to SMM\" and \"deactivate dual-monitor treatment\" must be 0 outside SMM, where this VMM runs",
                    VMCS_ENTRY_CONTROLS, w->entry);
    }
    return false;
}

// SDM Vol. 3C, "Checks on Host Control Registers, MSRs, and SSP"
static bool check_host_registers(walk_t *w) {
    const vmx_caps_t *caps = w->caps;

    // VM exit leaves CR0.NW and CD alone, so VM entry doesn't check them.
    uint64_t cr0 = w->read(VMCS_HOST_CR0);
    if (!cr_fixed_ok(cr0, caps->cr0_fixed0, caps->cr0_fixed1, CR0_NW | CR0_CD)) {
        return fail(w, SEC_HOST_CR, "host CR0 must set every bit IA32_VMX_CR0_FIXED0 sets and none IA32_VMX_CR0_FIXED1 clears",
                    VMCS_HOST_CR0, cr0);
    }
    uint64_t cr4 = w->read(VMCS_HOST_CR4);
    if (!cr_fixed_ok(cr4, caps->cr4_fixed0, caps->cr4_fixed1, 0)) {
        return fail(w, SEC_HOST_CR, "host CR4 must set every bit IA32_VMX_CR4_FIXED0 sets and none IA32_VMX_CR4_FIXED1 clears",
                    VMCS_HOST_CR4, cr4);
    }
    if ((cr4 & CR4_CET) && !(cr0 & CR0_WP)) {
        return fail(w, SEC_HOST_CR, "host CR4.CET needs host CR0.WP", VMCS_HOST_CR4, cr4);
    }
    uint64_t cr3 = w->read(VMCS_HOST_CR3);
    if (!fits_phys(w, cr3)) {
        return fail(w, SEC_HOST_CR, "host CR3 must be within the physical-address width (bit 63 included)", VMCS_HOST_CR3, cr3);
    }
    static const uint32_t sysenter[] = {VMCS_HOST_SYSENTER_ESP, VMCS_HOST_SYSENTER_EIP};
    for (unsigned i = 0; i < sizeof sysenter / sizeof sysenter[0]; i++) {
        uint64_t addr = w->read(sysenter[i]);
        if (!canonical(addr)) {
            return fail(w, SEC_HOST_CR, "host IA32_SYSENTER_ESP and IA32_SYSENTER_EIP must be canonical", sysenter[i], addr);
        }
    }
    if (w->exit & VMX_EXIT_LOAD_PAT) {
        uint64_t pat = w->read(VMCS_HOST_PAT);
        if (!pat_valid(pat)) {
            return fail(w, SEC_HOST_CR, "with \"load IA32_PAT\", every host PAT byte must be 0, 1, 4, 5, 6 or 7", VMCS_HOST_PAT, pat);
        }
    }
    if (w->exit & VMX_EXIT_LOAD_EFER) {
        uint64_t efer = w->read(VMCS_HOST_EFER);
        bool host_64 = (w->exit & VMX_EXIT_HOST_ADDRESS_SPACE_SIZE) != 0;
        if (efer & IA32_EFER_RESERVED_MASK) {
            return fail(w, SEC_HOST_CR, "with \"load IA32_EFER\", host EFER must leave its reserved bits 0", VMCS_HOST_EFER, efer);
        }
        if (((efer & IA32_EFER_LMA) != 0) != host_64 || ((efer & IA32_EFER_LME) != 0) != host_64) {
            return fail(w, SEC_HOST_CR, "with \"load IA32_EFER\", host EFER.LMA and LME must each equal \"host address-space size\"",
                        VMCS_HOST_EFER, efer);
        }
    }
    return false;
}

// SDM Vol. 3C, "Checks on Host Segment and Descriptor-Table Registers"
static bool check_host_segments(walk_t *w) {
    static const uint32_t selectors[] = {
        VMCS_HOST_ES_SEL, VMCS_HOST_CS_SEL, VMCS_HOST_SS_SEL, VMCS_HOST_DS_SEL,
        VMCS_HOST_FS_SEL, VMCS_HOST_GS_SEL, VMCS_HOST_TR_SEL,
    };
    for (unsigned i = 0; i < sizeof selectors / sizeof selectors[0]; i++) {
        uint32_t sel = read32(w, selectors[i]);
        if (sel & (SELECTOR_RPL_MASK | SELECTOR_TI)) {
            return fail(w, SEC_HOST_SEG, "host selectors must have RPL (bits 1:0) and TI (bit 2) at 0", selectors[i], sel);
        }
    }
    if (read32(w, VMCS_HOST_CS_SEL) == 0) {
        return fail(w, SEC_HOST_SEG, "the host CS selector must not be 0", VMCS_HOST_CS_SEL, 0);
    }
    if (read32(w, VMCS_HOST_TR_SEL) == 0) {
        return fail(w, SEC_HOST_SEG, "the host TR selector must not be 0", VMCS_HOST_TR_SEL, 0);
    }
    if (read32(w, VMCS_HOST_SS_SEL) == 0 && !(w->exit & VMX_EXIT_HOST_ADDRESS_SPACE_SIZE)) {
        return fail(w, SEC_HOST_SEG, "the host SS selector may be 0 only for a 64-bit host", VMCS_HOST_SS_SEL, 0);
    }
    static const uint32_t bases[] = {
        VMCS_HOST_FS_BASE, VMCS_HOST_GS_BASE, VMCS_HOST_GDTR_BASE, VMCS_HOST_IDTR_BASE, VMCS_HOST_TR_BASE,
    };
    for (unsigned i = 0; i < sizeof bases / sizeof bases[0]; i++) {
        uint64_t base = w->read(bases[i]);
        if (!canonical(base)) {
            return fail(w, SEC_HOST_SEG, "host FS, GS, GDTR, IDTR and TR bases must be canonical", bases[i], base);
        }
    }
    return false;
}

// The VMM runs in IA-32e mode, so the rules for a 32-bit host never apply.
// SDM Vol. 3C, "Checks Related to Address-Space Size"
static bool check_address_space_size(walk_t *w) {
    if (!(w->exit & VMX_EXIT_HOST_ADDRESS_SPACE_SIZE)) {
        return fail(w, SEC_HOST_SIZE, "\"host address-space size\" must be 1, since the VMM runs in IA-32e mode",
                    VMCS_EXIT_CONTROLS, w->exit);
    }
    uint64_t cr4 = w->read(VMCS_HOST_CR4);
    if (!(cr4 & CR4_PAE)) {
        return fail(w, SEC_HOST_SIZE, "a 64-bit host needs host CR4.PAE", VMCS_HOST_CR4, cr4);
    }
    uint64_t rip = w->read(VMCS_HOST_RIP);
    if (!canonical(rip)) {
        return fail(w, SEC_HOST_SIZE, "a 64-bit host needs a canonical host RIP", VMCS_HOST_RIP, rip);
    }
    return false;
}

// SDM Vol. 3C, "Checks on Guest Control Registers, Debug Registers, and MSRs"
static bool check_guest_registers(walk_t *w) {
    const vmx_caps_t *caps = w->caps;
    bool ia32e = (w->entry & VMX_ENTRY_IA32E_MODE_GUEST) != 0;

    // Unrestricted guest lets PE and PG be 0. VM entry leaves NW and CD alone.
    uint64_t cr0_exempt = CR0_NW | CR0_CD;
    if (w->proc2 & VMX_PROC2_UNRESTRICTED_GUEST) {
        cr0_exempt |= CR0_PE | CR0_PG;
    }
    uint64_t cr0 = w->read(VMCS_GUEST_CR0);
    if (!cr_fixed_ok(cr0, caps->cr0_fixed0, caps->cr0_fixed1, cr0_exempt)) {
        return fail(w, SEC_GUEST_CR, "guest CR0 must set every bit IA32_VMX_CR0_FIXED0 sets and none IA32_VMX_CR0_FIXED1 clears (PE and PG exempt under unrestricted guest)",
                    VMCS_GUEST_CR0, cr0);
    }
    if ((cr0 & CR0_PG) && !(cr0 & CR0_PE)) {
        return fail(w, SEC_GUEST_CR, "guest CR0.PG needs guest CR0.PE", VMCS_GUEST_CR0, cr0);
    }
    uint64_t cr4 = w->read(VMCS_GUEST_CR4);
    if (!cr_fixed_ok(cr4, caps->cr4_fixed0, caps->cr4_fixed1, 0)) {
        return fail(w, SEC_GUEST_CR, "guest CR4 must set every bit IA32_VMX_CR4_FIXED0 sets and none IA32_VMX_CR4_FIXED1 clears",
                    VMCS_GUEST_CR4, cr4);
    }
    if ((cr4 & CR4_CET) && !(cr0 & CR0_WP)) {
        return fail(w, SEC_GUEST_CR, "guest CR4.CET needs guest CR0.WP", VMCS_GUEST_CR4, cr4);
    }
    if (w->entry & VMX_ENTRY_LOAD_DEBUG_CONTROLS) {
        uint64_t debugctl = w->read(VMCS_GUEST_DEBUGCTL);
        if (debugctl & IA32_DEBUGCTL_RESERVED_MASK) {
            return fail(w, SEC_GUEST_CR, "with \"load debug controls\", guest IA32_DEBUGCTL must leave its reserved bits (63:16, 5:3) 0",
                        VMCS_GUEST_DEBUGCTL, debugctl);
        }
    }
    if (ia32e && !(cr0 & CR0_PG)) {
        return fail(w, SEC_GUEST_CR, "\"IA-32e mode guest\" needs guest CR0.PG", VMCS_GUEST_CR0, cr0);
    }
    if (ia32e && !(cr4 & CR4_PAE)) {
        return fail(w, SEC_GUEST_CR, "\"IA-32e mode guest\" needs guest CR4.PAE", VMCS_GUEST_CR4, cr4);
    }
    if (!ia32e && (cr4 & CR4_PCIDE)) {
        return fail(w, SEC_GUEST_CR, "guest CR4.PCIDE needs \"IA-32e mode guest\"", VMCS_GUEST_CR4, cr4);
    }
    uint64_t cr3 = w->read(VMCS_GUEST_CR3);
    if (!fits_phys(w, cr3)) {
        return fail(w, SEC_GUEST_CR, "guest CR3 must be within the physical-address width", VMCS_GUEST_CR3, cr3);
    }
    if (w->entry & VMX_ENTRY_LOAD_DEBUG_CONTROLS) {
        uint64_t dr7 = w->read(VMCS_GUEST_DR7);
        if (dr7 & DR7_RESERVED_HIGH) {
            return fail(w, SEC_GUEST_CR, "with \"load debug controls\", guest DR7 bits 63:32 must be 0", VMCS_GUEST_DR7, dr7);
        }
    }
    static const uint32_t sysenter[] = {VMCS_GUEST_SYSENTER_ESP, VMCS_GUEST_SYSENTER_EIP};
    for (unsigned i = 0; i < sizeof sysenter / sizeof sysenter[0]; i++) {
        uint64_t addr = w->read(sysenter[i]);
        if (!canonical(addr)) {
            return fail(w, SEC_GUEST_CR, "guest IA32_SYSENTER_ESP and IA32_SYSENTER_EIP must be canonical", sysenter[i], addr);
        }
    }
    if (w->entry & VMX_ENTRY_LOAD_PAT) {
        uint64_t pat = w->read(VMCS_GUEST_PAT);
        if (!pat_valid(pat)) {
            return fail(w, SEC_GUEST_CR, "with \"load IA32_PAT\", every guest PAT byte must be 0, 1, 4, 5, 6 or 7",
                        VMCS_GUEST_PAT, pat);
        }
    }
    if (w->entry & VMX_ENTRY_LOAD_EFER) {
        uint64_t efer = w->read(VMCS_GUEST_EFER);
        bool lma = (efer & IA32_EFER_LMA) != 0;
        if (efer & IA32_EFER_RESERVED_MASK) {
            return fail(w, SEC_GUEST_CR, "with \"load IA32_EFER\", guest EFER must leave its reserved bits 0", VMCS_GUEST_EFER, efer);
        }
        if (lma != ia32e) {
            return fail(w, SEC_GUEST_CR, "with \"load IA32_EFER\", guest EFER.LMA must equal \"IA-32e mode guest\"",
                        VMCS_GUEST_EFER, efer);
        }
        if ((cr0 & CR0_PG) && lma != ((efer & IA32_EFER_LME) != 0)) {
            return fail(w, SEC_GUEST_CR, "with \"load IA32_EFER\" and guest CR0.PG, guest EFER.LMA must equal EFER.LME",
                        VMCS_GUEST_EFER, efer);
        }
    }
    if (w->entry & VMX_ENTRY_LOAD_CET_STATE) {
        uint64_t s_cet = w->read(VMCS_GUEST_S_CET);
        if ((s_cet & IA32_S_CET_RESERVED_MASK) || !canonical(s_cet)
            || (s_cet & (IA32_S_CET_SUPPRESS | IA32_S_CET_TRACKER)) == (IA32_S_CET_SUPPRESS | IA32_S_CET_TRACKER)) {
            return fail(w, SEC_GUEST_CR, "with \"load CET state\", guest IA32_S_CET must be canonical, leave bits 9:6 0 and not set both SUPPRESS and TRACKER",
                        VMCS_GUEST_S_CET, s_cet);
        }
        uint64_t table = w->read(VMCS_GUEST_SSP_TABLE);
        if (!canonical(table)) {
            return fail(w, SEC_GUEST_CR, "with \"load CET state\", guest IA32_INTERRUPT_SSP_TABLE_ADDR must be canonical",
                        VMCS_GUEST_SSP_TABLE, table);
        }
    }
    return false;
}

// A guest segment register, and the fields that hold it.
typedef struct {
    uint32_t sel_field;
    uint32_t base_field;
    uint32_t limit_field;
    uint32_t ar_field;
} seg_fields_t;

typedef struct {
    const seg_fields_t *f;
    uint32_t            sel;
    uint64_t            base;
    uint32_t            limit;
    uint32_t            ar;
} seg_t;

enum { SEG_CS, SEG_SS, SEG_DS, SEG_ES, SEG_FS, SEG_GS, SEG_TR, SEG_LDTR, SEG_COUNT };

static const seg_fields_t guest_seg_fields[SEG_COUNT] = {
    [SEG_CS]   = {VMCS_GUEST_CS_SEL,   VMCS_GUEST_CS_BASE,   VMCS_GUEST_CS_LIMIT,   VMCS_GUEST_CS_AR},
    [SEG_SS]   = {VMCS_GUEST_SS_SEL,   VMCS_GUEST_SS_BASE,   VMCS_GUEST_SS_LIMIT,   VMCS_GUEST_SS_AR},
    [SEG_DS]   = {VMCS_GUEST_DS_SEL,   VMCS_GUEST_DS_BASE,   VMCS_GUEST_DS_LIMIT,   VMCS_GUEST_DS_AR},
    [SEG_ES]   = {VMCS_GUEST_ES_SEL,   VMCS_GUEST_ES_BASE,   VMCS_GUEST_ES_LIMIT,   VMCS_GUEST_ES_AR},
    [SEG_FS]   = {VMCS_GUEST_FS_SEL,   VMCS_GUEST_FS_BASE,   VMCS_GUEST_FS_LIMIT,   VMCS_GUEST_FS_AR},
    [SEG_GS]   = {VMCS_GUEST_GS_SEL,   VMCS_GUEST_GS_BASE,   VMCS_GUEST_GS_LIMIT,   VMCS_GUEST_GS_AR},
    [SEG_TR]   = {VMCS_GUEST_TR_SEL,   VMCS_GUEST_TR_BASE,   VMCS_GUEST_TR_LIMIT,   VMCS_GUEST_TR_AR},
    [SEG_LDTR] = {VMCS_GUEST_LDTR_SEL, VMCS_GUEST_LDTR_BASE, VMCS_GUEST_LDTR_LIMIT, VMCS_GUEST_LDTR_AR},
};

static bool seg_usable(const seg_t *s) {
    return (s->ar & VMX_AR_UNUSABLE) == 0;
}

static uint32_t seg_type(const seg_t *s) {
    return s->ar & VMX_AR_TYPE_MASK;
}

static uint32_t seg_dpl(const seg_t *s) {
    return (s->ar & VMX_AR_DPL_MASK) >> VMX_AR_DPL_SHIFT;
}

static uint32_t seg_rpl(const seg_t *s) {
    return s->sel & SELECTOR_RPL_MASK;
}

static bool type_is(const seg_t *s, uint32_t bits) {
    return (seg_type(s) & bits) == bits;
}

// Type 9, 11, 13 or 15.
static bool type_accessed_code(const seg_t *s) {
    return type_is(s, VMX_AR_TYPE_CODE | VMX_AR_TYPE_ACCESSED);
}

// Type 3, expand-up.
static bool type_rw_accessed_data(const seg_t *s) {
    return seg_type(s) == (VMX_AR_TYPE_WRITABLE | VMX_AR_TYPE_ACCESSED);
}

// Bits 11:0 all 1 unless G is 0, and bits 31:20 all 0 unless G is 1.
static bool limit_matches_g(const seg_t *s) {
    bool g = (s->ar & VMX_AR_G) != 0;
    if ((s->limit & SEGMENT_LIMIT_PAGE_BITS) != SEGMENT_LIMIT_PAGE_BITS && g) {
        return false;
    }
    return (s->limit & SEGMENT_LIMIT_HIGH_BITS) == 0 || g;
}

// The rules every usable segment register shares, and CS always.
static bool check_common_ar(walk_t *w, const seg_t *s, bool system, const char *s_check) {
    if (((s->ar & VMX_AR_S) == 0) != system) {
        return fail(w, SEC_GUEST_SEG, s_check, s->f->ar_field, s->ar);
    }
    if (!(s->ar & VMX_AR_P)) {
        return fail(w, SEC_GUEST_SEG, "a guest segment register in use must be present (access rights bit 7)",
                    s->f->ar_field, s->ar);
    }
    if (s->ar & VMX_AR_RESERVED_MASK) {
        return fail(w, SEC_GUEST_SEG, "guest access-rights bits 11:8 and 31:17 are reserved and must be 0",
                    s->f->ar_field, s->ar);
    }
    if (!limit_matches_g(s)) {
        return fail(w, SEC_GUEST_SEG, "a guest segment's G bit must match its limit: G 0 if limit bits 11:0 are not all 1, G 1 if bits 31:20 are not all 0",
                    s->f->limit_field, s->limit);
    }
    return false;
}

static bool check_v8086_segment(walk_t *w, const seg_t *s) {
    if (s->base != (uint64_t)s->sel << REAL_MODE_BASE_SHIFT) {
        return fail(w, SEC_GUEST_SEG, "in virtual-8086 mode, each segment base must be its selector times 16",
                    s->f->base_field, s->base);
    }
    if (s->limit != V8086_SEGMENT_LIMIT) {
        return fail(w, SEC_GUEST_SEG, "in virtual-8086 mode, each segment limit must be 0xFFFF", s->f->limit_field, s->limit);
    }
    if (s->ar != VMX_AR_V8086) {
        return fail(w, SEC_GUEST_SEG, "in virtual-8086 mode, each segment's access rights must be 0xF3", s->f->ar_field, s->ar);
    }
    return false;
}

// Outside virtual-8086 mode.
static bool check_code_data_segments(walk_t *w, const seg_t segs[SEG_COUNT], uint64_t cr0) {
    bool ug = (w->proc2 & VMX_PROC2_UNRESTRICTED_GUEST) != 0;
    bool ia32e = (w->entry & VMX_ENTRY_IA32E_MODE_GUEST) != 0;
    const seg_t *cs = &segs[SEG_CS];
    const seg_t *ss = &segs[SEG_SS];

    if (!(type_accessed_code(cs) || (ug && type_rw_accessed_data(cs)))) {
        return fail(w, SEC_GUEST_SEG, "guest CS type must be 9, 11, 13 or 15 (accessed code), or 3 (read/write accessed data) under unrestricted guest",
                    cs->f->ar_field, cs->ar);
    }
    if (check_common_ar(w, cs, false, "guest CS must be a code or data segment (access rights bit 4, S, at 1)")) {
        return true;
    }
    if (type_rw_accessed_data(cs) && seg_dpl(cs) != 0) {
        return fail(w, SEC_GUEST_SEG, "a guest CS of type 3 must have DPL 0", cs->f->ar_field, cs->ar);
    }
    if (type_accessed_code(cs) && !type_is(cs, VMX_AR_TYPE_CONFORMING) && seg_dpl(cs) != seg_dpl(ss)) {
        return fail(w, SEC_GUEST_SEG, "a non-conforming guest CS must have the DPL of SS", cs->f->ar_field, cs->ar);
    }
    if (type_accessed_code(cs) && type_is(cs, VMX_AR_TYPE_CONFORMING) && seg_dpl(cs) > seg_dpl(ss)) {
        return fail(w, SEC_GUEST_SEG, "a conforming guest CS must have a DPL no greater than SS's", cs->f->ar_field, cs->ar);
    }
    if (ia32e && (cs->ar & VMX_AR_L) && (cs->ar & VMX_AR_DB)) {
        return fail(w, SEC_GUEST_SEG, "a 64-bit guest CS (L set, IA-32e mode guest) must have D/B 0", cs->f->ar_field, cs->ar);
    }

    if (seg_usable(ss)) {
        if (!type_is(ss, VMX_AR_TYPE_WRITABLE | VMX_AR_TYPE_ACCESSED) || type_is(ss, VMX_AR_TYPE_CODE)) {
            return fail(w, SEC_GUEST_SEG, "a usable guest SS must have type 3 or 7 (read/write accessed data)", ss->f->ar_field, ss->ar);
        }
        if (check_common_ar(w, ss, false, "a usable guest SS must be a code or data segment (S at 1)")) {
            return true;
        }
    }
    // These two hold for SS even when it's unusable.
    if (!ug && seg_dpl(ss) != seg_rpl(ss)) {
        return fail(w, SEC_GUEST_SEG, "guest SS DPL must equal its selector's RPL (unrestricted guest off)", ss->f->ar_field, ss->ar);
    }
    if ((type_rw_accessed_data(cs) || !(cr0 & CR0_PE)) && seg_dpl(ss) != 0) {
        return fail(w, SEC_GUEST_SEG, "guest SS DPL must be 0 in real mode or with a type 3 CS", ss->f->ar_field, ss->ar);
    }

    static const unsigned data_segs[] = {SEG_DS, SEG_ES, SEG_FS, SEG_GS};
    for (unsigned i = 0; i < sizeof data_segs / sizeof data_segs[0]; i++) {
        const seg_t *s = &segs[data_segs[i]];
        if (!seg_usable(s)) {
            continue;
        }
        if (!type_is(s, VMX_AR_TYPE_ACCESSED)) {
            return fail(w, SEC_GUEST_SEG, "a usable guest DS, ES, FS or GS must have the accessed bit (type bit 0) set",
                        s->f->ar_field, s->ar);
        }
        if (type_is(s, VMX_AR_TYPE_CODE) && !type_is(s, VMX_AR_TYPE_WRITABLE)) {
            return fail(w, SEC_GUEST_SEG, "a usable guest DS, ES, FS or GS holding a code segment must make it readable (type bit 1)",
                        s->f->ar_field, s->ar);
        }
        if (check_common_ar(w, s, false, "a usable guest DS, ES, FS or GS must be a code or data segment (S at 1)")) {
            return true;
        }
        // Data and non-conforming code: types 0 to 11.
        bool conforming_code = type_is(s, VMX_AR_TYPE_CODE | VMX_AR_TYPE_CONFORMING);
        if (!ug && !conforming_code && seg_dpl(s) < seg_rpl(s)) {
            return fail(w, SEC_GUEST_SEG, "a usable guest DS, ES, FS or GS must have a DPL no lower than its selector's RPL (unrestricted guest off)",
                        s->f->ar_field, s->ar);
        }
    }
    return false;
}

// SDM Vol. 3C, "Checks on Guest Segment Registers"
static bool check_guest_segments(walk_t *w) {
    bool ug = (w->proc2 & VMX_PROC2_UNRESTRICTED_GUEST) != 0;
    bool ia32e = (w->entry & VMX_ENTRY_IA32E_MODE_GUEST) != 0;
    bool v8086 = (w->read(VMCS_GUEST_RFLAGS) & RFLAGS_VM) != 0;
    uint64_t cr0 = w->read(VMCS_GUEST_CR0);

    seg_t segs[SEG_COUNT];
    for (unsigned i = 0; i < SEG_COUNT; i++) {
        const seg_fields_t *f = &guest_seg_fields[i];
        segs[i] = (seg_t){
            .f = f,
            .sel = read32(w, f->sel_field),
            .base = w->read(f->base_field),
            .limit = read32(w, f->limit_field),
            .ar = read32(w, f->ar_field),
        };
    }
    const seg_t *cs = &segs[SEG_CS];
    const seg_t *ss = &segs[SEG_SS];
    const seg_t *tr = &segs[SEG_TR];
    const seg_t *ldtr = &segs[SEG_LDTR];

    if (tr->sel & SELECTOR_TI) {
        return fail(w, SEC_GUEST_SEG, "the guest TR selector must have TI (bit 2) at 0", tr->f->sel_field, tr->sel);
    }
    if (seg_usable(ldtr) && (ldtr->sel & SELECTOR_TI)) {
        return fail(w, SEC_GUEST_SEG, "a usable guest LDTR selector must have TI (bit 2) at 0", ldtr->f->sel_field, ldtr->sel);
    }
    if (!v8086 && !ug && seg_rpl(ss) != seg_rpl(cs)) {
        return fail(w, SEC_GUEST_SEG, "guest SS RPL must equal CS RPL (unrestricted guest off)", ss->f->sel_field, ss->sel);
    }

    static const unsigned canonical_bases[] = {SEG_TR, SEG_FS, SEG_GS};
    for (unsigned i = 0; i < sizeof canonical_bases / sizeof canonical_bases[0]; i++) {
        const seg_t *s = &segs[canonical_bases[i]];
        if (!canonical(s->base)) {
            return fail(w, SEC_GUEST_SEG, "guest TR, FS and GS bases must be canonical", s->f->base_field, s->base);
        }
    }
    if (seg_usable(ldtr) && !canonical(ldtr->base)) {
        return fail(w, SEC_GUEST_SEG, "a usable guest LDTR base must be canonical", ldtr->f->base_field, ldtr->base);
    }
    static const unsigned low_bases[] = {SEG_CS, SEG_SS, SEG_DS, SEG_ES};
    for (unsigned i = 0; i < sizeof low_bases / sizeof low_bases[0]; i++) {
        const seg_t *s = &segs[low_bases[i]];
        if ((low_bases[i] == SEG_CS || seg_usable(s)) && (s->base >> 32) != 0) {
            return fail(w, SEC_GUEST_SEG, "guest CS, and SS, DS and ES when usable, need base bits 63:32 at 0",
                        s->f->base_field, s->base);
        }
    }

    if (v8086) {
        static const unsigned v8086_segs[] = {SEG_CS, SEG_SS, SEG_DS, SEG_ES, SEG_FS, SEG_GS};
        for (unsigned i = 0; i < sizeof v8086_segs / sizeof v8086_segs[0]; i++) {
            if (check_v8086_segment(w, &segs[v8086_segs[i]])) {
                return true;
            }
        }
    } else if (check_code_data_segments(w, segs, cr0)) {
        return true;
    }

    // Unusable comes first, as the root cause of the type and P failures that
    // would follow.
    if (!seg_usable(tr)) {
        return fail(w, SEC_GUEST_SEG, "guest TR must be usable (access rights bit 16 at 0)", tr->f->ar_field, tr->ar);
    }
    bool tr_type_ok = seg_type(tr) == VMX_AR_TYPE_TSS_BUSY || (!ia32e && seg_type(tr) == VMX_AR_TYPE_TSS16_BUSY);
    if (!tr_type_ok) {
        return fail(w, SEC_GUEST_SEG, "guest TR type must be 11 (busy 32- or 64-bit TSS), or 3 (busy 16-bit TSS) outside IA-32e mode",
                    tr->f->ar_field, tr->ar);
    }
    if (check_common_ar(w, tr, true, "guest TR must be a system segment (access rights bit 4, S, at 0)")) {
        return true;
    }

    if (seg_usable(ldtr)) {
        if (seg_type(ldtr) != VMX_AR_TYPE_LDT) {
            return fail(w, SEC_GUEST_SEG, "a usable guest LDTR must have type 2 (LDT)", ldtr->f->ar_field, ldtr->ar);
        }
        if (check_common_ar(w, ldtr, true, "a usable guest LDTR must be a system segment (S at 0)")) {
            return true;
        }
    }
    return false;
}

// SDM Vol. 3C, "Checks on Guest Descriptor-Table Registers"
static bool check_guest_descriptor_tables(walk_t *w) {
    static const uint32_t bases[] = {VMCS_GUEST_GDTR_BASE, VMCS_GUEST_IDTR_BASE};
    static const uint32_t limits[] = {VMCS_GUEST_GDTR_LIMIT, VMCS_GUEST_IDTR_LIMIT};
    for (unsigned i = 0; i < sizeof bases / sizeof bases[0]; i++) {
        uint64_t base = w->read(bases[i]);
        if (!canonical(base)) {
            return fail(w, SEC_GUEST_DT, "guest GDTR and IDTR bases must be canonical", bases[i], base);
        }
    }
    for (unsigned i = 0; i < sizeof limits / sizeof limits[0]; i++) {
        uint32_t limit = read32(w, limits[i]);
        if (limit > DESCRIPTOR_TABLE_LIMIT_MAX) {
            return fail(w, SEC_GUEST_DT, "guest GDTR and IDTR limits must fit in bits 15:0", limits[i], limit);
        }
    }
    return false;
}

// SDM Vol. 3C, "Checks on Guest RIP, RFLAGS, and SSP"
static bool check_guest_rip_rflags(walk_t *w) {
    bool ia32e = (w->entry & VMX_ENTRY_IA32E_MODE_GUEST) != 0;
    bool code_64 = ia32e && (read32(w, VMCS_GUEST_CS_AR) & VMX_AR_L);

    uint64_t rip = w->read(VMCS_GUEST_RIP);
    if (!code_64 && (rip >> 32) != 0) {
        return fail(w, SEC_GUEST_RIP, "guest RIP bits 63:32 must be 0 unless the guest enters 64-bit code (IA-32e mode guest, CS.L)",
                    VMCS_GUEST_RIP, rip);
    }
    if (code_64 && !high_bits_identical(rip)) {
        return fail(w, SEC_GUEST_RIP, "a 64-bit guest RIP must have bits 63:48 all equal", VMCS_GUEST_RIP, rip);
    }

    uint64_t rflags = w->read(VMCS_GUEST_RFLAGS);
    if (rflags & RFLAGS_RESERVED_MASK) {
        return fail(w, SEC_GUEST_RIP, "guest RFLAGS bits 63:22, 15, 5 and 3 are reserved and must be 0", VMCS_GUEST_RFLAGS, rflags);
    }
    if (!(rflags & RFLAGS_RESERVED_1)) {
        return fail(w, SEC_GUEST_RIP, "guest RFLAGS bit 1 must be 1", VMCS_GUEST_RFLAGS, rflags);
    }
    if ((rflags & RFLAGS_VM) && (ia32e || !(w->read(VMCS_GUEST_CR0) & CR0_PE))) {
        return fail(w, SEC_GUEST_RIP, "guest RFLAGS.VM must be 0 in IA-32e mode and in real mode", VMCS_GUEST_RFLAGS, rflags);
    }
    uint32_t info = read32(w, VMCS_ENTRY_INTR_INFO);
    if (event_valid(info) && event_type(info) == VMX_INTR_TYPE_EXTERNAL && !(rflags & RFLAGS_IF)) {
        return fail(w, SEC_GUEST_RIP, "injecting an external interrupt needs guest RFLAGS.IF", VMCS_GUEST_RFLAGS, rflags);
    }
    if (w->entry & VMX_ENTRY_LOAD_CET_STATE) {
        uint64_t ssp = w->read(VMCS_GUEST_SSP);
        if ((ssp & SSP_ALIGN_MASK) || !high_bits_identical(ssp)) {
            return fail(w, SEC_GUEST_RIP, "with \"load CET state\", guest SSP bits 1:0 must be 0 and bits 63:48 all equal",
                        VMCS_GUEST_SSP, ssp);
        }
    }
    return false;
}

// VM entry may inject only events that the activity state wouldn't block.
// SDM Vol. 3C, "Checks on Guest Non-Register State"
static bool event_allowed_in(uint32_t activity, uint32_t type, uint32_t vector) {
    switch (activity) {
    case VMX_ACTIVITY_ACTIVE:
        return true;
    case VMX_ACTIVITY_HLT:
        return type == VMX_INTR_TYPE_EXTERNAL || type == VMX_INTR_TYPE_NMI
               || (type == VMX_INTR_TYPE_HW_EXCEPTION && (vector == VECTOR_DB || vector == VECTOR_MC))
               || (type == VMX_INTR_TYPE_OTHER && vector == 0);
    case VMX_ACTIVITY_SHUTDOWN:
        return type == VMX_INTR_TYPE_NMI || (type == VMX_INTR_TYPE_HW_EXCEPTION && vector == VECTOR_MC);
    default:
        return false;
    }
}

// SDM Vol. 3C, "Checks on Guest Non-Register State"
static bool check_guest_non_register(walk_t *w) {
    static const uint64_t activity_cap[] = {
        [VMX_ACTIVITY_HLT]           = VMX_MISC_ACTIVITY_HLT,
        [VMX_ACTIVITY_SHUTDOWN]      = VMX_MISC_ACTIVITY_SHUTDOWN,
        [VMX_ACTIVITY_WAIT_FOR_SIPI] = VMX_MISC_ACTIVITY_WAIT_FOR_SIPI,
    };
    uint32_t activity = read32(w, VMCS_GUEST_ACTIVITY);
    uint32_t intr = read32(w, VMCS_GUEST_INTERRUPTIBILITY);
    uint32_t info = read32(w, VMCS_ENTRY_INTR_INFO);
    uint32_t type = event_type(info);
    uint64_t rflags = w->read(VMCS_GUEST_RFLAGS);
    uint32_t sti_or_mov_ss = VMX_INTERRUPTIBILITY_STI | VMX_INTERRUPTIBILITY_MOV_SS;

    if (activity > VMX_ACTIVITY_WAIT_FOR_SIPI
        || (activity != VMX_ACTIVITY_ACTIVE && !(w->caps->misc & activity_cap[activity]))) {
        return fail(w, SEC_GUEST_NONREG, "the guest activity state must be 0 to 3 and one IA32_VMX_MISC bits 8:6 report as supported",
                    VMCS_GUEST_ACTIVITY, activity);
    }
    if (activity == VMX_ACTIVITY_HLT) {
        uint32_t ss_ar = read32(w, VMCS_GUEST_SS_AR);
        if (ss_ar & VMX_AR_DPL_MASK) {
            return fail(w, SEC_GUEST_NONREG, "the HLT activity state needs guest SS DPL 0 (CPL 0)", VMCS_GUEST_SS_AR, ss_ar);
        }
    }
    if ((intr & sti_or_mov_ss) && activity != VMX_ACTIVITY_ACTIVE) {
        return fail(w, SEC_GUEST_NONREG, "blocking by STI or MOV SS needs the active activity state", VMCS_GUEST_ACTIVITY, activity);
    }
    if (event_valid(info) && !event_allowed_in(activity, type, info & VMX_INTR_INFO_VECTOR_MASK)) {
        return fail(w, SEC_GUEST_NONREG, "the injected event is one the guest activity state blocks (wait-for-SIPI blocks all; shutdown all but NMI and #MC)",
                    VMCS_GUEST_ACTIVITY, activity);
    }

    if (intr & VMX_INTERRUPTIBILITY_RESERVED_MASK) {
        return fail(w, SEC_GUEST_NONREG, "guest interruptibility bits 31:5 are reserved and must be 0", VMCS_GUEST_INTERRUPTIBILITY, intr);
    }
    if ((intr & sti_or_mov_ss) == sti_or_mov_ss) {
        return fail(w, SEC_GUEST_NONREG, "guest interruptibility can't block by both STI and MOV SS", VMCS_GUEST_INTERRUPTIBILITY, intr);
    }
    if ((intr & VMX_INTERRUPTIBILITY_STI) && !(rflags & RFLAGS_IF)) {
        return fail(w, SEC_GUEST_NONREG, "blocking by STI needs guest RFLAGS.IF", VMCS_GUEST_INTERRUPTIBILITY, intr);
    }
    if (event_valid(info) && (type == VMX_INTR_TYPE_EXTERNAL || type == VMX_INTR_TYPE_NMI) && (intr & sti_or_mov_ss)) {
        return fail(w, SEC_GUEST_NONREG, "injecting an external interrupt or NMI needs no blocking by STI or MOV SS",
                    VMCS_GUEST_INTERRUPTIBILITY, intr);
    }
    if (intr & VMX_INTERRUPTIBILITY_SMI) {
        return fail(w, SEC_GUEST_NONREG, "blocking by SMI must be 0 outside SMM, where this VMM runs", VMCS_GUEST_INTERRUPTIBILITY, intr);
    }
    if ((w->pin & VMX_PIN_VIRTUAL_NMIS) && event_valid(info) && type == VMX_INTR_TYPE_NMI && (intr & VMX_INTERRUPTIBILITY_NMI)) {
        return fail(w, SEC_GUEST_NONREG, "with \"virtual NMIs\", injecting an NMI needs blocking by NMI at 0", VMCS_GUEST_INTERRUPTIBILITY, intr);
    }
    if ((intr & VMX_INTERRUPTIBILITY_ENCLAVE) && (intr & VMX_INTERRUPTIBILITY_MOV_SS)) {
        return fail(w, SEC_GUEST_NONREG, "an enclave interruption can't come with blocking by MOV SS", VMCS_GUEST_INTERRUPTIBILITY, intr);
    }

    uint64_t pending = w->read(VMCS_GUEST_PENDING_DBG);
    if (pending & VMX_PENDING_DBG_RESERVED_MASK) {
        return fail(w, SEC_GUEST_NONREG, "guest pending debug exceptions bits 11:4, 13, 15 and 63:17 are reserved and must be 0",
                    VMCS_GUEST_PENDING_DBG, pending);
    }
    // With a single step pending behind STI, MOV SS or HLT, BS must be set
    // exactly when TF single-steps instructions.
    if ((intr & sti_or_mov_ss) || activity == VMX_ACTIVITY_HLT) {
        bool btf = (w->read(VMCS_GUEST_DEBUGCTL) & IA32_DEBUGCTL_BTF) != 0;
        bool step = (rflags & RFLAGS_TF) && !btf;
        if (((pending & VMX_PENDING_DBG_BS) != 0) != step) {
            return fail(w, SEC_GUEST_NONREG, "with blocking by STI or MOV SS, or HLT, pending BS (bit 14) must be 1 exactly when RFLAGS.TF is 1 and DEBUGCTL.BTF is 0",
                        VMCS_GUEST_PENDING_DBG, pending);
        }
    }
    // The checker can't see CPUID's RTM bit; the processor checks that too.
    if (pending & VMX_PENDING_DBG_RTM) {
        if (pending != (VMX_PENDING_DBG_RTM | VMX_PENDING_DBG_ENABLED_BP)) {
            return fail(w, SEC_GUEST_NONREG, "pending RTM (bit 16) allows only bit 12 besides, and needs it",
                        VMCS_GUEST_PENDING_DBG, pending);
        }
        if (intr & VMX_INTERRUPTIBILITY_MOV_SS) {
            return fail(w, SEC_GUEST_NONREG, "pending RTM (bit 16) can't come with blocking by MOV SS", VMCS_GUEST_INTERRUPTIBILITY, intr);
        }
    }

    // Any other link pointer names a shadow VMCS, whose header VM entry then
    // reads from memory. This VMM uses none.
    uint64_t link = w->read(VMCS_LINK_POINTER);
    if (link != VMCS_LINK_POINTER_NONE) {
        return fail(w, SEC_GUEST_NONREG, "the VMCS link pointer must be all ones (FFFFFFFF_FFFFFFFFH): this VMM uses no shadow VMCS",
                    VMCS_LINK_POINTER, link);
    }
    return false;
}

// A guest entering PAE paging under EPT gets its PDPTEs from the VMCS. Without
// EPT they are in guest memory, which this checker can't see.
// SDM Vol. 3C, "Checks on Guest Page-Directory-Pointer-Table Entries"
static bool check_guest_pdptes(walk_t *w) {
    uint64_t cr0 = w->read(VMCS_GUEST_CR0);
    uint64_t cr4 = w->read(VMCS_GUEST_CR4);
    bool pae_paging = (cr0 & CR0_PG) && (cr4 & CR4_PAE) && !(w->entry & VMX_ENTRY_IA32E_MODE_GUEST);
    if (!pae_paging || !(w->proc2 & VMX_PROC2_EPT)) {
        return false;
    }
    static const uint32_t pdptes[] = {VMCS_GUEST_PDPTE0, VMCS_GUEST_PDPTE1, VMCS_GUEST_PDPTE2, VMCS_GUEST_PDPTE3};
    for (unsigned i = 0; i < sizeof pdptes / sizeof pdptes[0]; i++) {
        uint64_t pdpte = w->read(pdptes[i]);
        if ((pdpte & PTE_PRESENT) && ((pdpte & PAE_PDPTE_RESERVED_MASK) || !fits_phys(w, pdpte))) {
            return fail(w, SEC_GUEST_PDPTE, "a present guest PDPTE must leave bits 2:1, 8:5 and those above the physical-address width 0",
                        pdptes[i], pdpte);
        }
    }
    return false;
}

bool vmx_entry_check(const vmx_caps_t *caps, uint32_t phys_bits, vmcs_read_fn read, vmx_entry_problem_t *problem) {
    walk_t w = {.caps = caps, .phys_bits = phys_bits, .read = read, .problem = problem};

    return check_execution_controls(&w)
           || check_exit_controls(&w)
           || check_entry_controls(&w)
           || check_host_registers(&w)
           || check_host_segments(&w)
           || check_address_space_size(&w)
           || check_guest_registers(&w)
           || check_guest_segments(&w)
           || check_guest_descriptor_tables(&w)
           || check_guest_rip_rflags(&w)
           || check_guest_non_register(&w)
           || check_guest_pdptes(&w);
}
