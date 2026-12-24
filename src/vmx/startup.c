#include "vmx/startup.h"

#define EVENT_VECTOR_MASK 0xFFu
#define EVENT_SIPI        (1u << 8)
#define EVENT_INIT        (1u << 9)
#define EVENT_NMI         (1u << 10)

void events_post_init(vcpu_events_t *events) {
    __atomic_store_n(&events->word, EVENT_INIT, __ATOMIC_RELEASE);
}

void events_post_sipi(vcpu_events_t *events, uint8_t vector) {
    uint32_t old = __atomic_load_n(&events->word, __ATOMIC_ACQUIRE);
    while (!(old & EVENT_SIPI)
           && !__atomic_compare_exchange_n(&events->word, &old, old | EVENT_SIPI | vector, false, __ATOMIC_ACQ_REL,
                                           __ATOMIC_ACQUIRE)) {
    }
}

void events_post_nmi(vcpu_events_t *events) {
    __atomic_fetch_or(&events->word, EVENT_NMI, __ATOMIC_ACQ_REL);
}

vcpu_events_taken_t events_take(vcpu_events_t *events) {
    uint32_t word = __atomic_exchange_n(&events->word, 0, __ATOMIC_ACQ_REL);
    return (vcpu_events_taken_t){
        .init = word & EVENT_INIT,
        .sipi = word & EVENT_SIPI,
        .vector = (uint8_t)(word & EVENT_VECTOR_MASK),
        .nmi = word & EVENT_NMI,
    };
}
