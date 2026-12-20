#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "test.h"
#include "arch/msr.h"
#include "vmx/caps.h"
#include "vmx/vmcs.h"

// A fake MSR file for vmx_caps_read(). Reading an MSR the fake CPU doesn't
// have fails the test, as it would raise #GP on hardware.
typedef struct {
    uint32_t index;
    uint64_t value;
} fake_msr_t;

static const fake_msr_t *fake_msrs;
static size_t fake_msr_count;
static uint32_t fake_reads[64];
static size_t fake_read_count;

static uint64_t fake_rdmsr(uint32_t msr) {
    if (fake_read_count < sizeof fake_reads / sizeof fake_reads[0]) {
        fake_reads[fake_read_count++] = msr;
    }
    for (size_t i = 0; i < fake_msr_count; i++) {
        if (fake_msrs[i].index == msr) {
            return fake_msrs[i].value;
        }
    }
    fprintf(stderr, "read of MSR 0x%x, which this CPU doesn't have (#GP on hardware)\n", msr);
    test_failures++;
    return 0;
}

static void use_msrs(const fake_msr_t *msrs, size_t count) {
    fake_msrs = msrs;
    fake_msr_count = count;
    fake_read_count = 0;
}

static bool was_read(uint32_t msr) {
    for (size_t i = 0; i < fake_read_count; i++) {
        if (fake_reads[i] == msr) {
            return true;
        }
    }
    return false;
}

// A capability MSR for one 32-bit control word.
#define ctl_msr(must_be_1, may_be_1) ((uint64_t)(may_be_1) << 32 | (uint32_t)(must_be_1))

#define BASIC(revision, size, mem_type) \
    ((uint64_t)(revision) | (uint64_t)(size) << VMX_BASIC_REGION_SIZE_SHIFT | (uint64_t)(mem_type) << VMX_BASIC_MEM_TYPE_SHIFT)

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

// A CPU that allows everything the design asks for, with the TRUE MSRs. The
// plain control MSRs hold different values (the default1 class forced to 1), so
// a test can tell which ones were used.
static const fake_msr_t full_cpu[] = {
    {IA32_VMX_BASIC, BASIC(0x4, 0x1000, VMX_MEM_TYPE_WB) | VMX_BASIC_INS_OUTS_INFO | VMX_BASIC_TRUE_CTLS},
    {IA32_VMX_PINBASED_CTLS,       ctl_msr(VMX_PIN_DEFAULT1,   0x000000FF)},
    {IA32_VMX_PROCBASED_CTLS,      ctl_msr(VMX_PROC_DEFAULT1,  0xFFFFFFFE)},
    {IA32_VMX_EXIT_CTLS,           ctl_msr(VMX_EXIT_DEFAULT1,  0xFFFFFFFF)},
    {IA32_VMX_ENTRY_CTLS,          ctl_msr(VMX_ENTRY_DEFAULT1, 0xFFFFFFFF)},
    {IA32_VMX_TRUE_PINBASED_CTLS,  ctl_msr(0x00000016, 0x000000FF)},
    {IA32_VMX_TRUE_PROCBASED_CTLS, ctl_msr(0x04006172, 0xFFFFFFFE)}, // CR3-load and CR3-store exiting may be 0
    {IA32_VMX_TRUE_EXIT_CTLS,      ctl_msr(0x00036DFB, 0xFFFFFFFF)}, // "save debug controls" may be 0
    {IA32_VMX_TRUE_ENTRY_CTLS,     ctl_msr(0x000011FB, 0xFFFFFFFF)},
    {IA32_VMX_PROCBASED_CTLS2,     ctl_msr(0, 0xFFFFFFFF)},
    {IA32_VMX_PROCBASED_CTLS3,     VMX_PROC3_IPI_VIRTUALIZATION},
    {IA32_VMX_MISC,                0x5 | VMX_MISC_ACTIVITY_HLT | VMX_MISC_ACTIVITY_SHUTDOWN | VMX_MISC_ACTIVITY_WAIT_FOR_SIPI},
    {IA32_VMX_CR0_FIXED0,          0x80000021},
    {IA32_VMX_CR0_FIXED1,          0xFFFFFFFF},
    {IA32_VMX_CR4_FIXED0,          0x00002000},
    {IA32_VMX_CR4_FIXED1,          0x00F7FFFF},
    {IA32_VMX_EPT_VPID_CAP,        VMX_EPT_WALK_LENGTH_4 | VMX_EPT_MEM_TYPE_WB | VMX_EPT_PAGE_2M | VMX_EPT_PAGE_1G
                                   | VMX_EPT_INVEPT | VMX_EPT_INVEPT_SINGLE_CONTEXT | VMX_EPT_INVEPT_ALL_CONTEXT
                                   | VMX_VPID_INVVPID | VMX_VPID_INVVPID_SINGLE_CONTEXT | VMX_VPID_INVVPID_ALL_CONTEXT},
    {IA32_VMX_VMFUNC,              0x1},
};

