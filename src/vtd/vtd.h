#ifndef VTD_VTD_H
#define VTD_VTD_H

#include "acpi/acpi.h"
#include "mm/holes.h"
#include "status.h"

// Runs once, on the boot CPU. Puts every device behind DMA remapping, in one domain
// that identity-maps memory less the holes. When it succeeds, translation is on in
// every unit, and nothing has to touch the tables again.
kstatus_t vtd_init(const acpi_platform_t *platform, const phys_holes_t *holes);

// Prints the DMA the units blocked since the last call, and frees their fault
// records. Only the boot CPU calls it.
void vtd_report_faults(void);

#endif // VTD_VTD_H
