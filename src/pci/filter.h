#ifndef PCI_FILTER_H
#define PCI_FILTER_H

#include <stdint.h>
#include "guest/mmio.h"
#include "guest/vcpu.h"
#include "status.h"

// What each guest sees of PCI config space. Every access exits. A guest reaches the
// functions it owns, less the messages that msi.h rewrites. The others read as
// absent. docs/architecture.md, "PCI configuration space"

// Runs once, on the boot CPU, after vtd_remap_interrupts(). Hides the log reader and
// takes over guest 0's messages.
kstatus_t pci_filter_init(guest_t *guest0);

// Gives another guest the config window, after pci_filter_init(). It finds only the
// functions it owns.
kstatus_t pci_filter_add(guest_t *guest);

// at is the requester ID << 12 | offset, as in the ECAM window. size is 1, 2, 4 or 8.
uint64_t pci_guest_read(guest_t *guest, uint64_t at, uint32_t size);
void pci_guest_write(guest_t *guest, uint64_t at, uint32_t size, uint64_t value);

// The emulation of an MSI-X table's page, or nullptr if phys isn't in one.
const mmio_region_t *pci_trapped_region(const guest_t *guest, uint64_t phys);

#endif // PCI_FILTER_H
