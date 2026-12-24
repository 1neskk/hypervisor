#include "pci/filter.h"
#include "boot_info.h"
#include "lib/spinlock.h"
#include "pci/config.h"
#include "pci/msi.h"
#include "serial.h"

static spinlock_t pci_lock;

// The bridge above the log reader, or PCI_NO_FUNCTION if it stays visible.
static uint16_t reader_port = PCI_NO_FUNCTION;

// hvboot has the firmware let go of the card before the kernel hides it. ELF aligns
// notes to 4 bytes, and GCC would pick 16.
__attribute__((section(".note.hvboot"), used, aligned(4))) static const boot_note_t reader_note = {
    .name_size = sizeof BOOT_NOTE_NAME,
    .desc_size = sizeof reader_note.log_reader,
    .type = BOOT_NOTE_TYPE,
    .name = BOOT_NOTE_NAME,
    .log_reader = LOG_READER_SOURCE,
};

static bool is_log_reader(uint16_t bdf) {
    return LOG_READER_SOURCE != 0 && (bdf & PCI_DEVICE_MASK) == (LOG_READER_SOURCE & PCI_DEVICE_MASK);
}

static bool owns(const guest_t *guest, uint16_t bdf) {
    return guest->id == GUEST_0 && !is_log_reader(bdf) && bdf != reader_port;
}

uint64_t pci_guest_read(guest_t *guest, uint64_t at, uint32_t size) {
    uint16_t bdf = (uint16_t)(at >> 12);
    uint32_t offset = at & (PCI_CONFIG_SIZE - 1);
    if (size == 8 || offset % size) {
        uint32_t half = size / 2;
        return pci_guest_read(guest, at, half) | pci_guest_read(guest, at + half, half) << (8 * half);
    }
    uint32_t value = UINT32_MAX >> (32 - 8 * size);
    if (owns(guest, bdf)) {
        spin_lock(&pci_lock);
        if (!msi_config_read(bdf, offset, size, &value)) {
            value = pci_read(bdf, offset, size);
        }
        spin_unlock(&pci_lock);
    }
    return value;
}

void pci_guest_write(guest_t *guest, uint64_t at, uint32_t size, uint64_t value) {
    uint16_t bdf = (uint16_t)(at >> 12);
    uint32_t offset = at & (PCI_CONFIG_SIZE - 1);
    if (size == 8 || offset % size) {
        uint32_t half = size / 2;
        pci_guest_write(guest, at, half, value);
        pci_guest_write(guest, at + half, half, value >> (8 * half));
        return;
    }
    if (owns(guest, bdf)) {
        spin_lock(&pci_lock);
        if (!msi_config_write(guest, bdf, offset, size, (uint32_t)value)) {
            pci_write(bdf, offset, size, (uint32_t)value);
        }
        spin_unlock(&pci_lock);
    }
}

static mmio_region_t ecam_region;

static uint64_t read_ecam(vcpu_t *vcpu, uint64_t phys, uint32_t size) {
    return pci_guest_read(vcpu->guest, phys - ecam_region.base, size);
}

static void write_ecam(vcpu_t *vcpu, uint64_t phys, uint32_t size, uint64_t value) {
    pci_guest_write(vcpu->guest, phys - ecam_region.base, size, value);
}

static uint64_t read_msix(vcpu_t *vcpu, uint64_t phys, uint32_t size) {
    (void)vcpu;
    spin_lock(&pci_lock);
    uint64_t value = msix_page_read(phys, size);
    spin_unlock(&pci_lock);
    return value;
}

static void write_msix(vcpu_t *vcpu, uint64_t phys, uint32_t size, uint64_t value) {
    (void)vcpu;
    spin_lock(&pci_lock);
    msix_page_write(phys, size, value);
    spin_unlock(&pci_lock);
}

const mmio_region_t *pci_trapped_region(const guest_t *guest, uint64_t phys) {
    static const mmio_region_t msix_region = {.size = UINT64_MAX, .read = read_msix, .write = write_msix};
    spin_lock(&pci_lock);
    bool trapped = msix_traps(phys);
    spin_unlock(&pci_lock);
    // Only guest 0 has devices.
    return trapped && guest->id == GUEST_0 ? &msix_region : nullptr;
}

static void find_reader_port(uint16_t bdf) {
    if ((pci_read(bdf, PCI_HEADER_TYPE, 1) & PCI_HEADER_TYPE_MASK) != PCI_HEADER_TYPE_BRIDGE
        || pci_read(bdf, PCI_SECONDARY_BUS, 1) != LOG_READER_SOURCE >> 8) {
        return;
    }
    // An OS looks at a device's other functions only if function 0 is there.
    if ((bdf & PCI_FUNCTION_MASK) == 0 && (pci_read(bdf, PCI_HEADER_TYPE, 1) & PCI_HEADER_MULTIFUNCTION)) {
        puts("[pci] WARNING: The port above the log reader stays visible, or its siblings would vanish.\n");
        return;
    }
    reader_port = bdf;
}

static void turn_on_bus_master(uint16_t bdf) {
    pci_write(bdf, PCI_COMMAND, 2, pci_read(bdf, PCI_COMMAND, 2) | PCI_COMMAND_BUS_MASTER);
}

static guest_t *adopter;

static void adopt(uint16_t bdf) {
    if (owns(adopter, bdf)) {
        msi_adopt(adopter, bdf);
    }
}

kstatus_t pci_filter_init(guest_t *guest0) {
    // No guest can turn on the card's bus mastering now, and the port has to forward
    // its requests.
    if (LOG_READER_SOURCE != 0 && pci_present(LOG_READER_SOURCE)) {
        pci_for_each(find_reader_port);
        turn_on_bus_master(LOG_READER_SOURCE);
        kv("[pci] hid the log reader, requester ", LOG_READER_SOURCE);
        if (reader_port != PCI_NO_FUNCTION) {
            turn_on_bus_master(reader_port);
            kv("[pci] hid the port above it, requester ", reader_port);
        }
    }
    ecam_region = (mmio_region_t){
        .base = pci_ecam()->base_phys,
        .size = (pci_ecam()->bus_end + 1ull) << ECAM_BUS_SHIFT,
        .read = read_ecam,
        .write = write_ecam,
    };
    adopter = guest0;
    pci_for_each(adopt);
    return pci_filter_add(guest0);
}

kstatus_t pci_filter_add(guest_t *guest) {
    return mmio_add(guest, &ecam_region);
}
