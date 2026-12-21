#ifndef VMX_EXIT_H
#define VMX_EXIT_H

#include <stdbool.h>
#include <stdint.h>

// Numbered as exit qualifications number them.
// SDM Vol. 3C, "Exit Qualification for Control-Register Accesses"
enum {
    GPR_RAX, GPR_RCX, GPR_RDX, GPR_RBX, GPR_RSP, GPR_RBP, GPR_RSI, GPR_RDI,
    GPR_R8, GPR_R9, GPR_R10, GPR_R11, GPR_R12, GPR_R13, GPR_R14, GPR_R15,
    GPR_COUNT,
};

// The guest's registers as vmx_exit_entry pushed them, since VM exits save none.
// RSP's slot only keeps the numbering: its value is in VMCS_GUEST_RSP.
typedef struct {
    uint64_t gpr[GPR_COUNT];
} guest_regs_t;

_Static_assert(sizeof(guest_regs_t) == 128, "exit_entry.asm pushes 16 registers");

// VMCS_HOST_RIP, where every VM exit starts. In exit_entry.asm.
void vmx_exit_entry(void);

// Runs on this CPU's host stack, with interrupts off.
void vmx_exit_handler(guest_regs_t *regs);

// Reports a failed VMRESUME, from the flags it left, and halts.
[[noreturn]] void vmx_resume_failed(bool fail_invalid, bool fail_valid);

#endif // VMX_EXIT_H
