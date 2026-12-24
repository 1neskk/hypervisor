#ifndef GUEST_HPET_H
#define GUEST_HPET_H

#include "acpi/acpi.h"
#include "guest/vcpu.h"
#include "status.h"

// The HPET belongs to guest 0, but only its firmware still finds it, because no
// guest may keep a clock that runs on while the guest is frozen. The VMM passes its
// registers on, and rewrites the messages that its timers send.

// Runs once, on the boot CPU, after vtd_remap_interrupts().
kstatus_t hpet_init(guest_t *guest0, const acpi_platform_t *platform);

#endif // GUEST_HPET_H
