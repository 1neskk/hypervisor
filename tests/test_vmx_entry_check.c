#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "test.h"
#include "arch/cr.h"
#include "arch/idt.h"
#include "arch/msr.h"
#include "vmx/caps.h"
#include "vmx/emulate.h"
#include "vmx/entry_check.h"
#include "vmx/vmcs.h"

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

// SDM Vol. 3C section titles, to check which group of checks caught a problem.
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

// ---- Capabilities, through vmx_caps_read() and a fake MSR file ----

typedef struct {
    uint32_t index;
    uint64_t value;
} fake_msr_t;

static const fake_msr_t *fake_msrs;
static size_t fake_msr_count;

static uint64_t fake_rdmsr(uint32_t msr) {
    for (size_t i = 0; i < fake_msr_count; i++) {
        if (fake_msrs[i].index == msr) {
            return fake_msrs[i].value;
        }
    }
    fprintf(stderr, "read of MSR 0x%x, which this CPU doesn't have\n", msr);
    test_failures++;
    return 0;
}

// The i7-12700K's VMX capability MSRs, as the M2 report printed them.
static const fake_msr_t target_msrs[] = {
    {IA32_VMX_BASIC,               0x03DA050000000013},
    {IA32_VMX_TRUE_PINBASED_CTLS,  0x000000FF00000016},
    {IA32_VMX_TRUE_PROCBASED_CTLS, 0xFFFBFFFE04006172},
    {IA32_VMX_TRUE_EXIT_CTLS,      0xF77FFFFF00036DFB},
    {IA32_VMX_TRUE_ENTRY_CTLS,     0x0076FFFF000011FB},
    {IA32_VMX_PROCBASED_CTLS2,     0x0F5D7FFF00000000},
    {IA32_VMX_PROCBASED_CTLS3,     0x000000000000000F},
    {IA32_VMX_MISC,                0x000000007004C1E7},
    {IA32_VMX_CR0_FIXED0,          0x0000000080000021},
    {IA32_VMX_CR0_FIXED1,          0x00000000FFFFFFFF},
    {IA32_VMX_CR4_FIXED0,          0x0000000000002000},
    {IA32_VMX_CR4_FIXED1,          0x0000000001FF6FFF},
    {IA32_VMX_EPT_VPID_CAP,        0x00010F0106F34141},
    {IA32_VMX_VMFUNC,              0x0000000000000001},
};

// KVM's nested VMX on the same host, from tests/test_vmx_caps.c.
static const fake_msr_t nested_kvm_msrs[] = {
    {IA32_VMX_BASIC,               0x01D8100011E57ED0},
    {IA32_VMX_TRUE_PINBASED_CTLS,  0x000000FF00000016},
    {IA32_VMX_TRUE_PROCBASED_CTLS, 0xFFF9FFFE04006172},
    {IA32_VMX_TRUE_EXIT_CTLS,      0x107FFFFF00036DFB},
    {IA32_VMX_TRUE_ENTRY_CTLS,     0x0010F3FF000011FB},
    {IA32_VMX_PROCBASED_CTLS2,     0x06137BFF00000000},
    {IA32_VMX_MISC,                0x0000000020000165},
    {IA32_VMX_CR0_FIXED0,          0x0000000080000021},
    {IA32_VMX_CR0_FIXED1,          0x00000000FFFFFFFF},
    {IA32_VMX_CR4_FIXED0,          0x0000000000002000},
    {IA32_VMX_CR4_FIXED1,          0x0000000000F72FFF},
    {IA32_VMX_EPT_VPID_CAP,        0x00000F0106334041},
    {IA32_VMX_VMFUNC,              0x0000000000000001},
};

#define TARGET_PHYS_BITS 46

static vmx_caps_t caps_from(const fake_msr_t *msrs, size_t count) {
    vmx_caps_t caps;
    fake_msrs = msrs;
    fake_msr_count = count;
    CHECK(kstatus_succeeded(vmx_caps_read(&caps, fake_rdmsr)));
    return caps;
}

// ---- A fake VMCS ----

// VMREAD of a field no test wrote fails, as an unsupported field does on hardware.
// So the checker must read only the fields that the controls say exist.
typedef struct {
    uint32_t field;
    uint64_t value;
} vmcs_entry_t;

static vmcs_entry_t vmcs[192];
static size_t vmcs_count;
static uint32_t vmcs_reads[512];
static size_t vmcs_read_count;

static void vmcs_clear(void) {
    vmcs_count = 0;
}

static vmcs_entry_t *vmcs_find(uint32_t field) {
    for (size_t i = 0; i < vmcs_count; i++) {
        if (vmcs[i].field == field) {
            return &vmcs[i];
        }
    }
    return NULL;
}

static void vmcs_write(uint32_t field, uint64_t value) {
    vmcs_entry_t *e = vmcs_find(field);
    if (!e) {
        if (vmcs_count == ARRAY_LEN(vmcs)) {
            fprintf(stderr, "fake VMCS full\n");
            test_failures++;
            return;
        }
        e = &vmcs[vmcs_count++];
        e->field = field;
    }
    e->value = value;
}

static void vmcs_remove(uint32_t field) {
    vmcs_entry_t *e = vmcs_find(field);
    if (e) {
        *e = vmcs[--vmcs_count];
    }
}

static uint64_t vmcs_get(uint32_t field) {
    vmcs_entry_t *e = vmcs_find(field);
    CHECK(e != NULL);
    return e ? e->value : 0;
}

static void vmcs_set_bits(uint32_t field, uint64_t bits) {
    vmcs_write(field, vmcs_get(field) | bits);
}

static void vmcs_clear_bits(uint32_t field, uint64_t bits) {
    vmcs_write(field, vmcs_get(field) & ~bits);
}

static uint64_t fake_vmread(uint32_t field) {
    if (vmcs_read_count < ARRAY_LEN(vmcs_reads)) {
        vmcs_reads[vmcs_read_count++] = field;
    }
    vmcs_entry_t *e = vmcs_find(field);
    if (!e) {
        fprintf(stderr, "VMREAD of field 0x%x, which this VMCS doesn't have\n", field);
        test_failures++;
        return 0;
    }
    return e->value;
}

static bool was_read(uint32_t field) {
    for (size_t i = 0; i < vmcs_read_count; i++) {
        if (vmcs_reads[i] == field) {
            return true;
        }
    }
    return false;
}

// ---- The states the VMM's VMCS setup produces ----

#define PIN_WANT_1 (VMX_PIN_EXTERNAL_INTERRUPT_EXITING | VMX_PIN_NMI_EXITING | VMX_PIN_VIRTUAL_NMIS \
                    | VMX_PIN_POSTED_INTERRUPTS)
