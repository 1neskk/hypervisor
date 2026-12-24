#ifndef GUEST_STATE_H
#define GUEST_STATE_H

#include <stdint.h>
#include "status.h"
#include "vmx/exit.h"

// The registers a VMCS doesn't hold. The VMM leaves a guest's own in place while it
// runs, so only the world switch saves and loads them.

#define SWITCHED_MSR_COUNT 14

typedef struct {
    guest_regs_t regs;
    uint64_t     cr0_cache_bits;
    uint64_t     cr2, dr0, dr1, dr2, dr3, dr6, xcr0;
    uint64_t     msrs[SWITCHED_MSR_COUNT];
    void        *xsave; // every component the CPU supports in XCR0
} vcpu_state_t;

// Runs once, on the boot CPU. KSTATUS_NOT_SUPPORTED on a CPU without XSAVE.
kstatus_t state_init(void);

// Runs once on every processor, because P-cores and E-cores can differ in their MSRs.
void state_init_cpu(void);

// Allocates what the state points at.
kstatus_t state_new(vcpu_state_t *state);

// The state after a reset.
void state_reset(vcpu_state_t *state);

// Saves this processor's registers, while the guest's VMCS is the current one. regs are
// the guest's GPRs, as the exit saved them.
void state_save(vcpu_state_t *state, const guest_regs_t *regs);

// Loads another guest's. `saved` is what state_save() just put away.
void state_load(const vcpu_state_t *state, const vcpu_state_t *saved, guest_regs_t *regs);

#endif // GUEST_STATE_H
