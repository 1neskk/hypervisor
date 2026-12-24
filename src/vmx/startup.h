#ifndef VMX_STARTUP_H
#define VMX_STARTUP_H

#include <stdbool.h>
#include <stdint.h>

// INITs, SIPIs and NMIs that one vCPU sends another, through memory. The target takes
// them before it enters the guest again. No physical INIT or SIPI is involved, so none
// can arrive too early and get lost.

// Written by every processor, so only through these functions. 0 means nothing.
typedef struct {
    uint32_t word;
} vcpu_events_t;

typedef struct {
    bool    init;
    bool    sipi; // comes after the INIT if both are set
    uint8_t vector; // the SIPI's
    bool    nmi;
} vcpu_events_taken_t;

// Drops an earlier SIPI or NMI that the target hasn't taken yet, as INIT resets it.
void events_post_init(vcpu_events_t *events);

// A second SIPI before the target took the first is dropped, as on hardware,
// where the first one starts the processor.
void events_post_sipi(vcpu_events_t *events, uint8_t vector);

void events_post_nmi(vcpu_events_t *events);

static inline bool events_pending(const vcpu_events_t *events) {
    return __atomic_load_n(&events->word, __ATOMIC_ACQUIRE) != 0;
}

vcpu_events_taken_t events_take(vcpu_events_t *events);

#endif // VMX_STARTUP_H