#define PIN_WANT_0 VMX_PIN_PREEMPTION_TIMER
#define PROC_WANT_1 (VMX_PROC_MSR_BITMAPS | VMX_PROC_SECONDARY_CONTROLS | VMX_PROC_TSC_OFFSETTING | VMX_PROC_TPR_SHADOW)
#define PROC_WANT_0 (VMX_PROC_INTERRUPT_WINDOW_EXITING | VMX_PROC_HLT_EXITING                                   \
                     | VMX_PROC_INVLPG_EXITING | VMX_PROC_MWAIT_EXITING | VMX_PROC_RDPMC_EXITING                \
                     | VMX_PROC_RDTSC_EXITING | VMX_PROC_CR3_LOAD_EXITING | VMX_PROC_CR3_STORE_EXITING          \
                     | VMX_PROC_TERTIARY_CONTROLS | VMX_PROC_CR8_LOAD_EXITING | VMX_PROC_CR8_STORE_EXITING     \
                     | VMX_PROC_NMI_WINDOW_EXITING | VMX_PROC_MOV_DR_EXITING                                   \
                     | VMX_PROC_UNCONDITIONAL_IO_EXITING | VMX_PROC_IO_BITMAPS | VMX_PROC_MONITOR_TRAP_FLAG    \
                     | VMX_PROC_MONITOR_EXITING | VMX_PROC_PAUSE_EXITING)
#define PROC2_WANT_1 (VMX_PROC2_EPT | VMX_PROC2_VPID | VMX_PROC2_UNRESTRICTED_GUEST | VMX_PROC2_RDTSCP \
                      | VMX_PROC2_INVPCID | VMX_PROC2_XSAVES | VMX_PROC2_USER_WAIT_PAUSE                \
                      | VMX_PROC2_VIRTUALIZE_APIC_ACCESSES | VMX_PROC2_APIC_REGISTER_VIRT               \
                      | VMX_PROC2_VIRTUAL_INTERRUPT_DELIVERY)
#define EXIT_WANT_1 (VMX_EXIT_SAVE_DEBUG_CONTROLS | VMX_EXIT_HOST_ADDRESS_SPACE_SIZE | VMX_EXIT_SAVE_PAT \
                     | VMX_EXIT_LOAD_PAT | VMX_EXIT_SAVE_EFER | VMX_EXIT_LOAD_EFER | VMX_EXIT_ACK_INTERRUPT_ON_EXIT)
#define EXIT_WANT_0 (VMX_EXIT_SAVE_PREEMPTION_TIMER \
                     | VMX_EXIT_LOAD_PERF_GLOBAL_CTRL | VMX_EXIT_LOAD_CET_STATE)
#define ENTRY_WANT_1 (VMX_ENTRY_LOAD_DEBUG_CONTROLS | VMX_ENTRY_LOAD_PAT | VMX_ENTRY_LOAD_EFER | VMX_ENTRY_LOAD_CET_STATE)
#define ENTRY_WANT_0 (VMX_ENTRY_TO_SMM | VMX_ENTRY_DEACTIVATE_DUAL_MONITOR | VMX_ENTRY_LOAD_PERF_GLOBAL_CTRL)

#define MSR_BITMAP_PHYS 0x0000000012345000ull
#define EPT_PML4_PHYS   0x0000000023456000ull
#define EPTP_WB_4LEVEL  (EPT_PML4_PHYS | VMX_EPTP_MEM_TYPE_WB | (3ull << VMX_EPTP_WALK_LENGTH_SHIFT))
#define UNUSABLE_AR     VMX_AR_UNUSABLE

static uint32_t control(vmx_ctl_cap_t cap, uint32_t want_1, uint32_t want_0) {
    uint32_t value = 0;
    CHECK(kstatus_succeeded(vmx_ctl_value(cap, want_1, want_0, &value)));
    return value;
}

static void write_controls(const vmx_caps_t *caps, bool ia32e_guest) {
    uint32_t entry_1 = ENTRY_WANT_1 | (ia32e_guest ? VMX_ENTRY_IA32E_MODE_GUEST : 0);
    uint32_t entry_0 = ENTRY_WANT_0 | (ia32e_guest ? 0 : VMX_ENTRY_IA32E_MODE_GUEST);

    vmcs_write(VMCS_PIN_CONTROLS, control(caps->pinbased, PIN_WANT_1, PIN_WANT_0));
    vmcs_write(VMCS_PROC_CONTROLS, control(caps->procbased, PROC_WANT_1, PROC_WANT_0));
    vmcs_write(VMCS_PROC_CONTROLS2, control(caps->procbased2, PROC2_WANT_1, 0));
    vmcs_write(VMCS_EXIT_CONTROLS, control(caps->exit, EXIT_WANT_1, EXIT_WANT_0));
    vmcs_write(VMCS_ENTRY_CONTROLS, control(caps->entry, entry_1, entry_0));
    vmcs_write(VMCS_EXCEPTION_BITMAP, 0);
    vmcs_write(VMCS_PF_ERROR_MASK, 0);
    vmcs_write(VMCS_PF_ERROR_MATCH, 0);
    vmcs_write(VMCS_CR3_TARGET_COUNT, 0);
    vmcs_write(VMCS_EXIT_MSR_STORE_COUNT, 0);
    vmcs_write(VMCS_EXIT_MSR_LOAD_COUNT, 0);
    vmcs_write(VMCS_ENTRY_MSR_LOAD_COUNT, 0);
    vmcs_write(VMCS_ENTRY_INTR_INFO, 0);
    vmcs_write(VMCS_ENTRY_EXCEPTION_ERROR, 0);
    vmcs_write(VMCS_ENTRY_INSTR_LENGTH, 0);
    vmcs_write(VMCS_MSR_BITMAP, MSR_BITMAP_PHYS);
    vmcs_write(VMCS_EPT_POINTER, EPTP_WB_4LEVEL);
    vmcs_write(VMCS_VPID, 1);
    vmcs_write(VMCS_VIRTUAL_APIC_ADDR, 0x0000000034567000);
    vmcs_write(VMCS_APIC_ACCESS_ADDR, 0x0000000034568000);
    vmcs_write(VMCS_TPR_THRESHOLD, 0);
    vmcs_write(VMCS_POSTED_INTR_VECTOR, 0xF2);
    vmcs_write(VMCS_POSTED_INTR_DESC, 0x0000000034569040);
    vmcs_write(VMCS_CR0_GUEST_HOST_MASK, CR0_NE);
    vmcs_write(VMCS_CR4_GUEST_HOST_MASK, CR4_VMXE | (~caps->cr4_fixed1 & 0xFFFFFFFFull));
}

static void write_host(void) {
    vmcs_write(VMCS_HOST_CR0, 0x80050033);
    vmcs_write(VMCS_HOST_CR3, 0x0000000001234000);
    vmcs_write(VMCS_HOST_CR4, 0x00352EE0); // PAE, MCE, PGE, OSFXSR, OSXMMEXCPT, UMIP, VMXE, FSGSBASE, OSXSAVE, SMEP, SMAP
    vmcs_write(VMCS_HOST_CS_SEL, 0x08);
    vmcs_write(VMCS_HOST_SS_SEL, 0x10);
    vmcs_write(VMCS_HOST_DS_SEL, 0x10);
    vmcs_write(VMCS_HOST_ES_SEL, 0x10);
    vmcs_write(VMCS_HOST_FS_SEL, 0x10);
    vmcs_write(VMCS_HOST_GS_SEL, 0x10);
    vmcs_write(VMCS_HOST_TR_SEL, 0x18);
    vmcs_write(VMCS_HOST_FS_BASE, 0);
    vmcs_write(VMCS_HOST_GS_BASE, 0xFFFFFFFF80011000);
    vmcs_write(VMCS_HOST_TR_BASE, 0xFFFFFFFF80011100);
    vmcs_write(VMCS_HOST_GDTR_BASE, 0xFFFFFFFF80011200);
    vmcs_write(VMCS_HOST_IDTR_BASE, 0xFFFFFFFF80020000);
    vmcs_write(VMCS_HOST_SYSENTER_CS, 0);
    vmcs_write(VMCS_HOST_SYSENTER_ESP, 0);
    vmcs_write(VMCS_HOST_SYSENTER_EIP, 0);
    vmcs_write(VMCS_HOST_PAT, IA32_PAT_RESET_VALUE);
    vmcs_write(VMCS_HOST_EFER, IA32_EFER_SCE | IA32_EFER_LME | IA32_EFER_LMA | IA32_EFER_NXE);
    vmcs_write(VMCS_HOST_RSP, 0xFFFFFFFF80100000);
    vmcs_write(VMCS_HOST_RIP, 0xFFFFFFFF80001000);
}

