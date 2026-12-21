#include "console.h"
#include <stdint.h>
#include "arch/cpuid.h"

// About a second of PAUSEs on the target (a PAUSE takes on the order of 100
// cycles there), several times the longest report.
#define CONSOLE_SPIN_LIMIT (1u << 24)

// 1 + the APIC ID of the CPU that holds the lock, 0 while it is free.
static uint32_t owner;
// How many levels the owner holds. Only the owner touches it.
static uint32_t depth;

static uint32_t me(void) {
    return cpuid_apic_id() + 1;
}

void console_lock(void) {
    uint32_t self = me();
    if (__atomic_load_n(&owner, __ATOMIC_ACQUIRE) == self) {
        depth++;
        return;
    }

    for (uint32_t spins = 0;; spins++) {
        uint32_t expected = 0;
        if (__atomic_compare_exchange_n(&owner, &expected, self, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            break;
        }
        if (spins == CONSOLE_SPIN_LIMIT) {
            // The owner halted with it, or is stuck: take it anyway.
            __atomic_store_n(&owner, self, __ATOMIC_SEQ_CST);
            break;
        }
        __builtin_ia32_pause();
    }
    depth = 1;
}

void console_unlock(void) {
    if (__atomic_load_n(&owner, __ATOMIC_RELAXED) != me()) {
        return; // taken over: the new owner releases it
    }
    if (--depth == 0) {
        __atomic_store_n(&owner, 0, __ATOMIC_RELEASE);
    }
}

void console_release(void) {
    if (__atomic_load_n(&owner, __ATOMIC_RELAXED) == me()) {
        depth = 0;
        __atomic_store_n(&owner, 0, __ATOMIC_RELEASE);
    }
}
