#include "vmx/startup.h"
#include <pthread.h>
#include "test.h"

static void test_order(void) {
    vcpu_events_t events = {0};
    CHECK(!events_pending(&events));

    events_post_init(&events);
    CHECK(events_pending(&events));
    events_post_sipi(&events, 0x9F);
    vcpu_events_taken_t taken = events_take(&events);
    CHECK(taken.init && taken.sipi && !taken.nmi);
    CHECK_EQ(taken.vector, 0x9F);
    CHECK(!events_pending(&events));

    // Linux sends the SIPI twice. The target may take the first in between or not.
    events_post_sipi(&events, 0x12);
    events_post_sipi(&events, 0x34);
    taken = events_take(&events);
    CHECK(!taken.init && taken.sipi);
    CHECK_EQ(taken.vector, 0x12);
    events_post_sipi(&events, 0x34);
    CHECK_EQ(events_take(&events).vector, 0x34);

    // Vector 0 is a SIPI too.
    events_post_sipi(&events, 0);
    CHECK(events_pending(&events));
    CHECK(events_take(&events).sipi);

    // An INIT cancels what came before it, and an NMI leaves the rest alone.
    events_post_sipi(&events, 0x56);
    events_post_nmi(&events);
    events_post_init(&events);
    taken = events_take(&events);
    CHECK(taken.init && !taken.sipi && !taken.nmi);
    events_post_init(&events);
    events_post_nmi(&events);
    events_post_sipi(&events, 0x78);
    events_post_nmi(&events);
    taken = events_take(&events);
    CHECK(taken.init && taken.sipi && taken.nmi);
    CHECK_EQ(taken.vector, 0x78);
}

// A sender and a target on two threads: no INIT-SIPI pair may get lost or torn,
// however they interleave.
#define ROUNDS 200000

static vcpu_events_t shared;
static uint32_t started; // rounds the target finished

static void *sender(void *arg) {
    for (uint32_t round = 0; round < ROUNDS; round++) {
        events_post_init(&shared);
        events_post_sipi(&shared, (uint8_t)round);
        events_post_sipi(&shared, (uint8_t)round);
        while (__atomic_load_n(&started, __ATOMIC_ACQUIRE) == round) {
        }
    }
    return arg;
}

static void test_race(void) {
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, nullptr, sender, nullptr), 0);
    bool parked = false;
    for (uint32_t round = 0; round < ROUNDS;) {
        vcpu_events_taken_t taken = events_take(&shared);
        parked |= taken.init;
        // A processor that already runs ignores the second SIPI, as exit.c does.
        if (taken.sipi && parked) {
            CHECK_EQ(taken.vector, (uint8_t)round);
            parked = false;
            __atomic_store_n(&started, ++round, __ATOMIC_RELEASE);
        }
    }
    CHECK_EQ(pthread_join(thread, nullptr), 0);
}

int main(void) {
    test_order();
    test_race();
    return test_result();
}