typedef struct {
    uint32_t sel, base, limit, ar;
} seg_fields_t;

static const seg_fields_t seg_cs   = {VMCS_GUEST_CS_SEL, VMCS_GUEST_CS_BASE, VMCS_GUEST_CS_LIMIT, VMCS_GUEST_CS_AR};
static const seg_fields_t seg_ss   = {VMCS_GUEST_SS_SEL, VMCS_GUEST_SS_BASE, VMCS_GUEST_SS_LIMIT, VMCS_GUEST_SS_AR};
static const seg_fields_t seg_ds   = {VMCS_GUEST_DS_SEL, VMCS_GUEST_DS_BASE, VMCS_GUEST_DS_LIMIT, VMCS_GUEST_DS_AR};
static const seg_fields_t seg_es   = {VMCS_GUEST_ES_SEL, VMCS_GUEST_ES_BASE, VMCS_GUEST_ES_LIMIT, VMCS_GUEST_ES_AR};
static const seg_fields_t seg_fs   = {VMCS_GUEST_FS_SEL, VMCS_GUEST_FS_BASE, VMCS_GUEST_FS_LIMIT, VMCS_GUEST_FS_AR};
static const seg_fields_t seg_gs   = {VMCS_GUEST_GS_SEL, VMCS_GUEST_GS_BASE, VMCS_GUEST_GS_LIMIT, VMCS_GUEST_GS_AR};
static const seg_fields_t seg_tr   = {VMCS_GUEST_TR_SEL, VMCS_GUEST_TR_BASE, VMCS_GUEST_TR_LIMIT, VMCS_GUEST_TR_AR};
static const seg_fields_t seg_ldtr = {VMCS_GUEST_LDTR_SEL, VMCS_GUEST_LDTR_BASE, VMCS_GUEST_LDTR_LIMIT, VMCS_GUEST_LDTR_AR};

static void write_seg(const seg_fields_t *f, uint16_t sel, uint64_t base, uint32_t limit, uint32_t ar) {
    vmcs_write(f->sel, sel);
    vmcs_write(f->base, base);
    vmcs_write(f->limit, limit);
    vmcs_write(f->ar, ar);
}

// What every guest state shares.
static void write_guest_common(void) {
    vmcs_write(VMCS_GUEST_S_CET, 0);
    vmcs_write(VMCS_GUEST_SSP, 0);
    vmcs_write(VMCS_GUEST_SSP_TABLE, 0);
    vmcs_write(VMCS_GUEST_DR7, 0x400);
    vmcs_write(VMCS_GUEST_DEBUGCTL, 0);
    vmcs_write(VMCS_GUEST_PAT, IA32_PAT_RESET_VALUE);
    vmcs_write(VMCS_GUEST_SYSENTER_CS, 0);
    vmcs_write(VMCS_GUEST_SYSENTER_ESP, 0);
    vmcs_write(VMCS_GUEST_SYSENTER_EIP, 0);
    vmcs_write(VMCS_GUEST_RFLAGS, RFLAGS_RESERVED_1);
    vmcs_write(VMCS_GUEST_ACTIVITY, VMX_ACTIVITY_ACTIVE);
    vmcs_write(VMCS_GUEST_INTERRUPTIBILITY, 0);
    vmcs_write(VMCS_GUEST_PENDING_DBG, 0);
    vmcs_write(VMCS_LINK_POINTER, VMCS_LINK_POINTER_NONE);
}

// The boot-time takeover: UEFI firmware in 64-bit mode, ring 0, with no TSS of its
// own.
static void write_guest_a(void) {
    write_guest_common();
    vmcs_write(VMCS_GUEST_CR0, 0x80010033); // PG, WP, NE, ET, MP, PE
    vmcs_write(VMCS_GUEST_CR3, 0x000000007F801000);
    vmcs_write(VMCS_GUEST_CR4, 0x00002668); // VMXE, OSXMMEXCPT, OSFXSR, MCE, PAE, DE
    vmcs_write(VMCS_GUEST_RSP, 0x000000007EFFF000);
    vmcs_write(VMCS_GUEST_RIP, 0x000000007E001234);
    write_seg(&seg_cs, 0x38, 0, 0xFFFFFFFF, 0xA09B);
    write_seg(&seg_ss, 0x30, 0, 0xFFFFFFFF, 0xC093);
    write_seg(&seg_ds, 0x30, 0, 0xFFFFFFFF, 0xC093);
    write_seg(&seg_es, 0x30, 0, 0xFFFFFFFF, 0xC093);
    write_seg(&seg_fs, 0x30, 0, 0xFFFFFFFF, 0xC093);
    write_seg(&seg_gs, 0x30, 0, 0xFFFFFFFF, 0xC093);
    write_seg(&seg_tr, 0, 0, 0x67, 0x8B);
    write_seg(&seg_ldtr, 0, 0, 0, UNUSABLE_AR);
    vmcs_write(VMCS_GUEST_GDTR_BASE, 0x000000007F9EE000);
    vmcs_write(VMCS_GUEST_GDTR_LIMIT, 0x47);
    vmcs_write(VMCS_GUEST_IDTR_BASE, 0x000000007F9EF000);
    vmcs_write(VMCS_GUEST_IDTR_LIMIT, 0xFFF);
    vmcs_write(VMCS_GUEST_EFER, IA32_EFER_LME | IA32_EFER_LMA);
}

// An AP after an emulated INIT, parked for its SIPI.
static void write_guest_b(void) {
    write_guest_common();
    vmcs_write(VMCS_GUEST_CR0, 0x60000030); // CD, NW, NE, ET
    vmcs_write(VMCS_GUEST_CR3, 0);
    vmcs_write(VMCS_GUEST_CR4, CR4_VMXE);
    vmcs_write(VMCS_GUEST_RSP, 0);
    vmcs_write(VMCS_GUEST_RIP, 0xFFF0);
    write_seg(&seg_cs, 0xF000, 0xFFFF0000, 0xFFFF, 0x9B);
    write_seg(&seg_ss, 0, 0, 0xFFFF, 0x93);
    write_seg(&seg_ds, 0, 0, 0xFFFF, 0x93);
    write_seg(&seg_es, 0, 0, 0xFFFF, 0x93);
    write_seg(&seg_fs, 0, 0, 0xFFFF, 0x93);
    write_seg(&seg_gs, 0, 0, 0xFFFF, 0x93);
    write_seg(&seg_tr, 0, 0, 0xFFFF, 0x8B);
    write_seg(&seg_ldtr, 0, 0, 0xFFFF, 0x82);
    vmcs_write(VMCS_GUEST_GDTR_BASE, 0);
    vmcs_write(VMCS_GUEST_GDTR_LIMIT, 0xFFFF);
    vmcs_write(VMCS_GUEST_IDTR_BASE, 0);
    vmcs_write(VMCS_GUEST_IDTR_LIMIT, 0xFFFF);
    vmcs_write(VMCS_GUEST_EFER, 0);
    vmcs_write(VMCS_GUEST_ACTIVITY, VMX_ACTIVITY_WAIT_FOR_SIPI);
}

