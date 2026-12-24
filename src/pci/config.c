#include "pci/config.h"
#include "mm/hhdm.h"
#include "serial.h"

static mcfg_ecam_t ecam;

kstatus_t pci_config_init(const acpi_platform_t *platform) {
    for (uint32_t i = 0; i < platform->ecam_count; i++) {
        const mcfg_ecam_t *window = &platform->ecam[i];
        if (window->segment != 0 || window->bus_start != 0) {
            continue;
        }
        if (!hhdm_covers(window->base_phys, (window->bus_end + 1ull) << ECAM_BUS_SHIFT)) {
            break;
        }
        ecam = *window;
        return KSTATUS_SUCCESS;
    }
    puts("[pci] ERROR: The MCFG has no usable window for segment 0, so the VMM can't filter PCI config space.\n");
    return KSTATUS_NOT_SUPPORTED;
}

const mcfg_ecam_t *pci_ecam(void) {
    return &ecam;
}

// PCI Express Base Specification, "PCI Express Enhanced Configuration Access
// Mechanism (ECAM)". The MTRRs make the window UC.
static volatile void *config(uint16_t bdf, uint32_t offset) {
    return (bdf >> 8) > ecam.bus_end ? nullptr : phys_to_virt(ecam.base_phys + ((uint64_t)bdf << 12) + offset);
}

uint32_t pci_read(uint16_t bdf, uint32_t offset, uint32_t size) {
    volatile void *at = config(bdf, offset);
    if (!at) {
        return UINT32_MAX;
    }
    switch (size) {
    case 1:  return *(volatile uint8_t *)at;
    case 2:  return *(volatile uint16_t *)at;
    default: return *(volatile uint32_t *)at;
    }
}

void pci_write(uint16_t bdf, uint32_t offset, uint32_t size, uint32_t value) {
    volatile void *at = config(bdf, offset);
    if (!at) {
        return;
    }
    switch (size) {
    case 1:  *(volatile uint8_t *)at = (uint8_t)value; break;
    case 2:  *(volatile uint16_t *)at = (uint16_t)value; break;
    default: *(volatile uint32_t *)at = value; break;
    }
}

bool pci_present(uint16_t bdf) {
    return pci_read(bdf, PCI_VENDOR_ID, 2) != PCI_NO_FUNCTION;
}

uint32_t pci_find_capability(uint16_t bdf, uint8_t id) {
    if (!pci_present(bdf) || !(pci_read(bdf, PCI_STATUS, 2) & PCI_STATUS_CAPABILITIES)) {
        return 0;
    }
    uint32_t at = pci_read(bdf, PCI_CAPABILITIES, 1) & ~3u;
    // The list is the device's data, so it could loop. 48 entries fill the space.
    for (uint32_t i = 0; at >= 0x40 && i < 48; i++) {
        uint32_t header = pci_read(bdf, at, 2);
        if ((header & 0xFF) == id) {
            return at;
        }
        at = (header >> 8) & ~3u;
    }
    return 0;
}

void pci_for_each(void (*visit)(uint16_t bdf)) {
    for (uint32_t bus = 0; bus <= ecam.bus_end; bus++) {
        for (uint32_t device = 0; device < 32; device++) {
            uint16_t first = PCI_BDF(bus, device, 0);
            if (!pci_present(first)) {
                continue;
            }
            uint32_t functions = pci_read(first, PCI_HEADER_TYPE, 1) & PCI_HEADER_MULTIFUNCTION ? 8 : 1;
            for (uint32_t i = 0; i < functions; i++) {
                if (pci_present(first + i)) {
                    visit(first + i);
                }
            }
        }
    }
}
