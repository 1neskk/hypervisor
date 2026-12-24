#ifndef ARCH_APIC_H
#define ARCH_APIC_H

#include <stdbool.h>
#include <stdint.h>
#include "arch/msr.h"
#include "status.h"

// The VMM drives the physical local APICs in x2APIC mode, and each guest has a
// virtual xAPIC (vmx/vapic.h). The registers are the same in both.

// Offsets in the xAPIC's page. In x2APIC mode, register n is MSR 800H + n / 10H.
// SDM Vol. 3A, "The Local APIC Block Diagram" (Table 11-1)
#define APIC_ID            0x020u
#define APIC_VERSION       0x030u
#define APIC_TPR           0x080u
#define APIC_EOI           0x0B0u
#define APIC_LDR           0x0D0u
#define APIC_DFR           0x0E0u
#define APIC_SVR           0x0F0u
#define APIC_ISR           0x100u // eight registers, 10H apart, for each of these three
#define APIC_TMR           0x180u
#define APIC_IRR           0x200u
#define APIC_ESR           0x280u
#define APIC_LVT_CMCI      0x2F0u
#define APIC_ICR_LOW       0x300u
#define APIC_ICR_HIGH      0x310u
#define APIC_LVT_TIMER     0x320u
#define APIC_LVT_THERMAL   0x330u
#define APIC_LVT_PMI       0x340u
#define APIC_LVT_LINT0     0x350u
#define APIC_LVT_LINT1     0x360u
#define APIC_LVT_ERROR     0x370u
#define APIC_TIMER_INITIAL 0x380u
#define APIC_TIMER_CURRENT 0x390u
#define APIC_TIMER_DIVIDE  0x3E0u
#define APIC_REG_STRIDE    0x010u
#define APIC_VECTOR_REGS   8u     // 32 vectors each
#define XAPIC_SIZE         0x1000u
#define XAPIC_DEFAULT_PHYS 0xFEE00000ull

#define X2APIC_MSR(reg) (IA32_X2APIC_FIRST + (reg) / APIC_REG_STRIDE)

#define APIC_ID_SHIFT                24        // in the ID, LDR and high ICR registers of an xAPIC
#define APIC_VERSION_MAX_LVT_SHIFT   16
#define APIC_VERSION_MAX_LVT_MASK    0xFFu     // the number of LVT entries minus 1
#define APIC_VERSION_LVT_CMCI        6u        // CMCI is the seventh entry
#define APIC_VERSION_EOI_SUPPRESSION (1u << 24)
#define APIC_SVR_ENABLE              (1u << 8)
#define APIC_SVR_RESET_VALUE         0xFFu
#define APIC_DFR_RESET_VALUE         0xFFFFFFFFu
#define APIC_DFR_MODEL_SHIFT         28
#define APIC_DFR_MODEL_FLAT          0xFu
#define APIC_DFR_RESERVED            0x0FFFFFFFu // reads as ones

// SDM Vol. 3A, "Local Vector Table"
#define APIC_LVT_VECTOR_MASK         0xFFu
#define APIC_LVT_DELIVERY_SHIFT      8
#define APIC_LVT_DELIVERY_MASK       (7u << APIC_LVT_DELIVERY_SHIFT)
#define APIC_LVT_POLARITY_LOW        (1u << 13)
#define APIC_LVT_TRIGGER_LEVEL       (1u << 15)
#define APIC_LVT_MASKED              (1u << 16) // also the value after reset
#define APIC_LVT_TIMER_MODE_SHIFT    17
#define APIC_LVT_TIMER_MODE_MASK     (3u << APIC_LVT_TIMER_MODE_SHIFT)
#define APIC_LVT_TIMER_ONE_SHOT      (0u << APIC_LVT_TIMER_MODE_SHIFT)
#define APIC_LVT_TIMER_PERIODIC      (1u << APIC_LVT_TIMER_MODE_SHIFT)
#define APIC_LVT_TIMER_TSC_DEADLINE  (2u << APIC_LVT_TIMER_MODE_SHIFT)

