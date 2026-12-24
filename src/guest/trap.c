#include "guest/trap.h"
#include "guest/interrupt.h"
#include "lib/spinlock.h"
#include "panic.h"
#include "vmx/ept.h"
#include "vmx/instr.h"
#include "vmx/vmcs.h"

static spinlock_t ept_lock;

// A CPU outside the guest flushes on its way in, so only the others need a kick.
static void flush_all(guest_t *guest) {
    uint32_t generation = __atomic_add_fetch(&guest->ept_generation, 1, __ATOMIC_SEQ_CST);
    for (uint32_t i = 0; i < percpu_count(); i++) {
        percpu_t *cpu = percpu_get(i);
        vcpu_t *vcpu = cpu->vcpus[guest->id];
        if (!vcpu || cpu == this_cpu()) {
            continue;
        }
        interrupt_kick(cpu);
        while (__atomic_load_n(&cpu->in_guest, __ATOMIC_SEQ_CST)
               && __atomic_load_n(&vcpu->ept_generation, __ATOMIC_ACQUIRE) != generation) {
            __builtin_ia32_pause();
        }
    }
}

kstatus_t trap_pages(guest_t *guest, uint64_t phys, uint64_t size, bool trapped) {
    kstatus_t status = KSTATUS_SUCCESS;
    spin_lock(&ept_lock);
    for (uint64_t at = phys & ~PAGE_MASK; at < phys + size && kstatus_succeeded(status); at += PAGE_SIZE) {
        status = ept_set_trapped(&guest->ept, at, trapped);
    }
    flush_all(guest);
    spin_unlock(&ept_lock);
    return status;
}

void trap_flush_if_stale(vcpu_t *vcpu) {
    uint32_t generation = __atomic_load_n(&vcpu->guest->ept_generation, __ATOMIC_SEQ_CST);
    if (vcpu->ept_generation == generation) {
        return;
    }
    if (kstatus_failed(vmx_invept(VMX_INVEPT_SINGLE_CONTEXT, vcpu->guest->eptp))) {
        panic("[ept] INVEPT failed, so the guest could use an old mapping");
    }
    __atomic_store_n(&vcpu->ept_generation, generation, __ATOMIC_RELEASE);
}
