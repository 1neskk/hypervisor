#include "vmx/startup.h"
#include "arch/apic.h"

icr_kind_t icr_kind(uint64_t icr) {
    uint64_t shorthand = icr & ICR_SHORTHAND_MASK;
    // INIT and SIPI take no shorthand that includes the sender (SDM Vol. 3A,
    // Table 11-3). The CPU decides what these values do, as on bare metal.
    if ((icr & ICR_X2APIC_RESERVED_MASK)
        || (shorthand != ICR_SHORTHAND_NONE && shorthand != ICR_SHORTHAND_OTHERS)) {
        return ICR_OTHER;
    }
    switch (icr & ICR_DELIVERY_MASK) {
    case ICR_DELIVERY_INIT:
        // Only Pentium and P6 processors have the level de-assert INIT, which
        // Linux still sends. SDM Vol. 3A, "Local APIC State After It Receives
        // an INIT-Deassert IPI".
        return (icr & ICR_TRIGGER_LEVEL) && !(icr & ICR_LEVEL_ASSERT) ? ICR_INIT_DEASSERT : ICR_INIT;
    case ICR_DELIVERY_STARTUP:
        return ICR_SIPI;
    default:
        return ICR_OTHER;
    }
}

bool icr_targets(uint64_t icr, uint32_t sender_id, uint32_t apic_id) {
    if ((icr & ICR_SHORTHAND_MASK) == ICR_SHORTHAND_OTHERS) {
        return apic_id != sender_id;
    }
    uint32_t dest = (uint32_t)(icr >> ICR_X2APIC_DEST_SHIFT);
    if (dest == ICR_X2APIC_BROADCAST) {
        return true;
    }
    if (icr & ICR_LOGICAL) {
        uint32_t cluster = (apic_id >> X2APIC_CLUSTER_SHIFT) & X2APIC_CLUSTER_MASK;
        uint32_t member = 1u << (apic_id & ((1u << X2APIC_CLUSTER_SHIFT) - 1));
        return (dest >> X2APIC_LDR_CLUSTER_SHIFT) == cluster && (dest & X2APIC_LDR_MEMBER_MASK & member);
    }
    return dest == apic_id;
}

// startup_t.state. One word, so every change is one atomic step.
enum {
    // Runs, and no trapped INIT has reached it: an INIT exit comes from an
    // xAPIC sender.
    STATE_UNTRAPPED = 0,
    // As STATE_UNTRAPPED, but the next INIT exit is the VMM's probe.
    STATE_PROBE,
    // In the CPU's wait-for-SIPI state, or about to enter it.
    STATE_PARKED,
    // A trapped INIT was posted, and no SIPI since.
    STATE_WAITING,
    // Took the vector and runs. An INIT exit is a doorbell left over from an
    // INIT it already answered: an OS that traps once stays in x2APIC mode.
    STATE_RUNNING,
    // Added to the vector of the SIPI that ended STATE_WAITING.
    STATE_VECTOR = 0x100,
};

#define STATE_VECTOR_MASK 0xFFu

static uint32_t load(const startup_t *startup) {
    return __atomic_load_n(&startup->state, __ATOMIC_ACQUIRE);
}

// Moves from one state to another, if it is still in the first.
static bool move(startup_t *startup, uint32_t from, uint32_t to) {
    return __atomic_compare_exchange_n(&startup->state, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

void startup_expect_probe(startup_t *startup) {
    __atomic_store_n(&startup->state, STATE_PROBE, __ATOMIC_RELEASE);
}

bool startup_post_init(startup_t *startup) {
    for (;;) {
        uint32_t state = load(startup);
        if (state == STATE_PARKED) {
            return false;
        }
        // An INIT replaces a vector the processor hasn't taken yet, too.
        if (move(startup, state, STATE_WAITING)) {
            return true;
        }
    }
}

bool startup_post_sipi(startup_t *startup, uint8_t vector) {
    // Only the first SIPI after an INIT counts.
    if (move(startup, STATE_WAITING, STATE_VECTOR | vector)) {
        return false;
    }
    uint32_t state = load(startup);
    return state == STATE_UNTRAPPED || state == STATE_PROBE || state == STATE_PARKED;
}

startup_step_t startup_on_init_exit(startup_t *startup, uint8_t *vector) {
    for (;;) {
        uint32_t state = load(startup);
        switch (state) {
        case STATE_WAITING:
            return STARTUP_WAIT;
        case STATE_RUNNING:
            return STARTUP_RESUME;
        case STATE_PARKED:
            return STARTUP_PARK;
        case STATE_PROBE:
            if (move(startup, state, STATE_UNTRAPPED)) {
                return STARTUP_RESUME;
            }
            break;
        case STATE_UNTRAPPED:
            if (move(startup, state, STATE_PARKED)) {
                return STARTUP_PARK;
            }
            break;
        default:
            if (move(startup, state, STATE_RUNNING)) {
                *vector = (uint8_t)(state & STATE_VECTOR_MASK);
                return STARTUP_START;
            }
            break;
        }
        // A sender moved it in between. Look again.
    }
}

void startup_on_sipi_exit(startup_t *startup) {
    // Senders leave a parked processor's state alone, so this can't undo one.
    __atomic_store_n(&startup->state, STATE_UNTRAPPED, __ATOMIC_RELEASE);
}