// The same AP after SIPI vector 0x9F.
static void write_guest_c(void) {
    write_guest_b();
    write_seg(&seg_cs, 0x9F00, 0x9F000, 0xFFFF, 0x9B);
    vmcs_write(VMCS_GUEST_RIP, 0);
    vmcs_write(VMCS_GUEST_ACTIVITY, VMX_ACTIVITY_ACTIVE);
}

typedef enum { GUEST_A, GUEST_B, GUEST_C } guest_t;

static void build(const vmx_caps_t *caps, guest_t guest) {
    vmcs_clear();
    write_controls(caps, guest == GUEST_A);
    write_host();
    switch (guest) {
    case GUEST_A: write_guest_a(); break;
    case GUEST_B: write_guest_b(); break;
    case GUEST_C: write_guest_c(); break;
    }
}

// 32-bit protected mode with PAE paging, so VM entry checks the PDPTEs in the
// VMCS.
static void build_pae_guest(const vmx_caps_t *caps) {
    build(caps, GUEST_A);
    vmcs_clear_bits(VMCS_ENTRY_CONTROLS, VMX_ENTRY_IA32E_MODE_GUEST);
    vmcs_write(VMCS_GUEST_EFER, 0);
    vmcs_write(VMCS_GUEST_CS_AR, 0xC09B);
    vmcs_write(VMCS_GUEST_PDPTE0, 0x0000000001000001);
    vmcs_write(VMCS_GUEST_PDPTE1, 0x0000000001001001);
    vmcs_write(VMCS_GUEST_PDPTE2, 0);
    vmcs_write(VMCS_GUEST_PDPTE3, 0x0000000001003019); // P, PWT, PCD
}

// ---- Running the checker ----

static vmx_entry_problem_t problem;

static bool run(const vmx_caps_t *caps) {
    vmcs_read_count = 0;
    problem = (vmx_entry_problem_t){0};
    return vmx_entry_check(caps, TARGET_PHYS_BITS, fake_vmread, &problem);
}

static void expect_pass(const vmx_caps_t *caps, int line) {
    if (run(caps)) {
        fprintf(stderr, "%s:%d: expected no problem, got: %s [%s] field 0x%x value 0x%llx\n", __FILE__, line,
                problem.check, problem.section, problem.field, (unsigned long long)problem.value);
        test_failures++;
    }
}

// A problem from `section` about `field`, with the value the VMCS holds there.
static void expect_fail(const vmx_caps_t *caps, const char *section, uint32_t field, int line) {
    if (!run(caps)) {
        fprintf(stderr, "%s:%d: expected a problem with field 0x%x, got none\n", __FILE__, line, field);
        test_failures++;
        return;
    }
    if (problem.field != field || strcmp(problem.section, section) != 0 || !problem.check) {
        fprintf(stderr, "%s:%d: expected field 0x%x [%s], got: %s [%s] field 0x%x value 0x%llx\n", __FILE__, line,
                field, section, problem.check, problem.section, problem.field, (unsigned long long)problem.value);
        test_failures++;
        return;
    }
    CHECK_EQ(problem.value, vmcs_get(field));
}

#define EXPECT_PASS(caps)                  expect_pass((caps), __LINE__)
#define EXPECT_FAIL(caps, section, field)  expect_fail((caps), (section), (field), __LINE__)

static vmx_caps_t target;
static vmx_caps_t nested_kvm;

// ---- Known-good states ----

static void test_known_good_states(void) {
    const vmx_caps_t *cpus[] = {&target, &nested_kvm};
    for (size_t i = 0; i < ARRAY_LEN(cpus); i++) {
        build(cpus[i], GUEST_A);
        EXPECT_PASS(cpus[i]);
        build(cpus[i], GUEST_B);
        EXPECT_PASS(cpus[i]);
        build(cpus[i], GUEST_C);
        EXPECT_PASS(cpus[i]);
    }

    // Fields that exist only under controls these states leave off.
    build(&target, GUEST_A);
    EXPECT_PASS(&target);
    CHECK(!was_read(VMCS_PROC_CONTROLS3));
    CHECK(!was_read(VMCS_IO_BITMAP_A));
    CHECK(!was_read(VMCS_GUEST_PDPTE0));
    CHECK(was_read(VMCS_EPT_POINTER));
    CHECK(was_read(VMCS_VPID));
}

// Edge cases the SDM allows, which a stricter checker would reject.
static void test_allowed_edges(void) {
    // VM exit and entry never check CR0.NW and CD.
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_HOST_CR0, CR0_CD);
    EXPECT_PASS(&target);

    // A 64-bit guest RIP needs only bits 63:48 equal; bit 47 may differ.
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_RIP, 0x0000800000000000);
    EXPECT_PASS(&target);

    // Unrestricted guest lets real-mode CS be a read/write data segment.
    build(&target, GUEST_C);
    vmcs_write(VMCS_GUEST_CS_AR, 0x93);
    EXPECT_PASS(&target);

    // An unusable SS in 64-bit mode needs no valid type.
    build(&target, GUEST_A);
    write_seg(&seg_ss, 0, 0, 0, UNUSABLE_AR);
    EXPECT_PASS(&target);

    // Without "activate secondary controls", the secondary word, the EPTP and
    // the VPID are neither checked nor read.
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_PROC_CONTROLS, VMX_PROC_SECONDARY_CONTROLS);
    vmcs_clear_bits(VMCS_PIN_CONTROLS, VMX_PIN_POSTED_INTERRUPTS); // needs one of them
    vmcs_remove(VMCS_PROC_CONTROLS2);
    vmcs_remove(VMCS_EPT_POINTER);
    vmcs_remove(VMCS_VPID);
    EXPECT_PASS(&target);
    CHECK(!was_read(VMCS_PROC_CONTROLS2));

    // 32-bit PAE paging with valid PDPTEs.
    build_pae_guest(&target);
    EXPECT_PASS(&target);
    CHECK(was_read(VMCS_GUEST_PDPTE3));

    // A virtual-8086 guest: every segment base is its selector times 16.
    build_pae_guest(&target);
    vmcs_set_bits(VMCS_GUEST_RFLAGS, RFLAGS_VM);
    write_seg(&seg_cs, 0x1000, 0x10000, 0xFFFF, 0xF3);
    write_seg(&seg_ss, 0x2000, 0x20000, 0xFFFF, 0xF3);
    write_seg(&seg_ds, 0x3000, 0x30000, 0xFFFF, 0xF3);
    write_seg(&seg_es, 0x3000, 0x30000, 0xFFFF, 0xF3);
    write_seg(&seg_fs, 0, 0, 0xFFFF, 0xF3);
    write_seg(&seg_gs, 0, 0, 0xFFFF, 0xF3);
    EXPECT_PASS(&target);
    vmcs_write(VMCS_GUEST_DS_LIMIT, 0xFFFFF);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_DS_LIMIT);

    // #GP with its error code, an external interrupt with IF set, and #UD with an
    // error code, which this CPU allows (IA32_VMX_BASIC bit 56).
    uint32_t gp = VMX_INTR_INFO_VALID | VMX_INTR_INFO_ERROR_CODE | VMX_INTR_TYPE_HW_EXCEPTION << VMX_INTR_INFO_TYPE_SHIFT | 13;
    build(&target, GUEST_A);
    vmcs_write(VMCS_ENTRY_INTR_INFO, gp);
    EXPECT_PASS(&target);
    build(&target, GUEST_A);
    vmcs_write(VMCS_ENTRY_INTR_INFO, VMX_INTR_INFO_VALID | VMX_INTR_TYPE_EXTERNAL << VMX_INTR_INFO_TYPE_SHIFT | 0x30);
    vmcs_set_bits(VMCS_GUEST_RFLAGS, RFLAGS_IF);
    EXPECT_PASS(&target);
    build(&target, GUEST_A);
    vmcs_write(VMCS_ENTRY_INTR_INFO, VMX_INTR_INFO_VALID | VMX_INTR_INFO_ERROR_CODE | VMX_INTR_TYPE_HW_EXCEPTION << VMX_INTR_INFO_TYPE_SHIFT | 6);
    EXPECT_PASS(&target);

    // A single step pending behind STI: BS set, as TF asks.
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_GUEST_RFLAGS, RFLAGS_IF | RFLAGS_TF);
    vmcs_write(VMCS_GUEST_INTERRUPTIBILITY, VMX_INTERRUPTIBILITY_STI);
    vmcs_write(VMCS_GUEST_PENDING_DBG, VMX_PENDING_DBG_BS);
    EXPECT_PASS(&target);
}

