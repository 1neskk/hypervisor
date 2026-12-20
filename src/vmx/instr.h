#ifndef VMX_INSTR_H
#define VMX_INSTR_H

// Every VMX instruction the VMM executes, one wrapper each, each returning
// kstatus_t.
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
#include "serial.h"
#include "status.h"
#include "vmx/vmcs.h"

// Turns the flags a VMX instruction left into a status, and reports a failure
// on serial. On VMfailValid it reads the error number with VMREAD, which
// succeeds then: VMfailValid means there is a current VMCS, and the error field
// is always readable. That read is the only VMREAD so far, and it checks its own
// flags here instead of in a wrapper that would report through this function.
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

#endif // VMX_INSTR_H