// An early VMX CPU: no TRUE MSRs, no secondary or tertiary controls, so no
// EPT. Only the MSRs every VMX CPU has exist.
static const fake_msr_t old_cpu[] = {
    {IA32_VMX_BASIC,          BASIC(0xD, 0x400, VMX_MEM_TYPE_WB)},
    {IA32_VMX_PINBASED_CTLS,  ctl_msr(VMX_PIN_DEFAULT1, 0x0000003F)},
    {IA32_VMX_PROCBASED_CTLS, ctl_msr(VMX_PROC_DEFAULT1, 0x7FFDFFFE)}, // no "activate secondary/tertiary controls"
    {IA32_VMX_EXIT_CTLS,      ctl_msr(VMX_EXIT_DEFAULT1, 0x0003FFFF)},
    {IA32_VMX_ENTRY_CTLS,     ctl_msr(VMX_ENTRY_DEFAULT1, 0x00003FFF)},
    {IA32_VMX_MISC,           0x5},
    {IA32_VMX_CR0_FIXED0,     0x80000021},
    {IA32_VMX_CR0_FIXED1,     0xFFFFFFFF},
    {IA32_VMX_CR4_FIXED0,     0x00002000},
    {IA32_VMX_CR4_FIXED1,     0x000027FF},
};

// Secondary controls without EPT or VPID, so IA32_VMX_EPT_VPID_CAP doesn't
// exist, but with VM functions, so IA32_VMX_VMFUNC does.
static const fake_msr_t no_ept_cpu[] = {
    {IA32_VMX_BASIC,           BASIC(0x4, 0x1000, VMX_MEM_TYPE_WB)},
    {IA32_VMX_PINBASED_CTLS,   ctl_msr(VMX_PIN_DEFAULT1, 0x0000007F)},
    {IA32_VMX_PROCBASED_CTLS,  ctl_msr(VMX_PROC_DEFAULT1, 0xFFFDFFFE)}, // secondary, no tertiary
    {IA32_VMX_EXIT_CTLS,       ctl_msr(VMX_EXIT_DEFAULT1, 0x003FFFFF)},
    {IA32_VMX_ENTRY_CTLS,      ctl_msr(VMX_ENTRY_DEFAULT1, 0x0000FFFF)},
    {IA32_VMX_PROCBASED_CTLS2, ctl_msr(0, VMX_PROC2_RDTSCP | VMX_PROC2_VMFUNC)},
    {IA32_VMX_MISC,            0x5},
    {IA32_VMX_CR0_FIXED0,      0x80000021},
    {IA32_VMX_CR0_FIXED1,      0xFFFFFFFF},
    {IA32_VMX_CR4_FIXED0,      0x00002000},
    {IA32_VMX_CR4_FIXED1,      0x000027FF},
    {IA32_VMX_VMFUNC,          0x1},
};