// ---- One corruption per rule family ----

// The exceptions the exit handlers inject, into 64-bit mode and into real mode.
static void test_emulated_exceptions(void) {
    static const guest_t guests[] = {GUEST_A, GUEST_C};
    vmx_caps_t strict = target; // checks which vectors have an error code
    strict.basic &= ~VMX_BASIC_NO_ERROR_CODE_CHECK;

    for (size_t i = 0; i < ARRAY_LEN(guests); i++) {
        build(&strict, guests[i]);
        uint64_t cr0 = vmcs_get(VMCS_GUEST_CR0);
        vmcs_write(VMCS_ENTRY_INTR_INFO, hw_exception_info(VECTOR_GP, true, cr0));
        EXPECT_PASS(&strict);
        vmcs_write(VMCS_ENTRY_INTR_INFO, hw_exception_info(VECTOR_UD, false, cr0));
        EXPECT_PASS(&strict);
    }
}

static void test_execution_controls(void) {
    // A control the capability requires at 1 cleared (pin-based bit 1).
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_PIN_CONTROLS, 1u << 1);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_PIN_CONTROLS);

    // A control the capability allows only at 0 set (primary bit 0).
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_PROC_CONTROLS, 1u << 0);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_PROC_CONTROLS);

    // An allowed control this checker has no rules for.
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_PROC_CONTROLS2, VMX_PROC2_PML);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_PROC_CONTROLS2);

    // Tertiary controls: read only once activated, then checked.
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_PROC_CONTROLS, VMX_PROC_TERTIARY_CONTROLS);
    vmcs_write(VMCS_PROC_CONTROLS3, VMX_PROC3_IPI_VIRTUALIZATION); // the target allows bits 3:0 only
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_PROC_CONTROLS3);

    // Unrestricted guest without EPT.
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_PROC_CONTROLS2, VMX_PROC2_EPT);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_PROC_CONTROLS2);
    CHECK(!was_read(VMCS_EPT_POINTER));

    // VPID 0.
    build(&target, GUEST_A);
    vmcs_write(VMCS_VPID, 0);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_VPID);

    // A three-level walk, a five-level walk the target lacks, memory type WC,
    // reserved bit 7, and an address past MAXPHYADDR.
    static const uint64_t bad_eptps[] = {
        EPT_PML4_PHYS | VMX_EPTP_MEM_TYPE_WB | (2ull << VMX_EPTP_WALK_LENGTH_SHIFT),
        EPT_PML4_PHYS | VMX_EPTP_MEM_TYPE_WB | (4ull << VMX_EPTP_WALK_LENGTH_SHIFT),
        EPT_PML4_PHYS | 1ull | (3ull << VMX_EPTP_WALK_LENGTH_SHIFT),
        EPTP_WB_4LEVEL | (1ull << 7),
        EPTP_WB_4LEVEL | (1ull << TARGET_PHYS_BITS),
    };
    for (size_t i = 0; i < ARRAY_LEN(bad_eptps); i++) {
        build(&target, GUEST_A);
        vmcs_write(VMCS_EPT_POINTER, bad_eptps[i]);
        EXPECT_FAIL(&target, SEC_EXEC, VMCS_EPT_POINTER);
    }

    // CR3-target count above IA32_VMX_MISC's 4.
    build(&target, GUEST_A);
    vmcs_write(VMCS_CR3_TARGET_COUNT, 5);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_CR3_TARGET_COUNT);

    // MSR bitmap misaligned, and past MAXPHYADDR.
    build(&target, GUEST_A);
    vmcs_write(VMCS_MSR_BITMAP, MSR_BITMAP_PHYS | 0x800);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_MSR_BITMAP);
    build(&target, GUEST_A);
    vmcs_write(VMCS_MSR_BITMAP, 1ull << TARGET_PHYS_BITS);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_MSR_BITMAP);

    // I/O bitmaps on, bitmap A misaligned.
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_PROC_CONTROLS, VMX_PROC_IO_BITMAPS);
    vmcs_write(VMCS_IO_BITMAP_A, 0x5000 | 0x10);
    vmcs_write(VMCS_IO_BITMAP_B, 0x6000);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_IO_BITMAP_A);

    // Virtual NMIs without NMI exiting; NMI-window exiting without virtual NMIs.
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_PIN_CONTROLS, VMX_PIN_NMI_EXITING);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_PIN_CONTROLS);
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_PROC_CONTROLS, VMX_PROC_NMI_WINDOW_EXITING);
    EXPECT_PASS(&target);
    vmcs_clear_bits(VMCS_PIN_CONTROLS, VMX_PIN_VIRTUAL_NMIS);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_PROC_CONTROLS);
}

