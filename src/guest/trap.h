#ifndef GUEST_TRAP_H
#define GUEST_TRAP_H

#include <stdbool.h>
#include <stdint.h>
#include "guest/vcpu.h"
#include "status.h"

// Changes to a running guest's EPT. Each one raises the guest's generation, and a
// vCPU whose own is older flushes before it enters the guest again.

// Traps every page of [phys, phys + size), or lets the guest at them again. When it
// returns, no CPU uses the old mapping.
kstatus_t trap_pages(guest_t *guest, uint64_t phys, uint64_t size, bool trapped);

// The running vCPU's part, just before VM entry.
void trap_flush_if_stale(vcpu_t *vcpu);

static inline bool trap_is_stale(const vcpu_t *vcpu) {
    return vcpu->ept_generation != __atomic_load_n(&vcpu->guest->ept_generation, __ATOMIC_ACQUIRE);
}

#endif // GUEST_TRAP_H
