#ifndef VMX_EMULATE_H
#define VMX_EMULATE_H

#include <stdbool.h>
#include <stdint.h>
#include "arch/cpuid.h"

// Decides what an emulated guest instruction does. Touches no hardware: exit.c
// reads the VMCS and carries out the result.

// cpu is the CPU's own answer to the same leaf and subleaf.
cpuid_regs_t guest_cpuid(uint32_t leaf, uint32_t subleaf, uint64_t guest_cr4, cpuid_regs_t cpu);

// VM-entry interruption information. has_error: the exception has an error code
// in protected mode. If the result has VMX_INTR_INFO_ERROR_CODE set, the caller
// also writes VMCS_ENTRY_EXCEPTION_ERROR.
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
    CR0_WRITE_PAE_PAGING, // the CPU would load PDPTEs, which the VMM doesn't emulate
} cr0_write_t;

typedef struct {
    uint64_t cr0;       // as the guest wrote it, without the bits VMX fixes
    uint64_t efer;      // LMA follows CR0.PG while EFER.LME is set
    bool     flush_tlb;
} guest_cr0_t;

// Writes *out only for CR0_WRITE_DONE.
cr0_write_t guest_write_cr0(const guest_mode_t *guest, uint64_t operand, guest_cr0_t *out);

#endif // VMX_EMULATE_H
