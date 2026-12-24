#ifndef ACPI_BUILD_H
#define ACPI_BUILD_H

#include <stddef.h>
#include <stdint.h>
#include "acpi/mcfg.h"
#include "status.h"

// Guest 1's ACPI tables. They describe a HW-reduced platform, so there is no SCI,
// no PM timer and no IOAPIC. docs/architecture.md, "ACPI"

// The sleep type that turns guest 1 off. acpi/guest1.asl has the same number.
#define GUEST1_S5_TYPE 5u

// ACPI 6.5, "Sleep Control Register"
#define ACPI_SLEEP_CONTROL_TYPE_SHIFT 2
#define ACPI_SLEEP_CONTROL_ENABLE     (1u << 5)

typedef struct {
    const uint8_t *apic_ids; // the boot processor's first
    uint32_t       cpu_count;
    uint32_t       lapic_phys;
    mcfg_ecam_t    ecam;
    uint16_t       reset_port;
    uint8_t        reset_value;
    uint16_t       sleep_control_port;
    uint16_t       sleep_status_port;
} acpi_build_config_t;

// Writes the tables to out, whose physical address is out_phys, 16-byte aligned.
kstatus_t acpi_build(const acpi_build_config_t *config, uint8_t *out, size_t size, uint64_t out_phys,
                     uint64_t *rsdp_phys);

#endif // ACPI_BUILD_H
