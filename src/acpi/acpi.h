#ifndef ACPI_ACPI_H
#define ACPI_ACPI_H

#include <stdint.h>
#include "acpi/dmar.h"
#include "acpi/fadt.h"
#include "acpi/madt.h"
#include "acpi/mcfg.h"
#include "mm/heap.h"
#include "status.h"

// What the VMM learned from the firmware's ACPI tables. Everything here is a
// copy in VMM memory: Windows may reclaim the firmware's ACPI memory once it
// boots, so nothing points into the tables after acpi_init().
typedef struct {
    madt_info_t madt;
    madt_cpu_t *cpus;          // madt.cpu_count usable processors, in MADT order
    madt_ioapic_t *ioapics;    // madt.ioapic_count IOAPICs, null if there are none
    fadt_info_t fadt;
    uint32_t ecam_count;       // 0 when the firmware published no MCFG
    mcfg_ecam_t *ecam;         // ecam_count ECAM windows, null if there are none
    dmar_info_t dmar;          // dmar.unit_count is 0 when the firmware published no DMAR
    dmar_unit_t *dmar_units;   // dmar.unit_count remapping units, null without a DMAR
    dmar_rmrr_t *dmar_rmrrs;   // dmar.rmrr_count reserved regions, null if there are none
    dmar_scope_t *dmar_scopes; // dmar.scope_count scope entries the units and RMRRs index, null if none
} acpi_platform_t;

// Checks the RSDP and the root table, lists every table on serial, and reads
// the MADT, FADT, MCFG and DMAR. The MADT and FADT are required; a missing
// MCFG or DMAR is a warning, but a broken one is an error. Runs once, on the
// boot CPU, after the heap exists: the lists are allocated from it and kept
// for the life of the VMM.
kstatus_t acpi_init(uint64_t rsdp_phys, heap_t *heap);

// What acpi_init() found, or null before it has succeeded.
const acpi_platform_t *acpi_platform(void);

#endif // ACPI_ACPI_H
