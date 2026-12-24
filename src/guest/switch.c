#include "guest/switch.h"
#include "arch/clock.h"
#include "arch/tsc.h"
#include "guest/guest1.h"
#include "guest/interrupt.h"
#include "guest/state.h"
#include "lib/barrier.h"
#include "lib/spinlock.h"
#include "panic.h"
#include "vmx/instr.h"
#include "vmx/vmcs.h"

typedef enum {
    SWITCH_IDLE,
    SWITCH_REQUESTED, // every processor has to join
    SWITCH_LEAVING,   // the other guest may run, but some processor isn't done yet
} switch_phase_t;

static uint32_t  phase; // switch_phase_t. Use __atomic
static barrier_t barrier;
static uint32_t  done;  // processors through the switch. Use __atomic
static bool      boots; // this switch starts guest 1 from scratch
static uint64_t  requested_tsc;
static uint64_t  back_at; // host TSC, or 0 for no limit

static spinlock_t     stats_lock;
static switch_stats_t stats;

static bool all_launched(void) {
    for (uint32_t i = 0; i < percpu_count(); i++) {
        if (!__atomic_load_n(&percpu_get(i)->guest_launched, __ATOMIC_ACQUIRE)) {
            return false;
        }
    }
    return true;
}

kstatus_t switch_request(uint64_t limit_ms) {
    if (!guest1_exists()) {
        return KSTATUS_NOT_FOUND;
    }
    if (!all_launched()) {
        return KSTATUS_PERMISSION_DENIED;
    }
    uint32_t expected = SWITCH_IDLE;
    while (!__atomic_compare_exchange_n(&phase, &expected, SWITCH_REQUESTED, false, __ATOMIC_SEQ_CST,
                                        __ATOMIC_ACQUIRE)) {
        if (expected == SWITCH_REQUESTED) {
            return KSTATUS_SUCCESS; // another processor just asked for the same
        }
        expected = SWITCH_IDLE;
        __builtin_ia32_pause();
    }
    requested_tsc = rdtsc();
    back_at = limit_ms ? requested_tsc + limit_ms * (clock_rates()->tsc_hz / 1000) : 0;
    for (uint32_t i = 0; i < percpu_count(); i++) {
        interrupt_kick(percpu_get(i));
    }
    return KSTATUS_SUCCESS;
}

bool switch_pending(void) {
    return __atomic_load_n(&phase, __ATOMIC_SEQ_CST) == SWITCH_REQUESTED;
}

static void record(uint64_t ticks) {
    spin_lock(&stats_lock);
    stats.count++;
    stats.last = ticks;
    stats.longest = ticks > stats.longest ? ticks : stats.longest;
    stats.sum += ticks;
    spin_unlock(&stats_lock);
}

// Keeps what the VMCS holds. SDM Vol. 3C, "VMCLEAR—Clear Virtual-Machine Control
// Structure"
static void clear_vmcs(vcpu_t *vcpu) {
    if (kstatus_failed(vmx_vmclear(vcpu->vmcs_phys))) {
        panic("[switch] VMCLEAR failed");
    }
    vcpu->launched = false;
}

// No guest code runs between the two barriers, so a guest's clock can stop at the
// first and go on at the second without any processor seeing it go back.
void switch_join(guest_regs_t *regs) {
    percpu_t *cpu = this_cpu();
    uint32_t count = percpu_count();
    vcpu_t *from = cpu->current;
    vcpu_t *to = cpu->vcpus[from->guest->id == GUEST_0 ? GUEST_1 : GUEST_0];

    // Before the barrier: hyperthreads share some MSRs, so one must not load the other
    // guest's value until its sibling has saved this one's.
    state_save(&from->state, regs);
    if (barrier_arrive(&barrier, count)) {
        from->guest->frozen_tsc = rdtsc() + from->guest->tsc_offset;
        boots = to->guest->id == GUEST_1 && guest1_load();
        barrier_release(&barrier);
    }

    if (boots) {
        state_reset(&to->state);
        // An entry that failed may have left either launch state behind.
        clear_vmcs(to);
    }
    if (kstatus_failed(vmx_vmptrld(to->vmcs_phys))) {
        panic("[switch] VMPTRLD failed");
    }
    cpu->current = to;
    state_load(&to->state, &from->state, regs);
    if (boots) {
        guest1_start_vcpu(to, regs);
    }

    if (barrier_arrive(&barrier, count)) {
        to->guest->tsc_offset = to->guest->frozen_tsc - rdtsc();
        __atomic_store_n(&phase, SWITCH_LEAVING, __ATOMIC_SEQ_CST);
        barrier_release(&barrier);
    }
    vmcs_write(VMCS_TSC_OFFSET, vcpu_tsc_offset(to));
    to->timer_changed = true; // the physical timer is still set for the other guest

    // The last one reads what the next request changes, so that has to wait for it.
    if (__atomic_add_fetch(&done, 1, __ATOMIC_ACQ_REL) == count) {
        __atomic_store_n(&done, 0, __ATOMIC_RELAXED);
        if (!boots) {
            record(rdtsc() - requested_tsc);
        }
        __atomic_store_n(&phase, SWITCH_IDLE, __ATOMIC_SEQ_CST);
    }
}

void switch_check_limit(void) {
    if (this_vcpu()->guest->id == GUEST_1 && back_at && rdtsc() > back_at) {
        (void)kstatus_failed(switch_request(0));
    }
}

switch_stats_t switch_stats(bool clear) {
    while (__atomic_load_n(&phase, __ATOMIC_ACQUIRE) == SWITCH_LEAVING) {
        __builtin_ia32_pause(); // the last processor still has to count this switch
    }
    spin_lock(&stats_lock);
    switch_stats_t now = stats;
    if (clear) {
        stats = (switch_stats_t){0};
    }
    spin_unlock(&stats_lock);
    return now;
}
