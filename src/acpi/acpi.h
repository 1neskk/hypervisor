#ifndef ACPI_ACPI_H
#define ACPI_ACPI_H

#include <stdint.h>
#include "acpi/madt.h"
#include "mm/heap.h"
#include "status.h"

// What the VMM learned from the firmware's ACPI tables.
typedef struct {
    madt_info_t madt;
    madt_cpu_t *cpus;       // madt.cpu_count usable processors, in MADT order
    madt_ioapic_t *ioapics; // madt.ioapic_count IOAPICs, null if there are none
} acpi_platform_t;

// Checks the RSDP and the root table, lists every table on serial, and reads
// the MADT. Runs once, on the boot CPU, after the heap exists: the processor
// and IOAPIC lists are allocated from it and kept for the life of the VMM.
kstatus_t acpi_init(uint64_t rsdp_phys, heap_t *heap);

// What acpi_init() found, or null before it has succeeded.
const acpi_platform_t *acpi_platform(void);

#endif // ACPI_ACPI_H