static void test_apic_controls(void) {
    static const struct {
        uint32_t field;
        uint64_t value;
    } bad[] = {
        {VMCS_VIRTUAL_APIC_ADDR, 0x34567800},  {VMCS_VIRTUAL_APIC_ADDR, 1ull << TARGET_PHYS_BITS},
        {VMCS_APIC_ACCESS_ADDR, 0x34568010},   {VMCS_APIC_ACCESS_ADDR, 1ull << TARGET_PHYS_BITS},
        {VMCS_POSTED_INTR_VECTOR, 0x1F2},      {VMCS_POSTED_INTR_DESC, 0x34569020},
        {VMCS_POSTED_INTR_DESC, 1ull << TARGET_PHYS_BITS},
    };
    for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
        build(&target, GUEST_A);
        vmcs_write(bad[i].field, bad[i].value);
        EXPECT_FAIL(&target, SEC_EXEC, bad[i].field);
    }

    // Each control without the one it needs.
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_PROC_CONTROLS, VMX_PROC_TPR_SHADOW);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_PROC_CONTROLS2);
    CHECK(!was_read(VMCS_VIRTUAL_APIC_ADDR));
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_PROC_CONTROLS2, VMX_PROC2_VIRTUALIZE_X2APIC);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_PROC_CONTROLS2);
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_PIN_CONTROLS, VMX_PIN_EXTERNAL_INTERRUPT_EXITING);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_PIN_CONTROLS);
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_PROC_CONTROLS2, VMX_PROC2_VIRTUAL_INTERRUPT_DELIVERY);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_PIN_CONTROLS);
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_EXIT_CONTROLS, VMX_EXIT_ACK_INTERRUPT_ON_EXIT);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_EXIT_CONTROLS);

    // Virtual-interrupt delivery ignores the TPR threshold.
    build(&target, GUEST_A);
    vmcs_write(VMCS_TPR_THRESHOLD, 0x10);
    EXPECT_PASS(&target);
    vmcs_clear_bits(VMCS_PIN_CONTROLS, VMX_PIN_POSTED_INTERRUPTS);
    vmcs_clear_bits(VMCS_PROC_CONTROLS2, VMX_PROC2_VIRTUAL_INTERRUPT_DELIVERY);
    EXPECT_FAIL(&target, SEC_EXEC, VMCS_TPR_THRESHOLD);
}

static void test_cet_state(void) {
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_S_CET, 0xFFFF800000000000 | IA32_S_CET_TRACKER | 1);
    vmcs_write(VMCS_GUEST_SSP, 0xFFFF800012345670);
    vmcs_write(VMCS_GUEST_SSP_TABLE, 0xFFFF800012340000);
    EXPECT_PASS(&target);
    vmcs_set_bits(VMCS_GUEST_S_CET, IA32_S_CET_SUPPRESS);
    EXPECT_FAIL(&target, SEC_GUEST_CR, VMCS_GUEST_S_CET);
    vmcs_write(VMCS_GUEST_S_CET, 1 << 6);
    EXPECT_FAIL(&target, SEC_GUEST_CR, VMCS_GUEST_S_CET);
    vmcs_write(VMCS_GUEST_S_CET, 0);
    vmcs_write(VMCS_GUEST_SSP_TABLE, 0x0000800000000000);
    EXPECT_FAIL(&target, SEC_GUEST_CR, VMCS_GUEST_SSP_TABLE);
    vmcs_write(VMCS_GUEST_SSP_TABLE, 0);
    vmcs_write(VMCS_GUEST_SSP, 0x1002);
    EXPECT_FAIL(&target, SEC_GUEST_RIP, VMCS_GUEST_SSP);

    vmcs_clear_bits(VMCS_ENTRY_CONTROLS, VMX_ENTRY_LOAD_CET_STATE);
    EXPECT_PASS(&target);
    CHECK(!was_read(VMCS_GUEST_SSP));
}

static void test_exit_and_entry_controls(void) {
    // Saving the preemption timer without the timer.
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_EXIT_CONTROLS, VMX_EXIT_SAVE_PREEMPTION_TIMER);
    EXPECT_FAIL(&target, SEC_EXIT, VMCS_EXIT_CONTROLS);

    // With it, as on the boot CPU, which polls the VT-d units.
    vmcs_set_bits(VMCS_PIN_CONTROLS, VMX_PIN_PREEMPTION_TIMER);
    EXPECT_PASS(&target);

    // An MSR-store area that isn't 16-byte aligned.
    build(&target, GUEST_A);
    vmcs_write(VMCS_EXIT_MSR_STORE_COUNT, 1);
    vmcs_write(VMCS_EXIT_MSR_STORE_ADDR, 0x7000 | 0x8);
    EXPECT_FAIL(&target, SEC_EXIT, VMCS_EXIT_MSR_STORE_ADDR);

    // An MSR-load area that runs past MAXPHYADDR.
    build(&target, GUEST_A);
    vmcs_write(VMCS_ENTRY_MSR_LOAD_COUNT, 0x100);
    vmcs_write(VMCS_ENTRY_MSR_LOAD_ADDR, (1ull << TARGET_PHYS_BITS) - 0x800);
    EXPECT_FAIL(&target, SEC_ENTRY, VMCS_ENTRY_MSR_LOAD_COUNT);

    // Entry to SMM from outside SMM.
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_ENTRY_CONTROLS, VMX_ENTRY_TO_SMM);
    EXPECT_FAIL(&target, SEC_ENTRY, VMCS_ENTRY_CONTROLS);

    // Reserved type 1, an NMI with vector 3, an error code into real mode, a
    // 16-byte software interrupt, an error code over 16 bits, reserved bit 12.
    uint32_t hw = VMX_INTR_INFO_VALID | VMX_INTR_TYPE_HW_EXCEPTION << VMX_INTR_INFO_TYPE_SHIFT;
    build(&target, GUEST_A);
    vmcs_write(VMCS_ENTRY_INTR_INFO, VMX_INTR_INFO_VALID | VMX_INTR_TYPE_RESERVED << VMX_INTR_INFO_TYPE_SHIFT);
    EXPECT_FAIL(&target, SEC_ENTRY, VMCS_ENTRY_INTR_INFO);
    build(&target, GUEST_A);
    vmcs_write(VMCS_ENTRY_INTR_INFO, VMX_INTR_INFO_VALID | VMX_INTR_TYPE_NMI << VMX_INTR_INFO_TYPE_SHIFT | 3);
    EXPECT_FAIL(&target, SEC_ENTRY, VMCS_ENTRY_INTR_INFO);
    build(&target, GUEST_C);
    vmcs_write(VMCS_ENTRY_INTR_INFO, hw | VMX_INTR_INFO_ERROR_CODE | 13);
    EXPECT_FAIL(&target, SEC_ENTRY, VMCS_ENTRY_INTR_INFO);
    build(&target, GUEST_A);
    vmcs_write(VMCS_ENTRY_INTR_INFO, VMX_INTR_INFO_VALID | VMX_INTR_TYPE_SW_INTERRUPT << VMX_INTR_INFO_TYPE_SHIFT | 0x80);
    vmcs_write(VMCS_ENTRY_INSTR_LENGTH, 16);
    EXPECT_FAIL(&target, SEC_ENTRY, VMCS_ENTRY_INSTR_LENGTH);
    build(&target, GUEST_A);
    vmcs_write(VMCS_ENTRY_INTR_INFO, hw | VMX_INTR_INFO_ERROR_CODE | 13);
    vmcs_write(VMCS_ENTRY_EXCEPTION_ERROR, 0x10000);
    EXPECT_FAIL(&target, SEC_ENTRY, VMCS_ENTRY_EXCEPTION_ERROR);
    build(&target, GUEST_A);
    vmcs_write(VMCS_ENTRY_INTR_INFO, hw | (1u << 12) | 6);
    EXPECT_FAIL(&target, SEC_ENTRY, VMCS_ENTRY_INTR_INFO);

    // A CPU with IA32_VMX_BASIC bit 56 clear rejects #UD with an error code.
    vmx_caps_t strict = target;
    strict.basic &= ~VMX_BASIC_NO_ERROR_CODE_CHECK;
    build(&strict, GUEST_A);
    vmcs_write(VMCS_ENTRY_INTR_INFO, hw | VMX_INTR_INFO_ERROR_CODE | 6);
    EXPECT_FAIL(&strict, SEC_ENTRY, VMCS_ENTRY_INTR_INFO);
}

