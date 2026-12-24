#ifndef GUEST_IOAPIC_H
#define GUEST_IOAPIC_H

#include <stdint.h>
#include "acpi/acpi.h"
#include "guest/vcpu.h"
#include "status.h"

// Guest 0's IOAPICs. The guest works on a copy of the redirection entries, and the
// hardware's name entries of the interrupt remapping table. Guest 1 has none.

// Runs once, on the boot CPU, after vtd_remap_interrupts(). Takes over the entries
// that firmware set up.
kstatus_t ioapic_init(guest_t *guest0, const acpi_platform_t *platform);

// A level-triggered interrupt arrived. Keeps its pin quiet until the guest's EOI,
// which can take as long as the guest is frozen. pin is irq_route_t's.
void ioapic_mask_until_eoi(uint16_t pin);

// The guest ended the level-triggered interrupts of that vector.
void ioapic_guest_eoi(const guest_t *guest, uint8_t vector);

#endif // GUEST_IOAPIC_H
