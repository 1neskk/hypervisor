#ifndef VTD_VTD_H
#define VTD_VTD_H

#include <stdint.h>
#include "acpi/acpi.h"
#include "mm/holes.h"
#include "status.h"
#include "vtd/remap.h"

// Runs once, on the boot CPU. Turns DMA remapping on in every unit, for good. Devices
// then reach all memory less the holes. The one that LOG_READER in CMakeLists.txt
// names can only read the log ring. ring_phys is 0 without a ring.
kstatus_t vtd_init(const acpi_platform_t *platform, const phys_holes_t *holes, uint64_t ring_phys,
                   uint64_t ring_size);

// Runs once, on the boot CPU, after vtd_init(). Blocks every interrupt until
// vtd_write_irte() lets it through.
kstatus_t vtd_remap_interrupts(void);

// Changes one entry of the interrupt remapping table. When it returns, no unit uses
// the old one. Any CPU may call it.
void vtd_write_irte(uint16_t index, vtd_entry_t value);

// Prints the DMA the units blocked since the last call, and frees their fault
// records. Only the boot CPU calls it.
void vtd_report_faults(void);

#endif // VTD_VTD_H
