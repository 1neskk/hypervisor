#ifndef VMX_STARTUP_H
#define VMX_STARTUP_H

#include <stdbool.h>
#include <stdint.h>

// A SIPI is lost unless its target already waits for one, so the VMM traps ICR
// writes and passes the vector through startup_t, with INIT as a doorbell.
// docs/architecture.md, "Exits the VMM handles"; SDM Vol. 3C, "Other Causes of VM Exits"

// What a guest's write to the x2APIC ICR asks for.
typedef enum {
    ICR_OTHER,         // not about starting a processor, or a value the CPU refuses
    ICR_INIT,
    ICR_INIT_DEASSERT, // does nothing on this CPU
    ICR_SIPI,
} icr_kind_t;

icr_kind_t icr_kind(uint64_t icr);

// Whether an INIT or SIPI in icr, sent by sender_id, reaches apic_id.
bool icr_targets(uint64_t icr, uint32_t sender_id, uint32_t apic_id);

// Senders and the processor itself change it at the same time, only through the
// functions below. All zeros is a processor that runs or has not launched yet.
typedef struct {
    uint32_t state;
} startup_t;

// The next INIT exit is one the processor sent itself (send_init_probe() in
// vmm.c). Called before it launches.
void startup_expect_probe(startup_t *startup);

// True: send the INIT, as the doorbell. False: the processor is already in the
// CPU's wait-for-SIPI state, which blocks INIT.
bool startup_post_init(startup_t *startup);

// True: only a real SIPI can start this processor, so send one. False: it gets
// the vector from here, or isn't waiting for a SIPI and ignores it.
bool startup_post_sipi(startup_t *startup, uint8_t vector);

// The VMM is about to stop trapping xAPIC senders, so the next INIT exit has to
// count, and a SIPI that hasn't been posted yet will be a real one.
void startup_untrap(startup_t *startup);

// What the processor does about an INIT exit.
typedef enum {
    STARTUP_RESUME, // the INIT was the probe, or a doorbell already answered
    STARTUP_WAIT,   // ask again: the vector isn't here yet
    STARTUP_START,  // start at the vector
    STARTUP_PARK,   // enter the CPU's wait-for-SIPI state: the sender's SIPI is a real one
} startup_step_t;

// Writes *vector only for STARTUP_START.
startup_step_t startup_on_init_exit(startup_t *startup, uint8_t *vector);

// The processor left the CPU's wait-for-SIPI state through a SIPI exit.
void startup_on_sipi_exit(startup_t *startup);

#endif // VMX_STARTUP_H
