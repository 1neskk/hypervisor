#ifndef ARCH_APIC_H
#define ARCH_APIC_H

#include <stdbool.h>
#include <stdint.h>
#include "status.h"

// The local APIC's Interrupt Command Register, which sends IPIs. In x2APIC
// mode it is one 64-bit MSR, IA32_X2APIC_ICR. In xAPIC mode it is two 32-bit
// registers in the APIC's memory page, and the write to the low one sends.
// SDM Vol. 3A, "Interrupt Command Register (ICR)" and "ICR Operation in x2APIC
// Mode".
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

// A processor's logical ID in x2APIC mode follows from its APIC ID: the cluster
// is ID[19:4], in bits 31:16, and bit ID[3:0] of 15:0 is the processor. A
// logical destination names one cluster and any of its 16 processors.
// SDM Vol. 3A, "Deriving Logical x2APIC ID from the Local x2APIC ID".
#define X2APIC_CLUSTER_SHIFT     4
#define X2APIC_CLUSTER_MASK      0xFFFFu
#define X2APIC_LDR_CLUSTER_SHIFT 16
#define X2APIC_LDR_MEMBER_MASK   0xFFFFu

// Register offsets in the xAPIC's page. SDM Vol. 3A, "The Local APIC Block
// Diagram" (Table 11-1).
#define XAPIC_ICR_LOW  0x300u
#define XAPIC_ICR_HIGH 0x310u
#define XAPIC_SIZE     0x1000u

// Whether this processor's local APIC is in x2APIC mode.
bool apic_in_x2apic_mode(void);

// Sends an INIT or a start-up IPI to one processor, by APIC ID, in whichever
// mode this processor's APIC is in. command is ICR_DELIVERY_INIT, or
// ICR_DELIVERY_STARTUP with the vector. Every store before the call is visible
// to the target once the IPI reaches it. Fails only in xAPIC mode, for an APIC
// page outside the HHDM or an APIC ID above 8 bits.
kstatus_t apic_send_ipi(uint32_t apic_id, uint32_t command);

// Writes a guest's value to this processor's x2APIC ICR, after every earlier
// store is visible. False if the CPU refused it with #GP: the guest's own
// WRMSR would have raised it.
bool apic_write_guest_icr(uint64_t icr);

#endif // ARCH_APIC_H
