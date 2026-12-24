#ifndef PCI_CONFIG_H
#define PCI_CONFIG_H

#include <stdbool.h>
#include <stdint.h>
#include "acpi/acpi.h"
#include "status.h"

// Raw access to the config space of segment 0, through the ECAM window. A function
// is named by its requester ID: bus in bits 15:8, device in 7:3, function in 2:0.

#define PCI_BDF(bus, device, function) ((uint16_t)((bus) << 8 | (device) << 3 | (function)))
#define PCI_DEVICE_MASK                0xFFF8u // the bits that all functions of one device share
#define PCI_FUNCTION_MASK              0x7u

// PCI Express Base Specification, "Configuration Space Registers"
#define PCI_VENDOR_ID              0x00u // 16 bits, all ones if there is no function
#define PCI_COMMAND                0x04u
#define PCI_COMMAND_MEMORY         (1u << 1)
#define PCI_COMMAND_BUS_MASTER     (1u << 2)
#define PCI_STATUS                 0x06u
#define PCI_STATUS_CAPABILITIES    (1u << 4)
#define PCI_HEADER_TYPE            0x0Eu
#define PCI_HEADER_TYPE_MASK       0x7Fu
#define PCI_HEADER_TYPE_BRIDGE     1u
#define PCI_HEADER_MULTIFUNCTION   0x80u
#define PCI_BAR(n)                 (0x10u + 4u * (n))
#define PCI_BAR_COUNT              6u
#define PCI_BAR_IO                 (1u << 0)
#define PCI_BAR_TYPE_MASK          0x6u
#define PCI_BAR_TYPE_64            0x4u
#define PCI_BAR_ADDRESS_MASK       0xFFFFFFF0u
#define PCI_SECONDARY_BUS          0x19u // of a bridge
#define PCI_CAPABILITIES           0x34u
#define PCI_NO_FUNCTION            0xFFFFu
#define PCI_CONFIG_SIZE            0x1000u

#define PCI_CAP_MSI     0x05u
#define PCI_CAP_EXPRESS 0x10u
#define PCI_CAP_MSIX    0x11u

// The window has to start at bus 0. Runs once, on the boot CPU.
kstatus_t pci_config_init(const acpi_platform_t *platform);

// The window, as firmware's MCFG gives it.
const mcfg_ecam_t *pci_ecam(void);

// size is 1, 2 or 4, and offset a multiple of it. Reads of a bus past the window
// return all ones, and writes there do nothing.
uint32_t pci_read(uint16_t bdf, uint32_t offset, uint32_t size);
void pci_write(uint16_t bdf, uint32_t offset, uint32_t size, uint32_t value);

bool pci_present(uint16_t bdf);

// The offset of a capability in the first 256 bytes, or 0.
uint32_t pci_find_capability(uint16_t bdf, uint8_t id);

// Calls visit for every function there is.
void pci_for_each(void (*visit)(uint16_t bdf));

#endif // PCI_CONFIG_H
