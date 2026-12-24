#ifndef ARCH_CLOCK_H
#define ARCH_CLOCK_H

#include <stdint.h>
#include "acpi/fadt.h"
#include "status.h"
#include "vmx/vapic.h"

// Counts per second of the ACPI PM timer.
// ACPI 6.5, "Power Management Timer"
#define PM_TIMER_HZ 3579545u

// Measures the TSC against the ACPI PM timer. Runs once, on the boot CPU.
kstatus_t clock_init(const fadt_info_t *fadt);

// Measures the APIC timer against the TSC. Runs once, on the boot CPU, after
// apic_take_over().
void clock_init_apic_timer(void);

const clock_rates_t *clock_rates(void);

#endif // ARCH_CLOCK_H
