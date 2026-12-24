#ifndef MM_DEVICE_H
#define MM_DEVICE_H

#include <stdint.h>
#include "mm/pagetable.h"

// Device registers that the VMM reads and writes itself. They can lie above the RAM
// that the HHDM covers.

// tables are the VMM's own.
void device_map_init(pagetable_t *tables);

// Where the VMM reaches [phys, phys + size), uncached and for good, or nullptr if it
// can't map that. Any CPU may call it.
void *device_map(uint64_t phys, uint64_t size);

#endif // MM_DEVICE_H