// What this kernel printed when booted in QEMU with KVM (`-accel kvm -cpu
// host`) on an i7-12700K host: KVM's nested VMX, not the bare CPU's. The
// plain control MSRs are left out, since a CPU with the TRUE MSRs doesn't need
// them read.
static const fake_msr_t nested_kvm_12700k[] = {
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

static void test_control_msr_halves(void) {
    vmx_ctl_cap_t cap = vmx_ctl_cap(0x0000FFFF00000016ull, VMX_PIN_DEFAULT1);
    CHECK_EQ(cap.must_be_1, 0x16);
    CHECK_EQ(cap.may_be_1, 0xFFFF);
    CHECK_EQ(cap.default1, VMX_PIN_DEFAULT1);

    CHECK(vmx_ctl_may_be_1(cap, VMX_PIN_EXTERNAL_INTERRUPT_EXITING | VMX_PIN_NMI_EXITING));
    CHECK(!vmx_ctl_may_be_1(cap, 1u << 16));
    CHECK(!vmx_ctl_may_be_1(cap, VMX_PIN_NMI_EXITING | 1u << 16)); // every bit of the mask has to be allowed
    CHECK(vmx_ctl_may_be_0(cap, VMX_PIN_EXTERNAL_INTERRUPT_EXITING));
    CHECK(!vmx_ctl_may_be_0(cap, 1u << 1));
}

static void test_basic_fields(void) {
    uint64_t basic = BASIC(0x12345678, 0x1000, VMX_MEM_TYPE_WB) | VMX_BASIC_TRUE_CTLS;
    CHECK_EQ(vmx_basic_revision(basic), 0x12345678);
    CHECK_EQ(vmx_basic_region_size(basic), 0x1000);
    CHECK_EQ(vmx_basic_mem_type(basic), VMX_MEM_TYPE_WB);

    // Bit 31 is not part of the revision ID.
    CHECK_EQ(vmx_basic_revision(basic | 1ull << 31), 0x12345678);

    CHECK(vmx_basic_usable(basic));
    CHECK(vmx_basic_usable(BASIC(1, 0x400, VMX_MEM_TYPE_WB)));
    CHECK(!vmx_basic_usable(BASIC(1, 0, VMX_MEM_TYPE_WB)));
    CHECK(!vmx_basic_usable(BASIC(1, 0x1001, VMX_MEM_TYPE_WB))); // more than the one page the VMM gives it
    CHECK(!vmx_basic_usable(BASIC(1, 0x1000, VMX_MEM_TYPE_UC)));
    CHECK(!vmx_basic_usable(basic | VMX_BASIC_PHYS_ADDR_32));
}

static void test_control_values(void) {
    // The TRUE primary controls of full_cpu: CR3 exits may be 0, bits 1, 4-6,
    // 8, 13, 14 and 26 of the default1 class may not.
    vmx_ctl_cap_t cap = vmx_ctl_cap(ctl_msr(0x04006172, 0xFFFFFFFE), VMX_PROC_DEFAULT1);
    uint32_t value = 0;

    CHECK_EQ(vmx_ctl_value(cap, VMX_PROC_MSR_BITMAPS | VMX_PROC_SECONDARY_CONTROLS,
                           VMX_PROC_CR3_LOAD_EXITING | VMX_PROC_CR3_STORE_EXITING, &value), KSTATUS_SUCCESS);
    CHECK_EQ(value, 0x04006172u | VMX_PROC_MSR_BITMAPS | VMX_PROC_SECONDARY_CONTROLS);

    // A default1 control the caller doesn't name stays at 1.
    CHECK_EQ(vmx_ctl_value(cap, 0, 0, &value), KSTATUS_SUCCESS);
    CHECK_EQ(value, VMX_PROC_DEFAULT1);

    // Bit 0 has no allowed 1-setting; bit 1 has no allowed 0-setting.
    CHECK_EQ(vmx_ctl_value(cap, 1u << 0, 0, &value), KSTATUS_NOT_SUPPORTED);
    CHECK_EQ(vmx_ctl_value(cap, 0, 1u << 1, &value), KSTATUS_NOT_SUPPORTED);

    CHECK_EQ(vmx_ctl_value(cap, VMX_PROC_HLT_EXITING, VMX_PROC_HLT_EXITING, &value), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(vmx_ctl_value(cap, 0, 0, nullptr), KSTATUS_INVALID_ARGUMENT);

    // From the plain MSR, which reports the whole default1 class as must-be-1,
    // the CR3 exits can't be turned off.
    vmx_ctl_cap_t plain = vmx_ctl_cap(ctl_msr(VMX_PROC_DEFAULT1, 0xFFFFFFFE), VMX_PROC_DEFAULT1);
    CHECK_EQ(vmx_ctl_value(plain, 0, VMX_PROC_CR3_LOAD_EXITING, &value), KSTATUS_NOT_SUPPORTED);

    // A word with no default1 class, like the secondary controls, starts at 0.
    vmx_ctl_cap_t secondary = vmx_ctl_cap(ctl_msr(0, 0xFFFFFFFF), 0);
    CHECK_EQ(vmx_ctl_value(secondary, VMX_PROC2_EPT | VMX_PROC2_UNRESTRICTED_GUEST, 0, &value), KSTATUS_SUCCESS);
    CHECK_EQ(value, VMX_PROC2_EPT | VMX_PROC2_UNRESTRICTED_GUEST);
}

static void test_read_full_cpu(void) {
    vmx_caps_t caps;
    use_msrs(full_cpu, ARRAY_LEN(full_cpu));
    CHECK_EQ(vmx_caps_read(&caps, fake_rdmsr), KSTATUS_SUCCESS);

    // The TRUE MSRs win over the plain ones.
    CHECK_EQ(caps.procbased.must_be_1, 0x04006172);
    CHECK_EQ(caps.exit.must_be_1, 0x00036DFB);
    CHECK_EQ(caps.entry.must_be_1, 0x000011FB);
    CHECK_EQ(caps.procbased.default1, VMX_PROC_DEFAULT1);
    CHECK(!was_read(IA32_VMX_PROCBASED_CTLS));

    CHECK_EQ(caps.procbased2.may_be_1, 0xFFFFFFFF);
    CHECK_EQ(caps.procbased2.default1, 0);
    CHECK_EQ(caps.procbased3, VMX_PROC3_IPI_VIRTUALIZATION);
    CHECK(caps.ept_vpid_cap & VMX_EPT_PAGE_1G);
    CHECK_EQ(caps.vmfunc, 0x1);
    CHECK_EQ(caps.cr0_fixed0, 0x80000021);
    CHECK_EQ(caps.cr4_fixed1, 0x00F7FFFF);

    CHECK_EQ(vmx_caps_missing(&caps), 0);
    for (size_t i = 0; i < vmx_feature_count; i++) {
        CHECK(vmx_feature_supported(&caps, &vmx_features[i]));
    }
}

// Every optional MSR stays unread when the MSRs before it say it doesn't
// exist, and the capabilities it would report read as absent.
static void test_read_old_cpu(void) {
    vmx_caps_t caps;
    use_msrs(old_cpu, ARRAY_LEN(old_cpu));
    CHECK_EQ(vmx_caps_read(&caps, fake_rdmsr), KSTATUS_SUCCESS);

    CHECK(!was_read(IA32_VMX_TRUE_PROCBASED_CTLS));
    CHECK(!was_read(IA32_VMX_PROCBASED_CTLS2));
    CHECK(!was_read(IA32_VMX_PROCBASED_CTLS3));
    CHECK(!was_read(IA32_VMX_EPT_VPID_CAP));
    CHECK(!was_read(IA32_VMX_VMFUNC));

    CHECK_EQ(caps.procbased.must_be_1, VMX_PROC_DEFAULT1);
    CHECK_EQ(caps.procbased2.may_be_1, 0);
    CHECK_EQ(caps.procbased3, 0);
    CHECK_EQ(caps.ept_vpid_cap, 0);

    const vmx_feature_t ept = {"EPT", VMX_FEATURE_PROC2, VMX_PROC2_EPT, false, true};
    const vmx_feature_t cr3_off = {"CR3 off", VMX_FEATURE_PROC, VMX_PROC_CR3_LOAD_EXITING, true, true};
    const vmx_feature_t ipiv = {"IPIv", VMX_FEATURE_PROC3, VMX_PROC3_IPI_VIRTUALIZATION, false, false};
    CHECK(!vmx_feature_supported(&caps, &ept));
    CHECK(!vmx_feature_supported(&caps, &cr3_off));
    CHECK(!vmx_feature_supported(&caps, &ipiv));
    CHECK(vmx_caps_missing(&caps) > 0);
}

static void test_read_cpu_without_ept(void) {
    vmx_caps_t caps;
    use_msrs(no_ept_cpu, ARRAY_LEN(no_ept_cpu));
    CHECK_EQ(vmx_caps_read(&caps, fake_rdmsr), KSTATUS_SUCCESS);

    CHECK(was_read(IA32_VMX_PROCBASED_CTLS2));
    CHECK(!was_read(IA32_VMX_EPT_VPID_CAP));
    CHECK(was_read(IA32_VMX_VMFUNC));
    CHECK_EQ(caps.ept_vpid_cap, 0);
    CHECK_EQ(caps.vmfunc, 0x1);
}

static void test_read_refuses(void) {
    vmx_caps_t caps;
    CHECK_EQ(vmx_caps_read(nullptr, fake_rdmsr), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(vmx_caps_read(&caps, nullptr), KSTATUS_INVALID_ARGUMENT);
}

static void test_read_nested_kvm(void) {
    vmx_caps_t caps;
    use_msrs(nested_kvm_12700k, ARRAY_LEN(nested_kvm_12700k));
    CHECK_EQ(vmx_caps_read(&caps, fake_rdmsr), KSTATUS_SUCCESS);

    CHECK_EQ(vmx_basic_revision(caps.basic), 0x11E57ED0);
    CHECK_EQ(vmx_basic_region_size(caps.basic), 0x1000);
    CHECK(vmx_basic_usable(caps.basic));

    // No "activate tertiary controls", so no IA32_VMX_PROCBASED_CTLS3.
    CHECK(!vmx_ctl_may_be_1(caps.procbased, VMX_PROC_TERTIARY_CONTROLS));
    CHECK(!was_read(IA32_VMX_PROCBASED_CTLS3));

    CHECK_EQ(vmx_caps_missing(&caps), 0);
    for (size_t i = 0; i < vmx_feature_count; i++) {
        bool ipiv = vmx_features[i].kind == VMX_FEATURE_PROC3;
        CHECK(vmx_feature_supported(&caps, &vmx_features[i]) == !ipiv);
    }

    // The primary controls M3 will likely ask for.
    uint32_t value = 0;
    CHECK_EQ(vmx_ctl_value(caps.procbased,
                           VMX_PROC_TSC_OFFSETTING | VMX_PROC_TPR_SHADOW | VMX_PROC_IO_BITMAPS
                           | VMX_PROC_MSR_BITMAPS | VMX_PROC_SECONDARY_CONTROLS,
                           VMX_PROC_HLT_EXITING | VMX_PROC_CR3_LOAD_EXITING | VMX_PROC_CR3_STORE_EXITING,
                           &value), KSTATUS_SUCCESS);
    CHECK_EQ(value, 0x9620617A);
}

// Taking one required feature away from full_cpu leaves exactly one missing.
static void test_missing_counts_required_features(void) {
    vmx_caps_t full;
    use_msrs(full_cpu, ARRAY_LEN(full_cpu));
    CHECK_EQ(vmx_caps_read(&full, fake_rdmsr), KSTATUS_SUCCESS);

    vmx_caps_t caps = full;
    caps.procbased2.may_be_1 &= ~VMX_PROC2_UNRESTRICTED_GUEST;
    CHECK_EQ(vmx_caps_missing(&caps), 1);

    caps = full;
    caps.procbased.must_be_1 |= VMX_PROC_HLT_EXITING; // HLT would always exit
    CHECK_EQ(vmx_caps_missing(&caps), 1);

    caps = full;
    caps.exit.may_be_1 &= ~VMX_EXIT_LOAD_PAT; // half of "save and load IA32_PAT on exit"
    CHECK_EQ(vmx_caps_missing(&caps), 1);

    caps = full;
    caps.basic = BASIC(0x4, 0x1000, VMX_MEM_TYPE_UC);
    CHECK_EQ(vmx_caps_missing(&caps), 1);

    // Optional features don't count.
    caps = full;
    caps.pinbased.may_be_1 &= ~VMX_PIN_POSTED_INTERRUPTS;
    caps.procbased3 = 0;
    caps.ept_vpid_cap &= ~VMX_EPT_PAGE_1G;
    CHECK_EQ(vmx_caps_missing(&caps), 0);
}

// Each entry of the feature table names a real bit of the right width, and
// only control bits can be wanted at 0.
static void test_feature_table(void) {
    CHECK(vmx_feature_count > 0);
    for (size_t i = 0; i < vmx_feature_count; i++) {
        const vmx_feature_t *feature = &vmx_features[i];
        CHECK(feature->name && feature->name[0]);
        CHECK(feature->bit != 0);

        bool control32 = feature->kind == VMX_FEATURE_PIN || feature->kind == VMX_FEATURE_PROC
                         || feature->kind == VMX_FEATURE_PROC2 || feature->kind == VMX_FEATURE_EXIT
                         || feature->kind == VMX_FEATURE_ENTRY;
        if (control32) {
            CHECK(feature->bit <= UINT32_MAX);
        }
        if (feature->want_0) {
            CHECK(control32);
        }
        for (size_t j = 0; j < i; j++) {
            CHECK(strcmp(feature->name, vmx_features[j].name) != 0);
        }
    }
}

// Two reads of one CPU are equal, and a change in any one field, first or last
// included, tells them apart.
static void test_caps_equal(void) {
    vmx_caps_t a, b;
    use_msrs(full_cpu, ARRAY_LEN(full_cpu));
    CHECK_EQ(vmx_caps_read(&a, fake_rdmsr), KSTATUS_SUCCESS);
    CHECK_EQ(vmx_caps_read(&b, fake_rdmsr), KSTATUS_SUCCESS);
    CHECK(vmx_caps_equal(&a, &b));

    b.basic ^= VMX_BASIC_INS_OUTS_INFO;
    CHECK(!vmx_caps_equal(&a, &b));

    b = a;
    b.procbased2.may_be_1 &= ~VMX_PROC2_VPID;
    CHECK(!vmx_caps_equal(&a, &b));

    b = a;
    b.cr4_fixed1 &= ~(1ull << 23);
    CHECK(!vmx_caps_equal(&a, &b));

    b = a;
    b.vmfunc = 0;
    CHECK(!vmx_caps_equal(&a, &b));
}

static void test_feature_control(void) {
    const uint64_t lock = IA32_FEATURE_CONTROL_LOCK;
    const uint64_t in_smx = IA32_FEATURE_CONTROL_VMXON_IN_SMX;
    const uint64_t outside_smx = IA32_FEATURE_CONTROL_VMXON_OUTSIDE_SMX;
    const uint64_t lmce = 1ull << 20; // another bit firmware sets, which must survive
    uint64_t value = 0;

    // Locked with VMXON allowed outside SMX, as OVMF hands it over: no write.
    CHECK_EQ(vmx_feature_control_value(lmce | outside_smx | lock, &value), KSTATUS_SUCCESS);
    CHECK_EQ(value, lmce | outside_smx | lock);

    // Locked with VMXON off outside SMX: nothing short of a reset helps.
    CHECK_EQ(vmx_feature_control_value(lock, &value), KSTATUS_NOT_SUPPORTED);
    CHECK_EQ(vmx_feature_control_value(lock | in_smx, &value), KSTATUS_NOT_SUPPORTED);

    // Unlocked: VMXON outside SMX and the lock, other bits kept.
    CHECK_EQ(vmx_feature_control_value(0, &value), KSTATUS_SUCCESS);
    CHECK_EQ(value, lock | outside_smx);
    CHECK_EQ(vmx_feature_control_value(lmce | in_smx, &value), KSTATUS_SUCCESS);
    CHECK_EQ(value, lmce | in_smx | outside_smx | lock);

    // VMXON allowed but unlocked still needs the lock, or firmware or a guest
    // could turn VMXON off again.
    CHECK_EQ(vmx_feature_control_value(outside_smx, &value), KSTATUS_SUCCESS);
    CHECK_EQ(value, outside_smx | lock);

    CHECK_EQ(vmx_feature_control_value(0, nullptr), KSTATUS_INVALID_ARGUMENT);
}

// The fixed bits of nested_kvm_12700k: CR0 must have PE, NE and PG, CR4 must
// have VMXE, and CR4 bits 12 (LA57), 14, 15 and 19 must be 0.
static void test_cr_fixed_bits(void) {
    const uint64_t cr0_fixed0 = 0x80000021, cr0_fixed1 = 0xFFFFFFFF;
    const uint64_t cr4_fixed0 = 0x00002000, cr4_fixed1 = 0x00F72FFF;

    // A CR0 without NE gets it; every other bit stays.
    CHECK_EQ(vmx_cr_value(0x80010013, cr0_fixed0, cr0_fixed1), 0x80010033);
    // One that already holds them comes back unchanged.
    CHECK_EQ(vmx_cr_value(0x80010033, cr0_fixed0, cr0_fixed1), 0x80010033);
    // CR4 gets VMXE, loses the bits FIXED1 forbids, and keeps the rest.
    CHECK_EQ(vmx_cr_value(0x00000668, cr4_fixed0, cr4_fixed1), 0x00002668);
    CHECK_EQ(vmx_cr_value(0x00081668, cr4_fixed0, cr4_fixed1), 0x00002668);
}

int main(void) {
    test_control_msr_halves();
    test_basic_fields();
    test_control_values();
    test_read_full_cpu();
    test_read_old_cpu();
    test_read_cpu_without_ept();
    test_read_nested_kvm();
    test_read_refuses();
    test_missing_counts_required_features();
    test_feature_table();
    test_caps_equal();
    test_feature_control();
    test_cr_fixed_bits();
    return test_result();
}
