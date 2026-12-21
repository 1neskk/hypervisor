#ifndef VMX_STARTUP_H
#define VMX_STARTUP_H

#include <stdbool.h>
#include <stdint.h>

// How a guest starts a processor: INIT, then a start-up IPI (SIPI) that names
// the page to start at.
//
// The CPU discards a SIPI that arrives while its target is not in the
// wait-for-SIPI state (SDM Vol. 3C, "Other Causes of VM Exits"), and tells
// nobody. Under a VMM the target gets there only by handling the INIT exit and
// resuming, and Linux sends both of its SIPIs within about 20 microseconds of
// the INIT. So the VMM sends no SIPI at all when it can see the guest send one.
// It traps the sender's write to the x2APIC ICR, and the sender leaves the
// vector in the target's startup_t. The INIT it does send, as a doorbell: INIT
// always causes a VM exit in VMX non-root operation, and one that arrives in
// VMX root operation is held until the next VM entry. The target then waits in
// the VMM for the vector, however late either of them is.
//
// ICR writes in xAPIC mode go to memory and are not trapped. An INIT from such
// a sender parks the target in the CPU's own wait-for-SIPI state, and the SIPI
// after it can be lost.
//
// This file touches no hardware. exit.c does what the functions here return.

// What a guest's write to the x2APIC ICR asks for.
typedef enum {
    ICR_OTHER,         // not about starting a processor, or a value the CPU refuses
    ICR_INIT,
    ICR_INIT_DEASSERT, // does nothing on this CPU
    ICR_SIPI,
} icr_kind_t;

icr_kind_t icr_kind(uint64_t icr);

// Whether an ICR_INIT or ICR_SIPI value, sent by the processor with APIC ID
// `sender_id`, reaches the one with `apic_id`.
bool icr_targets(uint64_t icr, uint32_t sender_id, uint32_t apic_id);

// Where one processor is between INIT and its first instruction. Senders and
// the processor itself change it at the same time, only through the functions
// below. All zeros is a processor that runs, or that has not launched yet.
typedef struct {
    uint32_t state;
} startup_t;

// The next INIT exit is one the processor sent itself, as a check that VMX root
// operation holds INITs. Called by the processor before it launches.
void startup_expect_probe(startup_t *startup);

// A trapped INIT for this processor. True: send it the INIT, as the doorbell.
// False: it is already in the CPU's wait-for-SIPI state, which blocks INIT.
bool startup_post_init(startup_t *startup);

// A trapped SIPI for this processor. True: only a real SIPI can start it, so
// send that. False: it gets the vector from here, or, as on bare metal, the
// SIPI means nothing to a processor that isn't waiting for one.
bool startup_post_sipi(startup_t *startup, uint8_t vector);

// What the processor does about an INIT exit.
typedef enum {
    STARTUP_RESUME, // nothing: the INIT was the probe, or a doorbell already answered
    STARTUP_WAIT,   // ask again: the vector isn't here yet
    STARTUP_START,  // start at the vector
    STARTUP_PARK,   // enter the CPU's wait-for-SIPI state: the sender's SIPI is a real one
} startup_step_t;

// Writes *vector only for STARTUP_START.
startup_step_t startup_on_init_exit(startup_t *startup, uint8_t *vector);

// The processor left the CPU's wait-for-SIPI state through a SIPI exit.
void startup_on_sipi_exit(startup_t *startup);

#endif // VMX_STARTUP_H
