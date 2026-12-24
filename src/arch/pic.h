#ifndef ARCH_PIC_H
#define ARCH_PIC_H

// The two 8259 interrupt controllers, whose output drives LINT0 of the boot CPU.
// Intel 700 Series Chipset Family PCH Datasheet Vol. 2, "Interrupt Registers Summary"
#define PIC_MASTER_COMMAND  0x20u
#define PIC_SLAVE_COMMAND   0xA0u

// Bit 4 makes a write to a command port ICW1, which starts the initialization. It clears
// the mask register. The vector base comes with ICW2 and is 0 after a reset.
// PCH Datasheet Vol. 2, "Master Initialization Command Word 1 (MICW1)"
#define PIC_ICW1            (1u << 4)

// PCH Datasheet Vol. 2, "Master Operational Control Word 2 (MOCW2)" and "... 3 (MOCW3)"
#define PIC_OCW2_EOI        0x20u // non-specific: ends the highest-priority IRQ in service
#define PIC_OCW3_READ_IRR   0x0Au // the next read of the command port returns the IRR

// One bit per IRQ, set for a level-triggered one.
// PCH Datasheet Vol. 2, "Master Edge/Level Control (ELCR1)"
#define PIC_MASTER_ELCR     0x4D0u
#define PIC_SLAVE_ELCR      0x4D1u

#endif // ARCH_PIC_H
