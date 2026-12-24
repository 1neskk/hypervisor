#ifndef GUEST_INTERRUPT_H
#define GUEST_INTERRUPT_H

#include <stdint.h>
#include "guest/vcpu.h"

// Interrupts, from the hardware to a guest's virtual APIC. A device interrupt or
// an 8259 one exits, and goes to the vCPU that runs on this processor. An IPI goes
// through memory and reaches a running vCPU without an exit.

// The VMM's part of an external-interrupt exit, which has acknowledged the
// interrupt already.
void interrupt_exit(void);

// Requests a vector from a vCPU of this processor, running or frozen.
void interrupt_request(vcpu_t *vcpu, uint8_t vector, bool level);

// The guest wrote an APIC register, and the virtual-APIC page has the value.
void interrupt_apic_written(vcpu_t *vcpu, uint32_t reg);

uint32_t interrupt_apic_read(vcpu_t *vcpu, uint32_t reg);

// Sends what the vCPU's ICR holds.
void interrupt_send_ipi(vcpu_t *sender);

// Makes a processor leave its guest and look at its events, if it is in one.
void interrupt_kick(percpu_t *cpu);

// Moves every interrupt and NMI that waits for the vCPU into its VMCS and virtual
// APIC. INITs and SIPIs come first, in exit.c.
void interrupt_prepare_entry(vcpu_t *vcpu);

// Whether something came in for the running vCPU since interrupt_prepare_entry().
bool interrupt_waiting(const vcpu_t *vcpu);

// Guest 0 is about to initialize the 8259 at that port. Keeps its interrupts away until
// the guest can take one.
void interrupt_hold_pic(vcpu_t *vcpu, uint16_t command_port);

// Gives guest 0's settings for this processor's local sources, such as LINT0 and
// the performance counters, to the hardware.
void interrupt_set_local_sources(const vcpu_t *vcpu);

#endif // GUEST_INTERRUPT_H
