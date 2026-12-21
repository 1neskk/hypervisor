#ifndef VMX_EXIT_H
#define VMX_EXIT_H

#include <stdbool.h>
#include <stdint.h>

// The general-purpose registers, numbered as exit qualifications and the
// VM-exit instruction-information field number them (SDM Vol. 3C, "Exit
// Qualification for Control-Register Accesses").
enum {
    GPR_RAX, GPR_RCX, GPR_RDX, GPR_RBX, GPR_RSP, GPR_RBP, GPR_RSI, GPR_RDI,
    GPR_R8, GPR_R9, GPR_R10, GPR_R11, GPR_R12, GPR_R13, GPR_R14, GPR_R15,
    GPR_COUNT,
};

// The guest's general-purpose registers while an exit handler runs, as
// vmx_exit_entry pushed them on the host stack. VM exits save none of them:
// they still hold the guest's values when the exit begins. RSP is the
// exception, which the VMCS holds (VMCS_GUEST_RSP); its slot here only keeps
// the numbering and is not read back.
typedef struct {
    uint64_t gpr[GPR_COUNT];
} guest_regs_t;

_Static_assert(sizeof(guest_regs_t) == 128, "exit_entry.asm pushes 16 registers");

// Where every VM exit starts: VMCS_HOST_RIP. It saves the guest's registers,
// calls vmx_exit_handler() and resumes the guest. exit_entry.asm.
void vmx_exit_entry(void);

// Handles one VM exit on this CPU. Called from vmx_exit_entry on this CPU's
// host stack, with interrupts off.
void vmx_exit_handler(guest_regs_t *regs);

// Reports a VMRESUME that failed, with the flags it left, and halts.
[[noreturn]] void vmx_resume_failed(bool fail_invalid, bool fail_valid);

#endif // VMX_EXIT_H
