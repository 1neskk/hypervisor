#ifndef ACPI_ACPI_H
#define ACPI_ACPI_H

#include <stdint.h>
#include "acpi/dmar.h"
#include "acpi/fadt.h"
#include "acpi/madt.h"
#include "acpi/mcfg.h"
#include "mm/heap.h"
#include "status.h"

// Copies of what the VMM needs from the firmware's tables. Nothing points into
// the tables, because Windows may reclaim their memory once it boots.
typedef struct {
    madt_info_t madt;
    madt_cpu_t *cpus;          // madt.cpu_count entries, in MADT order
    madt_ioapic_t *ioapics;    // madt.ioapic_count entries, null if none
    fadt_info_t fadt;
    uint32_t ecam_count;       // 0 when the firmware published no MCFG
    mcfg_ecam_t *ecam;         // ecam_count entries, null if none
    uint64_t hpet_phys;        // the HPET's registers, 0 if the firmware lists none
    uint8_t hpet_number;       // which a DMAR device scope repeats
    dmar_info_t dmar;
    dmar_unit_t *dmar_units;   // dmar.unit_count entries, null if none
    dmar_rmrr_t *dmar_rmrrs;   // dmar.rmrr_count entries, null if none
    dmar_scope_t *dmar_scopes; // dmar.scope_count entries that units and RMRRs index, null if none
} acpi_platform_t;

// Reads the MADT, FADT, MCFG and DMAR into lists on heap. All are required, except
// that a missing MCFG only warns.
kstatus_t acpi_init(uint64_t rsdp_phys, heap_t *heap);

// Null before acpi_init() has succeeded.
const acpi_platform_t *acpi_platform(void);

// Renames the DMAR, so guest 0 finds no VT-d units to program, and the HPET, which
// would run on while guest 0 is frozen. Runs once, after vtd_init().
void acpi_hide_tables(void);

#endif // ACPI_ACPI_H
