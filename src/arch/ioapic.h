#ifndef ARCH_IOAPIC_H
#define ARCH_IOAPIC_H

#include <stdint.h>

// The hardware's IOAPIC registers, behind an index and a data register. The caller
// keeps two CPUs from using one IOAPIC at once.
// Intel I/O Controller Hub datasheets, "I/O APIC Registers"

#define IOAPIC_SELECT 0x00u
#define IOAPIC_WINDOW 0x10u
#define IOAPIC_EOI    0x40u // from version 0x20 on. Ends the entries with that vector

#define IOAPIC_REG_VERSION          1u // the version in bits 7:0
#define IOAPIC_VERSION_HAS_EOI      0x20u
#define IOAPIC_VERSION_LAST_SHIFT   16 // bits 23:16: the number of the last entry
#define IOAPIC_REG_ENTRY(pin)       (0x10u + 2 * (pin)) // the low half, then the high one

// A redirection entry. Bits 7:0 and 10:8 are the vector and delivery mode.
#define IOAPIC_ENTRY_DELIVERY_SHIFT 8
#define IOAPIC_ENTRY_LOGICAL        (1ull << 11)
#define IOAPIC_ENTRY_ACTIVE_LOW     (1ull << 13)
#define IOAPIC_ENTRY_REMOTE_IRR     (1ull << 14) // read-only: a level interrupt waits for its EOI
#define IOAPIC_ENTRY_LEVEL          (1ull << 15)
#define IOAPIC_ENTRY_MASKED         (1ull << 16)
#define IOAPIC_ENTRY_DEST_SHIFT     56
#define IOAPIC_ENTRY_WRITABLE       (0xFFull << IOAPIC_ENTRY_DEST_SHIFT | 0x1AFFFull)

uint32_t ioapic_read(uint64_t base_phys, uint32_t reg);
void ioapic_write(uint64_t base_phys, uint32_t reg, uint32_t value);
void ioapic_end(uint64_t base_phys, uint8_t vector);

#endif // ARCH_IOAPIC_H
