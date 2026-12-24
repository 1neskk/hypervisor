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

// For the running vCPU. RSP is in the VMCS and the others in regs.
uint64_t guest_gpr(const guest_regs_t *regs, uint32_t gpr);
void set_guest_gpr(guest_regs_t *regs, uint32_t gpr, uint64_t value);

// Moves the guest's RIP past the instruction it emulated.
void skip_bytes(uint64_t length);

// VMCS_HOST_RIP, where every VM exit starts. In exit_entry.asm.
void vmx_exit_entry(void);

// Runs on this CPU's host stack, with interrupts off. Returns whether the VMCS to
// enter has been launched, so that VMRESUME works.
bool vmx_exit_handler(guest_regs_t *regs);

// Reports a failed VM entry, from the flags it left, and halts.
[[noreturn]] void vmx_resume_failed(bool fail_invalid, bool fail_valid);

#endif // VMX_EXIT_H
