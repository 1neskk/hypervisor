#ifndef VMX_INSTR_H
#define VMX_INSTR_H

// One wrapper per VMX instruction, except VMRESUME, which exit_entry.asm runs
// with the guest's registers loaded. CF = 1 is VMfailInvalid (no current VMCS),
// ZF = 1 VMfailValid (the VMCS has an error number). SDM Vol. 3C, "Conventions"

#include <stdbool.h>
#include <stdint.h>
#include "panic.h"
#include "serial.h"
#include "status.h"
#include "vmx/vmcs.h"

// VMfailValid means there is a current VMCS, so the error field is readable. It
// isn't read through vmx_vmread(), which reports through this function.
static inline kstatus_t vmx_check(const char *instruction, bool fail_invalid, bool fail_valid) {
    if (fail_invalid) {
        puts("[vmx] ERROR: ");
        puts(instruction);
        puts(" failed: VMfailInvalid.\n");
        return KSTATUS_VMX_FAIL_INVALID;
    }
    if (!fail_valid) {
        return KSTATUS_SUCCESS;
    }

    uint64_t error = 0;
    bool read_failed;
    __asm__ volatile("vmread %[field], %[error]"
                     : [error] "=rm"(error), "=@ccbe"(read_failed)
                     : [field] "r"((uint64_t)VMCS_VM_INSTRUCTION_ERROR)
                     : "memory", "cc");
    puts("[vmx] ERROR: ");
    puts(instruction);
    puts(" failed: VMfailValid, VM-instruction error ");
    if (read_failed) {
        puts("unreadable.\n");
    } else {
        putdec(error);
        puts(".\n");
    }
    return KSTATUS_VMX_FAIL_VALID;
}

// The region is 4 KiB aligned, write-back, and starts with the VMCS revision ID.
// #UD without CR4.VMXE, #GP without IA32_FEATURE_CONTROL or the VMX-fixed bits.
// SDM Vol. 3C, "Enabling and Entering VMX Operation"
static inline kstatus_t vmx_vmxon(uint64_t region_phys) {
    bool fail_invalid, fail_valid;
    __asm__ volatile("vmxon %[region]"
                     : "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     : [region] "m"(region_phys)
                     : "memory", "cc");
    return vmx_check("VMXON", fail_invalid, fail_valid);
}

// Flushes the VMCS to memory. The next VM entry with it has to be VMLAUNCH.
// SDM Vol. 3C, "VMCLEAR—Clear Virtual-Machine Control Structure"
static inline kstatus_t vmx_vmclear(uint64_t vmcs_phys) {
    bool fail_invalid, fail_valid;
    __asm__ volatile("vmclear %[vmcs]"
                     : "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     : [vmcs] "m"(vmcs_phys)
                     : "memory", "cc");
    return vmx_check("VMCLEAR", fail_invalid, fail_valid);
}

// Makes this the VMCS that VMREAD, VMWRITE, VMLAUNCH and VMRESUME use.
// SDM Vol. 3C, "VMPTRLD—Load Pointer to Virtual-Machine Control Structure"
static inline kstatus_t vmx_vmptrld(uint64_t vmcs_phys) {
    bool fail_invalid, fail_valid;
    __asm__ volatile("vmptrld %[vmcs]"
                     : "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     : [vmcs] "m"(vmcs_phys)
                     : "memory", "cc");
    return vmx_check("VMPTRLD", fail_invalid, fail_valid);
}

// A field the CPU doesn't have fails with VM-instruction error 12.
// SDM Vol. 3C, "VMREAD—Read Field from Virtual-Machine Control Structure"
static inline kstatus_t vmx_vmread(uint32_t field, uint64_t *value) {
    bool fail_invalid, fail_valid;
    uint64_t read = 0;
    __asm__ volatile("vmread %[field], %[read]"
                     : [read] "=r"(read), "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     : [field] "r"((uint64_t)field)
                     : "memory", "cc");
    *value = read;
    return vmx_check("VMREAD", fail_invalid, fail_valid);
}

// Read-only fields fail with VM-instruction error 13.
// SDM Vol. 3C, "VMWRITE—Write Field to Virtual-Machine Control Structure"
static inline kstatus_t vmx_vmwrite(uint32_t field, uint64_t value) {
    bool fail_invalid, fail_valid;
    __asm__ volatile("vmwrite %[value], %[field]"
                     : "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     : [field] "r"((uint64_t)field), [value] "rm"(value)
                     : "memory", "cc");
    return vmx_check("VMWRITE", fail_invalid, fail_valid);
}

// Returns only when a check on the controls or host state fails. Bad guest state
// is a VM exit instead, with bit 31 of the exit reason set.
// SDM Vol. 3C, "VMLAUNCH/VMRESUME—Launch/Resume Virtual Machine"
static inline kstatus_t vmx_vmlaunch(void) {
    bool fail_invalid, fail_valid;
    __asm__ volatile("vmlaunch"
                     : "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     :
                     : "memory", "cc");
    return vmx_check("VMLAUNCH", fail_invalid, fail_valid);
}

// Drops guest-physical and combined translations. type is VMX_INVEPT_*, and eptp
// matters for a single context only.
// SDM Vol. 3C, "INVEPT—Invalidate Translations Derived from EPT"
static inline kstatus_t vmx_invept(uint64_t type, uint64_t eptp) {
    struct {
        uint64_t eptp;
        uint64_t reserved;
    } descriptor = {eptp, 0};
    bool fail_invalid, fail_valid;
    __asm__ volatile("invept %[descriptor], %[type]"
                     : "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     : [descriptor] "m"(descriptor), [type] "r"(type)
                     : "memory", "cc");
    return vmx_check("INVEPT", fail_invalid, fail_valid);
}

// Drops linear and combined translations. type is VMX_INVVPID_*.
// SDM Vol. 3C, "INVVPID—Invalidate Translations Based on VPID"
static inline kstatus_t vmx_invvpid(uint64_t type, uint16_t vpid, uint64_t linear) {
    struct {
        uint64_t vpid; // bits 63:16 must be 0
        uint64_t linear;
    } descriptor = {vpid, linear};
    bool fail_invalid, fail_valid;
    __asm__ volatile("invvpid %[descriptor], %[type]"
                     : "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     : [descriptor] "m"(descriptor), [type] "r"(type)
                     : "memory", "cc");
    return vmx_check("INVVPID", fail_invalid, fail_valid);
}

// For fields that every VMCS here has. A failure is a VMM bug, so these panic
// instead of returning a status.
static inline uint64_t vmcs_read(uint32_t field) {
    uint64_t value;
    if (kstatus_failed(vmx_vmread(field, &value))) {
        kv("[vmx] ERROR: VMREAD failed on field ", field);
        panic("[vmx] VMREAD failed");
    }
    return value;
}

static inline void vmcs_write(uint32_t field, uint64_t value) {
    if (kstatus_failed(vmx_vmwrite(field, value))) {
        kv("[vmx] ERROR: VMWRITE failed on field ", field);
        panic("[vmx] VMWRITE failed");
    }
}

#endif // VMX_INSTR_H
