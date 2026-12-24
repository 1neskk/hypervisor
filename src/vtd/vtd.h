#ifndef VTD_VTD_H
#define VTD_VTD_H

#include <stdint.h>
#include "acpi/acpi.h"
#include "mm/holes.h"
#include "status.h"

// Runs once, on the boot CPU. Turns DMA remapping on in every unit, for good. Devices
// then reach all memory less the holes. The one that LOG_READER in CMakeLists.txt
// names can also read the log ring. ring_phys is 0 without a ring.
kstatus_t vtd_init(const acpi_platform_t *platform, const phys_holes_t *holes, uint64_t ring_phys,
                   uint64_t ring_size);

// Prints the DMA the units blocked since the last call, and frees their fault
// records. Only the boot CPU calls it.
void vtd_report_faults(void);

#endif // VTD_VTD_H