static void test_host_state(void) {
    // CR0 without PE, which IA32_VMX_CR0_FIXED0 requires.
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_HOST_CR0, CR0_PE);
    EXPECT_FAIL(&target, SEC_HOST_CR, VMCS_HOST_CR0);

    // EFER with LME but not LMA, for a 64-bit host.
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_HOST_EFER, IA32_EFER_LMA);
    EXPECT_FAIL(&target, SEC_HOST_CR, VMCS_HOST_EFER);

    // PAT entry 0 set to the reserved type 2.
    build(&target, GUEST_A);
    vmcs_write(VMCS_HOST_PAT, (IA32_PAT_RESET_VALUE & ~0xFFull) | 2);
    EXPECT_FAIL(&target, SEC_HOST_CR, VMCS_HOST_PAT);

    // A non-canonical SYSENTER EIP.
    build(&target, GUEST_A);
    vmcs_write(VMCS_HOST_SYSENTER_EIP, 0x0000800000000000);
    EXPECT_FAIL(&target, SEC_HOST_CR, VMCS_HOST_SYSENTER_EIP);

    // CS with RPL 3; TR 0; a non-canonical GS base.
    build(&target, GUEST_A);
    vmcs_write(VMCS_HOST_CS_SEL, 0x0B);
    EXPECT_FAIL(&target, SEC_HOST_SEG, VMCS_HOST_CS_SEL);
    build(&target, GUEST_A);
    vmcs_write(VMCS_HOST_TR_SEL, 0);
    EXPECT_FAIL(&target, SEC_HOST_SEG, VMCS_HOST_TR_SEL);
    build(&target, GUEST_A);
    vmcs_write(VMCS_HOST_GS_BASE, 0xFFFF7FFF80011000);
    EXPECT_FAIL(&target, SEC_HOST_SEG, VMCS_HOST_GS_BASE);

    // "load IA32_EFER" is off too, so the EFER rule doesn't fire first.
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_EXIT_CONTROLS, VMX_EXIT_HOST_ADDRESS_SPACE_SIZE | VMX_EXIT_LOAD_EFER);
    EXPECT_FAIL(&target, SEC_HOST_SIZE, VMCS_EXIT_CONTROLS);

    // CR4.PAE clear, and a non-canonical RIP, for a 64-bit host.
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_HOST_CR4, CR4_PAE);
    EXPECT_FAIL(&target, SEC_HOST_SIZE, VMCS_HOST_CR4);
    build(&target, GUEST_A);
    vmcs_write(VMCS_HOST_RIP, 0x00FFFFFF80001000);
    EXPECT_FAIL(&target, SEC_HOST_SIZE, VMCS_HOST_RIP);
}

static void test_guest_registers(void) {
    // CR0.PG without PE, which unrestricted guest doesn't excuse.
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_GUEST_CR0, CR0_PE);
    EXPECT_FAIL(&target, SEC_GUEST_CR, VMCS_GUEST_CR0);

    // CR4 without VMXE, which IA32_VMX_CR4_FIXED0 requires.
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_GUEST_CR4, CR4_VMXE);
    EXPECT_FAIL(&target, SEC_GUEST_CR, VMCS_GUEST_CR4);

    // CR4.PCIDE outside IA-32e mode.
    build(&target, GUEST_C);
    vmcs_set_bits(VMCS_GUEST_CR4, CR4_PCIDE);
    EXPECT_FAIL(&target, SEC_GUEST_CR, VMCS_GUEST_CR4);

    // DEBUGCTL reserved bit 3; DR7 bit 32.
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_DEBUGCTL, 1u << 3);
    EXPECT_FAIL(&target, SEC_GUEST_CR, VMCS_GUEST_DEBUGCTL);
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_GUEST_DR7, 1ull << 32);
    EXPECT_FAIL(&target, SEC_GUEST_CR, VMCS_GUEST_DR7);

    // PAT entry 7 set to 8.
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_PAT, (IA32_PAT_RESET_VALUE & ~(0xFFull << 56)) | (8ull << 56));
    EXPECT_FAIL(&target, SEC_GUEST_CR, VMCS_GUEST_PAT);

    // "IA-32e mode guest" with EFER.LMA 0; EFER.LMA without LME under paging.
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_EFER, IA32_EFER_LME);
    EXPECT_FAIL(&target, SEC_GUEST_CR, VMCS_GUEST_EFER);
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_EFER, IA32_EFER_LMA);
    EXPECT_FAIL(&target, SEC_GUEST_CR, VMCS_GUEST_EFER);
}

static void test_guest_segments(void) {
    // A 64-bit CS with D/B set.
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_GUEST_CS_AR, VMX_AR_DB);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_CS_AR);

    // TR as a busy 16-bit TSS in IA-32e mode; TR unusable; TR TI set.
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_TR_AR, 0x83);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_TR_AR);
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_GUEST_TR_AR, VMX_AR_UNUSABLE);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_TR_AR);
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_TR_SEL, 0x4);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_TR_SEL);

    // SS DPL 3 under a DPL 0 non-conforming CS.
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_GUEST_SS_AR, VMX_AR_DPL_MASK);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_CS_AR);

    // A data segment that isn't accessed.
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_GUEST_DS_AR, VMX_AR_TYPE_ACCESSED);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_DS_AR);

    // Limit bits 31:20 set with G clear; limit bits 11:0 not all 1 with G set.
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_GUEST_ES_AR, VMX_AR_G);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_ES_LIMIT);
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_FS_LIMIT, 0xFFFFF000);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_FS_LIMIT);

    // Real mode with SS DPL 3 (CS DPL 3 too, so the CS rule holds).
    build(&target, GUEST_C);
    vmcs_set_bits(VMCS_GUEST_CS_AR, VMX_AR_DPL_MASK);
    vmcs_set_bits(VMCS_GUEST_SS_AR, VMX_AR_DPL_MASK);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_SS_AR);

    // A non-canonical FS base; a CS base above 4 GiB.
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_FS_BASE, 0x0000800000000000);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_FS_BASE);
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_CS_BASE, 1ull << 32);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_CS_BASE);

    // A usable LDTR that isn't an LDT.
    build(&target, GUEST_B);
    vmcs_write(VMCS_GUEST_LDTR_AR, 0x8B);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_LDTR_AR);

    // With unrestricted guest off, SS RPL must match CS RPL.
    build(&target, GUEST_A);
    vmcs_clear_bits(VMCS_PROC_CONTROLS2, VMX_PROC2_UNRESTRICTED_GUEST);
    vmcs_write(VMCS_GUEST_SS_SEL, 0x33);
    EXPECT_FAIL(&target, SEC_GUEST_SEG, VMCS_GUEST_SS_SEL);
}

