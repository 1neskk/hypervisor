#ifndef VTD_IRTE_H
#define VTD_IRTE_H

#include <stdbool.h>
#include <stdint.h>
#include "vtd/remap.h"

// Interrupt remapping formats. A source sends an index into one table that all
// units share, and the entry there says which processor gets which vector.

#define IRT_ENTRIES 4096u // of the 65536 a unit can address
#define IRT_SIZE    (IRT_ENTRIES * sizeof(vtd_entry_t))

// VT-d 4.0, "Interrupt Remapping Table Entry (IRTE) for Remapped Interrupts"
#define IRTE_PRESENT          (1ull << 0)
#define IRTE_TRIGGER_LEVEL    (1ull << 4)
#define IRTE_DELIVERY_SHIFT   5 // bits 7:5, encoded as in the ICR
#define IRTE_VECTOR_SHIFT     16
#define IRTE_DEST_SHIFT       32 // the whole x2APIC ID, because IRTA.EIME is on
#define IRTE_HIGH_VERIFY_SID  (1ull << 18) // SVT 01b with SQ 00b: all 16 bits have to match

static inline vtd_entry_t irte_encode(uint32_t apic_id, uint8_t vector, uint32_t delivery, bool level,
                                      uint16_t source, bool verify) {
    return (vtd_entry_t){
        .low = IRTE_PRESENT | (level ? IRTE_TRIGGER_LEVEL : 0) | (uint64_t)delivery << IRTE_DELIVERY_SHIFT
               | (uint64_t)vector << IRTE_VECTOR_SHIFT | (uint64_t)apic_id << IRTE_DEST_SHIFT,
        .high = verify ? source | IRTE_HIGH_VERIFY_SID : 0,
    };
}

// The address of a remappable MSI. The unit adds the message's data to the index
// (SHV), so a function's message n uses entry index + n, and data is 0 for MSI-X.
// VT-d 4.0, "Interrupt Requests in Remappable Format"
#define MSI_ADDRESS_BASE       0xFEE00000u
#define MSI_REMAP_INDEX_SHIFT  5 // bits 19:5: index bits 14:0
#define MSI_REMAP_FORMAT       (1u << 4)
#define MSI_REMAP_SHV          (1u << 3)
#define MSI_REMAP_INDEX_15     (1u << 2)

static inline uint32_t msi_remapped_address(uint16_t index) {
    return MSI_ADDRESS_BASE | (uint32_t)(index & 0x7FFF) << MSI_REMAP_INDEX_SHIFT | MSI_REMAP_FORMAT | MSI_REMAP_SHV
           | (index >> 15 ? MSI_REMAP_INDEX_15 : 0);
}

// The bits of an IOAPIC redirection entry that name a table entry. Its vector and
// trigger mode have to repeat the table entry's.
// VT-d 4.0, "I/OxAPIC Programming"
#define IOAPIC_REMAP_INDEX_SHIFT 49 // bits 63:49: index bits 14:0
#define IOAPIC_REMAP_FORMAT      (1ull << 48)
#define IOAPIC_REMAP_INDEX_15    (1ull << 11)

static inline uint64_t ioapic_remapped_entry(uint16_t index) {
    return (uint64_t)(index & 0x7FFF) << IOAPIC_REMAP_INDEX_SHIFT | IOAPIC_REMAP_FORMAT
           | (index >> 15 ? IOAPIC_REMAP_INDEX_15 : 0);
}

#endif // VTD_IRTE_H
