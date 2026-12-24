#ifndef GUEST_GUEST1_H
#define GUEST_GUEST1_H

#include <stdbool.h>
#include <stdint.h>
#include "boot_info.h"
#include "guest/vcpu.h"
#include "status.h"

// Guest 1, a Linux that the VMM boots itself on the first switch to it.
// docs/architecture.md, "Boot and bring-up"

// Runs once, on the boot CPU, after init_interrupts(). Without a guest 1 in hv.cfg,
// or if it can't run, there just is none. Every processor's vCPU exists afterwards,
// without a VMCS.
void guest1_init(const boot_info_t *boot_info);

bool guest1_exists(void);

// Copies Linux and its tables into place if guest 1 isn't running yet, or stopped.
// Returns whether it did. Every processor waits meanwhile.
bool guest1_load(void);

// Resets this processor's vCPU, whose VMCS is current. The boot processor's then
// stands at Linux's 64-bit entry point, and the others wait for a SIPI.
void guest1_start_vcpu(vcpu_t *vcpu, guest_regs_t *regs);

// Guest 1 crashed, or turned itself off. Switches to guest 0, and the next switch
// back boots Linux again.
void guest1_stop(const char *why);

// Every port of guest 1's exits.
uint32_t guest1_port_read(uint16_t port, uint32_t size);
void guest1_port_write(uint16_t port, uint32_t size, uint32_t value);

#endif // GUEST_GUEST1_H
