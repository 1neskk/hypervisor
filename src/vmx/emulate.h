#ifndef VMX_EMULATE_H
#define VMX_EMULATE_H

#include <stdbool.h>
#include <stdint.h>
#include "arch/cpuid.h"

// What the exit handlers in exit.c decide when they stand in for an
// instruction of the guest. This file touches no hardware: exit.c reads the
// guest's registers from the VMCS, and does what the functions here return.

// What the guest gets from CPUID, given `cpu`, the CPU's own answer to the same
// leaf and subleaf.
cpuid_regs_t guest_cpuid(uint32_t leaf, uint32_t subleaf, uint64_t guest_cr4, cpuid_regs_t cpu);

// The VM-entry interruption information that delivers a hardware exception to a
// guest with this CR0. `has_error` is whether the exception has an error code in
// protected mode. The result has VMX_INTR_INFO_ERROR_CODE set if the guest gets
// one, and the caller then writes VMCS_ENTRY_EXCEPTION_ERROR too.
uint32_t hw_exception_info(uint8_t vector, bool has_error, uint64_t guest_cr0);

// The guest's registers that decide what a MOV to CR0 does.
typedef struct {
    uint64_t cr0;
    uint64_t cr4;
    uint64_t efer;
    uint32_t cs_ar; // VMX_AR_* format
} guest_mode_t;

typedef enum {
    CR0_WRITE_DONE,       // *out holds the guest's new state
    CR0_WRITE_GP,         // the CPU would raise #GP(0)
    CR0_WRITE_PAE_PAGING, // the CPU would load PDPTEs, which the VMM does not emulate
} cr0_write_t;

typedef struct {
    uint64_t cr0;       // as the guest wrote it, without the bits VMX fixes
    uint64_t efer;      // LMA follows CR0.PG while EFER.LME is set
    bool     flush_tlb;
} guest_cr0_t;

// A MOV to CR0 from the register value `operand`. Writes *out only for
// CR0_WRITE_DONE.
cr0_write_t guest_write_cr0(const guest_mode_t *guest, uint64_t operand, guest_cr0_t *out);

#endif // VMX_EMULATE_H
