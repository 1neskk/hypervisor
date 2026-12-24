#include <pthread.h>
#include "lib/barrier.h"
#include "test.h"

// Threads meet over and over, as processors do in a world switch.
#define THREADS 4u
#define ROUNDS  20000u

static barrier_t barrier;
static uint32_t  counters[THREADS];
static uint32_t  last_count, mismatches;

static void *meet(void *arg) {
    uint32_t self = (uint32_t)(uintptr_t)arg;
    for (uint32_t round = 1; round <= ROUNDS; round++) {
        counters[self] = round; // no atomics: the barrier orders this
        if (barrier_arrive(&barrier, THREADS)) {
            last_count++;
            for (uint32_t i = 0; i < THREADS; i++) {
                mismatches += counters[i] != round;
            }
            barrier_release(&barrier);
        }
    }
    return nullptr;
}

int main(void) {
    pthread_t threads[THREADS];
    for (uintptr_t i = 0; i < THREADS; i++) {
        CHECK_EQ(pthread_create(&threads[i], nullptr, meet, (void *)i), 0);
    }
    for (uint32_t i = 0; i < THREADS; i++) {
        CHECK_EQ(pthread_join(threads[i], nullptr), 0);
    }
    CHECK_EQ(last_count, ROUNDS); // one last arrival per meeting
    CHECK_EQ(mismatches, 0);
    return test_result();
}
