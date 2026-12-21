#ifndef VMX_INSTR_H
#define VMX_INSTR_H

// Every VMX instruction the VMM executes, one wrapper each, each returning
// kstatus_t. VMRESUME is the exception: it has to run with the guest's
// registers loaded, so exit_entry.asm executes it and hands its flags to
// vmx_resume_failed() (exit.h).
//
// A VMX instruction reports how it went in RFLAGS (SDM Vol. 3C, "Conventions"):
//   VMsucceed      CF = 0 and ZF = 0.
//   VMfailInvalid  CF = 1. There is no current VMCS, so nothing says why.
//   VMfailValid    ZF = 1. The current VMCS's VM-instruction error field holds
//                  the error number (SDM Vol. 3C, "VM-Instruction Error Field").
// Faults (#UD, #GP) are not failures in this sense: they go through the IDT,
// and the exception report shows them.

#include <stdbool.h>
#include <stdint.h>
#include "panic.h"
#include "serial.h"
#include "status.h"
#include "vmx/vmcs.h"

// Turns the flags a VMX instruction left into a status, and reports a failure
// on serial. On VMfailValid it reads the error number with VMREAD, which
// succeeds then: VMfailValid means there is a current VMCS, and the error field
// is always readable. That read checks its own flags here instead of going
// through vmx_vmread(), which reports through this function.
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

// Enters VMX root operation. `region_phys` is the VMXON region: 4 KiB aligned,
// in write-back memory, starting with this CPU's VMCS revision ID (SDM Vol. 3C,
// "VMXON Region"). VMXON raises #UD unless CR4.VMXE is 1, and #GP unless
// IA32_FEATURE_CONTROL allows it and CR0 and CR4 hold their VMX-fixed bits
// (SDM Vol. 3C, "Enabling and Entering VMX Operation").
static inline kstatus_t vmx_vmxon(uint64_t region_phys) {
    bool fail_invalid, fail_valid;
    __asm__ volatile("vmxon %[region]"
                     : "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     : [region] "m"(region_phys)
                     : "memory", "cc");
    return vmx_check("VMXON", fail_invalid, fail_valid);
}

// Makes the VMCS at `vmcs_phys` inactive and clear: its data goes to memory,
// and the next VM entry with it has to be VMLAUNCH (SDM Vol. 3C, "VMCLEAR—
// Clear Virtual-Machine Control Structure").
static inline kstatus_t vmx_vmclear(uint64_t vmcs_phys) {
    bool fail_invalid, fail_valid;
    __asm__ volatile("vmclear %[vmcs]"
                     : "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     : [vmcs] "m"(vmcs_phys)
                     : "memory", "cc");
    return vmx_check("VMCLEAR", fail_invalid, fail_valid);
}

// Makes the VMCS at `vmcs_phys` this CPU's current VMCS, the one VMREAD,
// VMWRITE, VMLAUNCH and VMRESUME use (SDM Vol. 3C, "VMPTRLD—Load Pointer to
// Virtual-Machine Control Structure").
static inline kstatus_t vmx_vmptrld(uint64_t vmcs_phys) {
    bool fail_invalid, fail_valid;
    __asm__ volatile("vmptrld %[vmcs]"
                     : "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     : [vmcs] "m"(vmcs_phys)
                     : "memory", "cc");
    return vmx_check("VMPTRLD", fail_invalid, fail_valid);
}

// Reads one field of the current VMCS. A field the CPU doesn't have fails with
// VM-instruction error 12 (SDM Vol. 3C, "VMREAD—Read Field from Virtual-Machine
// Control Structure").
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

// Writes one field of the current VMCS (SDM Vol. 3C, "VMWRITE—Write Field to
// Virtual-Machine Control Structure"). Read-only fields fail with error 13.
static inline kstatus_t vmx_vmwrite(uint32_t field, uint64_t value) {
    bool fail_invalid, fail_valid;
    __asm__ volatile("vmwrite %[value], %[field]"
                     : "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     : [field] "r"((uint64_t)field), [value] "rm"(value)
                     : "memory", "cc");
    return vmx_check("VMWRITE", fail_invalid, fail_valid);
}

// Enters the guest the current VMCS describes, for the first time since its
// VMCLEAR (SDM Vol. 3C, "VMLAUNCH/VMRESUME—Launch/Resume Virtual Machine").
// Returns only when VM entry fails its checks on the controls or the host
// state: the guest runs otherwise, and every VM exit starts at VMCS_HOST_RIP.
// A failure on the guest state is a VM exit instead, with bit 31 of the exit
// reason set (SDM Vol. 3C, "VM Entries").
static inline kstatus_t vmx_vmlaunch(void) {
    bool fail_invalid, fail_valid;
    __asm__ volatile("vmlaunch"
                     : "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     :
                     : "memory", "cc");
    return vmx_check("VMLAUNCH", fail_invalid, fail_valid);
}

// Drops the guest-physical and combined translations cached for one EPT, or
// for all of them (SDM Vol. 3C, "INVEPT—Invalidate Translations Derived from
// EPT"). `type` is VMX_INVEPT_*; `eptp` matters for a single context only.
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

// Drops the linear and combined translations cached for one VPID, or for all
// of them (SDM Vol. 3C, "INVVPID—Invalidate Translations Based on VPID").
// `type` is VMX_INVVPID_*.
static inline kstatus_t vmx_invvpid(uint64_t type, uint16_t vpid, uint64_t linear) {
    struct {
        uint64_t vpid; // bits 15:0; the rest must be 0
        uint64_t linear;
    } descriptor = {vpid, linear};
    bool fail_invalid, fail_valid;
    __asm__ volatile("invvpid %[descriptor], %[type]"
                     : "=@ccc"(fail_invalid), "=@ccz"(fail_valid)
                     : [descriptor] "m"(descriptor), [type] "r"(type)
                     : "memory", "cc");
    return vmx_check("INVVPID", fail_invalid, fail_valid);
}

// VMREAD and VMWRITE of fields that every VMCS this VMM builds has, on a CPU
// with a current VMCS. A failure there is a VMM bug, so these panic instead of
// returning a status. The exit handlers use them.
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