static void test_guest_descriptor_tables_rip_rflags(void) {
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_GDTR_LIMIT, 0x10000);
    EXPECT_FAIL(&target, SEC_GUEST_DT, VMCS_GUEST_GDTR_LIMIT);
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_IDTR_BASE, 0x0000800000000000);
    EXPECT_FAIL(&target, SEC_GUEST_DT, VMCS_GUEST_IDTR_BASE);

    // RIP: bits 63:48 unequal in 64-bit mode; above 4 GiB in real mode.
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_RIP, 0x0001000000000000);
    EXPECT_FAIL(&target, SEC_GUEST_RIP, VMCS_GUEST_RIP);
    build(&target, GUEST_C);
    vmcs_write(VMCS_GUEST_RIP, 1ull << 32);
    EXPECT_FAIL(&target, SEC_GUEST_RIP, VMCS_GUEST_RIP);

    // RFLAGS bit 1 clear; VM set in IA-32e mode; an external interrupt into IF 0.
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_RFLAGS, 0);
    EXPECT_FAIL(&target, SEC_GUEST_RIP, VMCS_GUEST_RFLAGS);
    build(&target, GUEST_A);
    vmcs_write(VMCS_ENTRY_INTR_INFO, VMX_INTR_INFO_VALID | VMX_INTR_TYPE_EXTERNAL << VMX_INTR_INFO_TYPE_SHIFT | 0x30);
    EXPECT_FAIL(&target, SEC_GUEST_RIP, VMCS_GUEST_RFLAGS);
}

static void test_guest_non_register_state(void) {
    // Wait-for-SIPI on a CPU whose IA32_VMX_MISC lacks it.
    vmx_caps_t no_sipi = target;
    no_sipi.misc &= ~VMX_MISC_ACTIVITY_WAIT_FOR_SIPI;
    build(&no_sipi, GUEST_B);
    EXPECT_FAIL(&no_sipi, SEC_GUEST_NONREG, VMCS_GUEST_ACTIVITY);

    // An activity state past 3.
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_ACTIVITY, 4);
    EXPECT_FAIL(&target, SEC_GUEST_NONREG, VMCS_GUEST_ACTIVITY);

    // HLT at CPL 3 (SS DPL 3, CS DPL 3 to match).
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_GUEST_CS_AR, VMX_AR_DPL_MASK);
    vmcs_set_bits(VMCS_GUEST_SS_AR, VMX_AR_DPL_MASK);
    vmcs_write(VMCS_GUEST_ACTIVITY, VMX_ACTIVITY_HLT);
    EXPECT_FAIL(&target, SEC_GUEST_NONREG, VMCS_GUEST_SS_AR);

    // An NMI injected into wait-for-SIPI, which blocks every event.
    build(&target, GUEST_B);
    vmcs_write(VMCS_ENTRY_INTR_INFO, VMX_INTR_INFO_VALID | VMX_INTR_TYPE_NMI << VMX_INTR_INFO_TYPE_SHIFT | 2);
    EXPECT_FAIL(&target, SEC_GUEST_NONREG, VMCS_GUEST_ACTIVITY);

    // STI blocking with IF 0.
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_INTERRUPTIBILITY, VMX_INTERRUPTIBILITY_STI);
    EXPECT_FAIL(&target, SEC_GUEST_NONREG, VMCS_GUEST_INTERRUPTIBILITY);

    // STI and MOV SS blocking together.
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_GUEST_RFLAGS, RFLAGS_IF);
    vmcs_write(VMCS_GUEST_INTERRUPTIBILITY, VMX_INTERRUPTIBILITY_STI | VMX_INTERRUPTIBILITY_MOV_SS);
    EXPECT_FAIL(&target, SEC_GUEST_NONREG, VMCS_GUEST_INTERRUPTIBILITY);

    // An NMI injected behind MOV SS blocking.
    build(&target, GUEST_A);
    vmcs_write(VMCS_ENTRY_INTR_INFO, VMX_INTR_INFO_VALID | VMX_INTR_TYPE_NMI << VMX_INTR_INFO_TYPE_SHIFT | 2);
    vmcs_write(VMCS_GUEST_INTERRUPTIBILITY, VMX_INTERRUPTIBILITY_MOV_SS);
    EXPECT_FAIL(&target, SEC_GUEST_NONREG, VMCS_GUEST_INTERRUPTIBILITY);

    // Blocking by SMI outside SMM.
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_INTERRUPTIBILITY, VMX_INTERRUPTIBILITY_SMI);
    EXPECT_FAIL(&target, SEC_GUEST_NONREG, VMCS_GUEST_INTERRUPTIBILITY);

    // Pending debug exceptions: reserved bit 4; TF behind STI without BS.
    build(&target, GUEST_A);
    vmcs_write(VMCS_GUEST_PENDING_DBG, 1u << 4);
    EXPECT_FAIL(&target, SEC_GUEST_NONREG, VMCS_GUEST_PENDING_DBG);
    build(&target, GUEST_A);
    vmcs_set_bits(VMCS_GUEST_RFLAGS, RFLAGS_IF | RFLAGS_TF);
    vmcs_write(VMCS_GUEST_INTERRUPTIBILITY, VMX_INTERRUPTIBILITY_STI);
    EXPECT_FAIL(&target, SEC_GUEST_NONREG, VMCS_GUEST_PENDING_DBG);

    // A VMCS link pointer of 0.
    build(&target, GUEST_A);
    vmcs_write(VMCS_LINK_POINTER, 0);
    EXPECT_FAIL(&target, SEC_GUEST_NONREG, VMCS_LINK_POINTER);
}

static void test_guest_pdptes(void) {
    // A present PDPTE with reserved bit 1 set, and one past MAXPHYADDR.
    build_pae_guest(&target);
    vmcs_set_bits(VMCS_GUEST_PDPTE0, 1u << 1);
    EXPECT_FAIL(&target, SEC_GUEST_PDPTE, VMCS_GUEST_PDPTE0);
    build_pae_guest(&target);
    vmcs_write(VMCS_GUEST_PDPTE1, (1ull << TARGET_PHYS_BITS) | 1);
    EXPECT_FAIL(&target, SEC_GUEST_PDPTE, VMCS_GUEST_PDPTE1);

    // A PDPTE that isn't present isn't checked.
    build_pae_guest(&target);
    vmcs_write(VMCS_GUEST_PDPTE2, 0xFFFFFFFFFFFFFFFE);
    EXPECT_PASS(&target);
}

int main(void) {
    target = caps_from(target_msrs, ARRAY_LEN(target_msrs));
    nested_kvm = caps_from(nested_kvm_msrs, ARRAY_LEN(nested_kvm_msrs));

    test_known_good_states();
    test_allowed_edges();
    test_emulated_exceptions();
    test_execution_controls();
    test_apic_controls();
    test_cet_state();
    test_exit_and_entry_controls();
    test_host_state();
    test_guest_registers();
    test_guest_segments();
    test_guest_descriptor_tables_rip_rflags();
    test_guest_non_register_state();
    test_guest_pdptes();
    return test_result();
}
