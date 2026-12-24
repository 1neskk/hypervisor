#ifndef LIB_BARRIER_H
#define LIB_BARRIER_H

#include <stdbool.h>
#include <stdint.h>

// Where every processor waits for all others. Reusable at once, because a waiter
// looks for a new generation, and the next one can't end without it.
typedef struct {
    uint32_t arrived;
    uint32_t generation;
} barrier_t;

// Returns true to the last of `count` arrivals, at once. The others wait until that
// one calls barrier_release(), and see everything it wrote before.
static inline bool barrier_arrive(barrier_t *barrier, uint32_t count) {
    uint32_t generation = __atomic_load_n(&barrier->generation, __ATOMIC_ACQUIRE);
    if (__atomic_add_fetch(&barrier->arrived, 1, __ATOMIC_ACQ_REL) == count) {
        return true;
    }
    while (__atomic_load_n(&barrier->generation, __ATOMIC_ACQUIRE) == generation) {
        __builtin_ia32_pause();
    }
    return false;
}

static inline void barrier_release(barrier_t *barrier) {
    __atomic_store_n(&barrier->arrived, 0, __ATOMIC_RELAXED);
    __atomic_add_fetch(&barrier->generation, 1, __ATOMIC_RELEASE);
}

#endif // LIB_BARRIER_H
