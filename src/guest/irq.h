#ifndef GUEST_IRQ_H
#define GUEST_IRQ_H

#include <stdbool.h>
#include <stdint.h>
#include "guest/vcpu.h"
#include "status.h"

// Device interrupts. Each source has an entry in the interrupt remapping table,
// which sends it to one processor under a vector that the VMM picked. That vector
// leads back to the guest that owns the source and the vector it asked for.

// Where a guest wants an interrupt, from an MSI or an IOAPIC redirection entry.
typedef struct {
    uint8_t  vector;
    uint8_t  delivery; // APIC_DELIVERY_*
    uint8_t  dest;     // an xAPIC destination
    bool     logical;
    bool     level;
    uint16_t pin;      // the IOAPIC pin behind a level-triggered one
} irq_message_t;

// What a host vector stands for on one processor.
typedef struct {
    alignas(8) uint8_t guest;
    uint8_t  vector;
    bool     level;
    bool     known; // false for a vector that no source has had
    uint16_t pin;
} irq_route_t;
_Static_assert(sizeof(irq_route_t) == 8, "a route is read and written at once");

// Runs once, on the boot CPU, after percpu_init().
kstatus_t irq_init(void);

// Reserves count entries in a row, a power of two that also aligns them, as a
// function's MSIs need. source is the requester ID, checked if verify is set.
kstatus_t irq_alloc(uint32_t count, uint16_t source, bool verify, uint16_t *index_out);
void irq_free(uint16_t index, uint32_t count);

// Sends the source of that entry where the guest wants it. host_vector may be null.
// KSTATUS_NOT_SUPPORTED blocks it: a guest may not send SMIs or INITs.
kstatus_t irq_set(uint16_t index, uint32_t guest, const irq_message_t *message, uint8_t *host_vector);

// Blocks the source.
void irq_clear(uint16_t index);

// From an MSI's address and data. SDM Vol. 3A, "Message Signalled Interrupts"
irq_message_t irq_decode_msi(uint32_t address, uint32_t data);

// What arrived on this processor. A vector stays known after its source moved on,
// for an interrupt that was already on its way.
irq_route_t irq_route(uint32_t cpu, uint8_t vector);

#endif // GUEST_IRQ_H
