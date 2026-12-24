#ifndef LIB_SPINLOCK_H
#define LIB_SPINLOCK_H

#include <stdint.h>

// For VM-exit handlers. The NMI handler takes none. A holder may wait for other CPUs to
// leave their guests. Lock order: PCI config, IOAPIC or HPET, IRQ table, EPT, VT-d
// queue, frame allocator, a guest's UART, console.
typedef struct {
    uint32_t held;
} spinlock_t;

static inline void spin_lock(spinlock_t *lock) {
    while (__atomic_exchange_n(&lock->held, 1, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&lock->held, __ATOMIC_RELAXED)) {
            __builtin_ia32_pause();
        }
    }
}

static inline void spin_unlock(spinlock_t *lock) {
    __atomic_store_n(&lock->held, 0, __ATOMIC_RELEASE);
}

#endif // LIB_SPINLOCK_H
