#ifndef GUEST_HYPERCALL_H
#define GUEST_HYPERCALL_H

#include <stdbool.h>
#include "guest/vcpu.h"
#include "vmx/exit.h"

// Does a VMCALL that follows src/hypercall_abi.h. false if this one doesn't.
bool hypercall(vcpu_t *vcpu, guest_regs_t *regs);

#endif // GUEST_HYPERCALL_H
