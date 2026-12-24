#ifndef GUEST_PORTS_H
#define GUEST_PORTS_H

#include "acpi/fadt.h"
#include "guest/vcpu.h"
#include "status.h"
#include "vmx/exit.h"

// The I/O ports that the VMM filters or emulates.

// Runs once, on the boot CPU, after clock_init(). Traps guest 0's PCI config ports, its
// ACPI PM timer, the 8259s' command ports, and what it sends through COM1.
kstatus_t ports_init(guest_t *guest0, const fadt_info_t *fadt);

// Makes every port of the guest exit.
kstatus_t ports_trap_all(guest_t *guest);

// An I/O-instruction exit. false for a string instruction, which the VMM doesn't do.
bool ports_exit(vcpu_t *vcpu, guest_regs_t *regs, uint64_t qualification);

#endif // GUEST_PORTS_H
