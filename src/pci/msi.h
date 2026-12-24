#ifndef PCI_MSI_H
#define PCI_MSI_H

#include <stdbool.h>
#include <stdint.h>
#include "guest/vcpu.h"

// Keeps what a guest writes to a function's MSI and MSI-X registers in a shadow, and
// gives the function remappable messages instead. While they are disabled, the registers
// hold the guest's own values. The caller holds the PCI lock for all of these.

// Takes over messages that were enabled before the VMM ran.
void msi_adopt(guest_t *guest, uint16_t bdf);

// A guest's access to config space. false if it isn't about MSI, or needs nothing
// done, and the caller goes on with the hardware.
bool msi_config_read(uint16_t bdf, uint32_t offset, uint32_t size, uint32_t *value_out);
bool msi_config_write(guest_t *guest, uint16_t bdf, uint32_t offset, uint32_t size, uint32_t value);

// Whether phys is in a page that the VMM traps for an MSI-X table.
bool msix_traps(uint64_t phys);

// A guest's access to such a page. size is 1, 2, 4 or 8.
uint64_t msix_page_read(uint64_t phys, uint32_t size);
void msix_page_write(uint64_t phys, uint32_t size, uint64_t value);

#endif // PCI_MSI_H
