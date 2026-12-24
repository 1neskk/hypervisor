#ifndef ARCH_APIC_H
#define ARCH_APIC_H

#include <stdbool.h>
#include <stdint.h>
#include "status.h"

// The ICR sends IPIs. It is one MSR in x2APIC mode, and two registers in the
// APIC's page in xAPIC mode, where writing the low one sends.
// SDM Vol. 3A, "Interrupt Command Register (ICR)", "ICR Operation in x2APIC Mode"
#define ICR_VECTOR_MASK          0xFFull
#define ICR_DELIVERY_SHIFT       8
#define ICR_DELIVERY_MASK        (7ull << ICR_DELIVERY_SHIFT)
#define ICR_DELIVERY_INIT        (5ull << ICR_DELIVERY_SHIFT)
#define ICR_DELIVERY_STARTUP     (6ull << ICR_DELIVERY_SHIFT)
#define ICR_LOGICAL              (1ull << 11) // destination mode: logical, not physical
#define ICR_XAPIC_SEND_PENDING   (1ull << 12) // delivery status, xAPIC mode only
#define ICR_LEVEL_ASSERT         (1ull << 14)
#define ICR_TRIGGER_LEVEL        (1ull << 15)
#define ICR_SHORTHAND_MASK       (3ull << 18)
#define ICR_SHORTHAND_NONE       (0ull << 18)
#define ICR_SHORTHAND_OTHERS     (3ull << 18) // every processor but the sender
#define ICR_X2APIC_RESERVED_MASK 0xFFF33000ull // bits 31:20, 17:16 and 13:12
#define ICR_X2APIC_DEST_SHIFT    32
#define ICR_X2APIC_BROADCAST     0xFFFFFFFFu // the destination that names every processor
#define ICR_XAPIC_DEST_SHIFT     24          // in the high register
#define ICR_XAPIC_BROADCAST      0xFFu       // the physical destination that names every processor

// Logical ID: cluster ID[19:4] in bits 31:16, and one bit per ID[3:0] in 15:0.
// A logical destination names one cluster and any of its 16 processors.
// SDM Vol. 3A, "Deriving Logical x2APIC ID from the Local x2APIC ID"
#define X2APIC_CLUSTER_SHIFT     4
#define X2APIC_CLUSTER_MASK      0xFFFFu
#define X2APIC_LDR_CLUSTER_SHIFT 16
#define X2APIC_LDR_MEMBER_MASK   0xFFFFu

// SDM Vol. 3A, "The Local APIC Block Diagram" (Table 11-1)
#define XAPIC_ICR_LOW  0x300u
#define XAPIC_ICR_HIGH 0x310u
#define XAPIC_SIZE     0x1000u

bool apic_in_x2apic_mode(void);

// The x2APIC value that sends what a write of low to the xAPIC's ICR would, which
// ignores reserved bits. False for a logical destination: it depends on every
// processor's LDR and DFR. SDM Vol. 3A, "Determining IPI Destination"
static inline bool icr_from_xapic(uint32_t high, uint32_t low, uint64_t *icr_out) {
    if ((low & ICR_LOGICAL) && (low & ICR_SHORTHAND_MASK) != ICR_SHORTHAND_OTHERS) {
        return false;
    }
    uint32_t dest = high >> ICR_XAPIC_DEST_SHIFT;
    if (dest == ICR_XAPIC_BROADCAST) {
        dest = ICR_X2APIC_BROADCAST;
    }
    *icr_out = (uint64_t)dest << ICR_X2APIC_DEST_SHIFT | (low & ~ICR_X2APIC_RESERVED_MASK);
    return true;
}

// Sends an INIT or SIPI in this CPU's APIC mode, after earlier stores are
// visible. Fails only in xAPIC mode, for an APIC page outside the HHDM or an
// APIC ID above 8 bits.
kstatus_t apic_send_ipi(uint32_t apic_id, uint32_t command);

// Writes a guest's value, after earlier stores are visible. False if the CPU
// refused it with #GP, as the guest's own WRMSR would have.
bool apic_write_guest_icr(uint64_t icr);

#endif // ARCH_APIC_H