// Delivery modes, in the ICR, the LVT, the IOAPIC and MSI data alike.
// SDM Vol. 3A, "Interrupt Command Register (ICR)"
#define APIC_DELIVERY_FIXED   0u
#define APIC_DELIVERY_LOWEST  1u // any one of the processors the destination names
#define APIC_DELIVERY_SMI     2u
#define APIC_DELIVERY_NMI     4u
#define APIC_DELIVERY_INIT    5u
#define APIC_DELIVERY_STARTUP 6u
#define APIC_DELIVERY_EXTINT  7u // the 8259 names the vector

#define ICR_VECTOR_MASK      0xFFu
#define ICR_DELIVERY_SHIFT   8
#define ICR_DELIVERY_MASK    (7u << ICR_DELIVERY_SHIFT)
#define ICR_LOGICAL          (1u << 11) // destination mode: logical, not physical
#define ICR_SEND_PENDING     (1u << 12) // delivery status, xAPIC mode only
#define ICR_LEVEL_ASSERT     (1u << 14)
#define ICR_TRIGGER_LEVEL    (1u << 15)
#define ICR_SHORTHAND_SHIFT  18
#define ICR_SHORTHAND_MASK   (3u << ICR_SHORTHAND_SHIFT)
#define ICR_SHORTHAND_NONE   (0u << ICR_SHORTHAND_SHIFT)
#define ICR_SHORTHAND_SELF   (1u << ICR_SHORTHAND_SHIFT)
#define ICR_SHORTHAND_ALL    (2u << ICR_SHORTHAND_SHIFT)
#define ICR_SHORTHAND_OTHERS (3u << ICR_SHORTHAND_SHIFT)
#define ICR_X2APIC_DEST_SHIFT 32
#define APIC_BROADCAST       0xFFu // the xAPIC destination that names every processor

// The physical vectors the VMM keeps for itself. Device interrupts get the ones
// below, in vtd/irte.h, so the two never meet.
enum {
    HOST_VECTOR_FIRST_VMM = 0xF0,
    HOST_VECTOR_TIMER     = 0xF0, // the running vCPU's APIC timer
    HOST_VECTOR_KICK      = 0xF1, // makes a processor exit and look at its work
    HOST_VECTOR_POSTED    = 0xF2, // the CPU itself moves posted interrupts into the virtual APIC
    HOST_VECTOR_PMI       = 0xF3, // guest 0's local sources
    HOST_VECTOR_THERMAL   = 0xF4,
    HOST_VECTOR_CMCI      = 0xF5,
    HOST_VECTOR_SPURIOUS  = 0xFF,
};

// Copies the firmware's xAPIC registers to page, which has the layout of the
// xAPIC's own page. Fails if the APIC is off or already in x2APIC mode.
kstatus_t apic_read_firmware(uint32_t *page);

// Moves this CPU's APIC to x2APIC mode and sets it up for the VMM. Interrupts that
// wait in the IRR stay there, and apic_set_local_source() has yet to set up LINT0,
// LINT1 and the sources behind the PMI, thermal and CMCI entries.
void apic_take_over(void);

// Ticks of the APIC timer in tsc_ticks TSC ticks. Only after apic_take_over() and
// before anything uses the timer.
uint64_t apic_measure_timer(uint64_t tsc_ticks);

// Fires HOST_VECTOR_TIMER at that value of the host's TSC, at once if it has
// passed. 0 stops the timer. SDM Vol. 3A, "TSC-Deadline Mode"
void apic_arm_timer(uint64_t tsc_deadline);

// Gives a local source the guest's own setting. A fixed vector becomes
// host_vector, and any mode other than fixed, NMI and ExtINT is masked.
void apic_set_local_source(uint32_t reg, uint32_t guest_lvt, uint8_t host_vector);

// Whether the interrupt this exit acknowledged came through the APIC. One from
// the 8259 sets no bit and takes no EOI. SDM Vol. 3A, "Interrupt Acceptance for
// Fixed Interrupts"
bool apic_in_service(uint8_t vector);
bool apic_level_triggered(uint8_t vector);
void apic_eoi(void);

// Sends an IPI after earlier stores are visible. command holds the vector and the
// delivery mode, as in the ICR's low half.
void apic_send_ipi(uint32_t apic_id, uint32_t command);

#endif // ARCH_APIC_H
