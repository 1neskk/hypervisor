#include <string.h>
#include "arch/apic.h"
#include "console.h"
#include "guest/irq.h"
#include "guest/trap.h"
#include "mm/device.h"
#include "mm/page.h"
#include "mm/pmm.h"
#include "pci/config.h"
#include "pci/msi.h"
#include "test.h"
#include "vtd/irte.h"

// One function with an MSI capability at 0x50 and an MSI-X one at 0x70, whose table
// is in its 64-bit BAR 0.
#define BDF        PCI_BDF(3, 0, 0)
#define MSI        0x50u
#define MSIX       0x70u
#define TABLE_AT   0x800u // in the BAR's second page, with other registers around it
#define TABLE_SIZE 4u     // entries

static uint8_t config[256];
static bool gone;
static _Alignas(PAGE_SIZE) uint8_t bar[2 * PAGE_SIZE];
static _Alignas(PAGE_SIZE) uint8_t pool[4 * PAGE_SIZE];
static guest_t guest;

uint64_t hhdm_offset;

uint32_t pci_read(uint16_t bdf, uint32_t offset, uint32_t size) {
    uint32_t value = UINT32_MAX >> (32 - 8 * size);
    if (bdf == BDF && !gone) {
        value = 0;
        memcpy(&value, &config[offset], size);
    }
    return value;
}

// The registers whose bits are read-only on a real function.
void pci_write(uint16_t bdf, uint32_t offset, uint32_t size, uint32_t value) {
    CHECK_EQ(bdf, BDF);
    memcpy(&config[offset], &value, size);
}

bool pci_present(uint16_t bdf) {
    return bdf == BDF && !gone;
}

uint32_t pci_find_capability(uint16_t bdf, uint8_t id) {
    return gone ? 0 : id == PCI_CAP_MSI ? MSI : id == PCI_CAP_MSIX ? MSIX : id == PCI_CAP_EXPRESS ? 0x90 : 0;
}

static uint64_t trapped_phys, trapped_size;

kstatus_t trap_pages(guest_t *of, uint64_t phys, uint64_t size, bool trapped) {
    CHECK(of == &guest);
    trapped_phys = trapped ? phys : 0;
    trapped_size = trapped ? size : 0;
    return KSTATUS_SUCCESS;
}

void *device_map(uint64_t phys, uint64_t size) {
    CHECK(phys >= (uint64_t)bar && phys + size <= (uint64_t)bar + sizeof bar);
    return (void *)phys;
}

kstatus_t pmm_alloc(uint64_t count, uint64_t align, uint64_t *phys_out) {
    memset(pool, 0, sizeof pool);
    *phys_out = (uint64_t)pool;
    return KSTATUS_SUCCESS;
}

void pmm_free(uint64_t phys, uint64_t count) {
    CHECK_EQ(phys, (uint64_t)pool);
}

void console_lock(void) {}
void console_unlock(void) {}

#define ENTRIES 64u
static struct {
    bool          used, set;
    irq_message_t message;
} irqs[ENTRIES];

kstatus_t irq_alloc(uint32_t count, uint16_t source, bool verify, uint16_t *index_out) {
    CHECK_EQ(source, BDF);
    CHECK(verify);
    for (uint32_t first = 0; first + count <= ENTRIES; first += count) {
        bool is_free = true;
        for (uint32_t i = 0; i < count; i++) {
            is_free &= !irqs[first + i].used;
        }
        if (is_free) {
            for (uint32_t i = 0; i < count; i++) {
                irqs[first + i].used = true;
            }
            *index_out = (uint16_t)first;
            return KSTATUS_SUCCESS;
        }
    }
    return KSTATUS_OUT_OF_MEMORY;
}

void irq_free(uint16_t index, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        CHECK(irqs[index + i].used);
        irqs[index + i].used = irqs[index + i].set = false;
    }
}

kstatus_t irq_set(uint16_t index, uint32_t of, const irq_message_t *message, uint8_t *host_vector) {
    CHECK(irqs[index].used);
    irqs[index].set = true;
    irqs[index].message = *message;
    return KSTATUS_SUCCESS;
}

irq_message_t irq_decode_msi(uint32_t address, uint32_t data) {
    return (irq_message_t){.vector = (uint8_t)data, .dest = (uint8_t)(address >> 12)};
}

static uint32_t used_entries(void) {
    uint32_t used = 0;
    for (uint32_t i = 0; i < ENTRIES; i++) {
        used += irqs[i].used;
    }
    return used;
}

static void set32(uint32_t offset, uint32_t value) {
    memcpy(&config[offset], &value, 4);
}

static void reset(void) {
    gone = false;
    memset(config, 0, sizeof config);
    memset(bar, 0, sizeof bar);
    memset(irqs, 0, sizeof irqs);
    set32(PCI_COMMAND, PCI_COMMAND_MEMORY);
    uint64_t base = (uint64_t)bar;
    set32(PCI_BAR(0), (uint32_t)base | PCI_BAR_TYPE_64);
    set32(PCI_BAR(1), (uint32_t)(base >> 32));
    set32(MSI, 0x0086u << 16 | 0x7005); // 64-bit, up to 8 messages
    set32(MSIX, (TABLE_SIZE - 1) << 16 | 0x9011);
    set32(MSIX + 4, PAGE_SIZE + TABLE_AT);
}

static uint32_t guest_read(uint32_t offset, uint32_t size) {
    uint32_t value;
    return msi_config_read(BDF, offset, size, &value) ? value : pci_read(BDF, offset, size);
}

static void guest_write(uint32_t offset, uint32_t size, uint32_t value) {
    if (!msi_config_write(&guest, BDF, offset, size, value)) {
        pci_write(BDF, offset, size, value);
    }
}

static void test_msi(void) {
    reset();
    guest_write(MSI + 4, 4, 0xFEE09000);
    guest_write(MSI + 8, 4, 0);
    guest_write(MSI + 0xC, 2, 0x4041);
    // Still the guest's own values, and nothing reserved.
    CHECK_EQ(pci_read(BDF, MSI + 4, 4), 0xFEE09000);
    CHECK_EQ(used_entries(), 0);

    guest_write(MSI + 2, 2, 0x0087);
    CHECK_EQ(used_entries(), 1);
    CHECK_EQ(pci_read(BDF, MSI + 2, 2), 0x0087);
    CHECK_EQ(pci_read(BDF, MSI + 4, 4), msi_remapped_address(0));
    CHECK_EQ(pci_read(BDF, MSI + 0xC, 2), 0);
    CHECK_EQ(irqs[0].message.vector, 0x41);
    CHECK_EQ(irqs[0].message.dest, 9);
    CHECK_EQ(guest_read(MSI + 4, 4), 0xFEE09000);
    CHECK_EQ(guest_read(MSI + 0xC, 2), 0x4041);
    CHECK_EQ(guest_read(MSI + 0xD, 1), 0x40);
    CHECK_EQ(guest_read(MSI, 4), 0x00877005);

    // A move to another processor changes the table, not the function.
    guest_write(MSI + 4, 4, 0xFEE48000);
    CHECK_EQ(irqs[0].message.dest, 72);
    CHECK_EQ(pci_read(BDF, MSI + 4, 4), msi_remapped_address(0));

    // A dword write to the header, with 4 messages.
    guest_write(MSI, 4, 0x00A6 << 16);
    CHECK_EQ(used_entries(), 0);
    CHECK_EQ(pci_read(BDF, MSI + 4, 4), 0xFEE48000);
    CHECK_EQ(pci_read(BDF, MSI + 0xC, 2), 0x4041);
    guest_write(MSI, 4, 0x00A7 << 16);
    CHECK_EQ(used_entries(), 4);
    for (uint32_t i = 0; i < 4; i++) {
        CHECK_EQ(irqs[i].message.vector, 0x40 + i);
    }

    // A reset turns it off behind the VMM's back. Either sign of one is enough.
    set32(MSI, 0x00A6u << 16 | 0x7005);
    CHECK_EQ(guest_read(MSI + 4, 4), msi_remapped_address(0));
    CHECK_EQ(used_entries(), 0);
    guest_write(MSI + 4, 4, 0xFEE09000);
    guest_write(MSI, 4, 0x0087 << 16);
    CHECK_EQ(used_entries(), 1);
    set32(MSI + 4, 0);
    CHECK_EQ(guest_read(MSI + 4, 4), 0);
    CHECK_EQ(used_entries(), 0);
}

static uint32_t *hardware(uint32_t entry) {
    return (uint32_t *)&bar[PAGE_SIZE + TABLE_AT + entry * 16];
}

static uint64_t entry_phys(uint32_t entry) {
    return (uint64_t)hardware(entry);
}

static void test_msix(void) {
    reset();
    for (uint32_t i = 0; i < TABLE_SIZE; i++) {
        hardware(i)[3] = 1;
    }
    guest_write(MSIX + 2, 2, 0xC000 | (TABLE_SIZE - 1));
    CHECK_EQ(trapped_phys, entry_phys(0));
    CHECK_EQ(trapped_size, TABLE_SIZE * 16);
    CHECK(msix_traps((uint64_t)bar + PAGE_SIZE) && msix_traps((uint64_t)bar + 2 * PAGE_SIZE - 1));
    CHECK(!msix_traps((uint64_t)bar + PAGE_SIZE - 1));
    CHECK_EQ(used_entries(), 0);

    // Nothing leaves the shadow until the guest unmasks the entry.
    msix_page_write(entry_phys(1), 8, 0xFEE09000);
    msix_page_write(entry_phys(1) + 8, 4, 0x55);
    CHECK_EQ(used_entries(), 0);
    CHECK_EQ(hardware(1)[0], 0);
    CHECK_EQ(msix_page_read(entry_phys(1), 8), 0xFEE09000);
    msix_page_write(entry_phys(1) + 12, 4, 0);
    CHECK_EQ(used_entries(), 1);
    CHECK_EQ(hardware(1)[0], msi_remapped_address(0));
    CHECK_EQ(hardware(1)[2], 0);
    CHECK_EQ(hardware(1)[3], 0);
    CHECK_EQ(irqs[0].message.vector, 0x55);
    CHECK_EQ(msix_page_read(entry_phys(1) + 8, 8), 0x55);

    // As Linux moves one: masked, rewritten, unmasked.
    msix_page_write(entry_phys(1) + 12, 4, 1);
    msix_page_write(entry_phys(1), 4, 0xFEE48000);
    CHECK_EQ(irqs[0].message.dest, 9);
    msix_page_write(entry_phys(1) + 12, 4, 0);
    CHECK_EQ(irqs[0].message.dest, 72);

    // The rest of the page is the device's.
    msix_page_write((uint64_t)bar + PAGE_SIZE + 0x10, 4, 0x12345678);
    CHECK_EQ(*(uint32_t *)&bar[PAGE_SIZE + 0x10], 0x12345678);
    CHECK_EQ(msix_page_read((uint64_t)bar + PAGE_SIZE + 0x12, 2), 0x1234);

    guest_write(MSIX + 2, 2, TABLE_SIZE - 1);
    CHECK_EQ(used_entries(), 0);
    CHECK_EQ(trapped_phys, 0);
    CHECK_EQ(hardware(1)[0], 0xFEE48000);
    CHECK(!msix_traps(entry_phys(0)));
}

static void test_msix_after_reset(void) {
    reset();
    guest_write(MSIX + 2, 2, 0x8000 | (TABLE_SIZE - 1)); // all unmasked
    CHECK_EQ(used_entries(), TABLE_SIZE);
    // The function reset itself. Its table is plain device memory again.
    set32(MSIX, (TABLE_SIZE - 1) << 16 | 0x9011);
    msix_page_write(entry_phys(0), 4, 0x77);
    CHECK_EQ(used_entries(), 0);
    CHECK_EQ(trapped_phys, 0);
    CHECK_EQ(hardware(0)[0], 0x77);

    guest_write(MSIX + 2, 2, 0x8000 | (TABLE_SIZE - 1));
    CHECK_EQ(used_entries(), TABLE_SIZE);
    gone = true; // unplugged
    msix_page_read(entry_phys(0), 4);
    CHECK_EQ(used_entries(), 0);

    // The BAR moved by a multiple of 4 GiB, so only its upper half changed.
    reset();
    guest_write(MSIX + 2, 2, 0x8000 | (TABLE_SIZE - 1));
    CHECK_EQ(used_entries(), TABLE_SIZE);
    set32(PCI_BAR(1), (uint32_t)((uint64_t)bar >> 32) + 1);
    msix_page_write(entry_phys(0), 4, 0x78);
    CHECK_EQ(used_entries(), 0);
    CHECK_EQ(hardware(0)[0], 0x78);
}

static void test_adopt(void) {
    reset();
    set32(MSI, 0x0087u << 16 | 0x7005);
    set32(MSI + 4, 0xFEE09000);
    set32(MSI + 0xC, 0x31);
    set32(MSIX, (0x8000 | (TABLE_SIZE - 1)) << 16 | 0x9011);
    hardware(2)[0] = 0xFEE09000;
    hardware(2)[2] = 0x32;
    for (uint32_t i = 0; i < TABLE_SIZE; i++) {
        hardware(i)[3] = i != 2;
    }
    msi_adopt(&guest, BDF);
    CHECK_EQ(used_entries(), 2);
    CHECK_EQ(irqs[0].message.vector, 0x31);
    CHECK_EQ(irqs[1].message.vector, 0x32);
    CHECK_EQ(guest_read(MSI + 4, 4), 0xFEE09000);
    CHECK_EQ(hardware(2)[0], msi_remapped_address(1));
    CHECK_EQ(msix_page_read(entry_phys(2) + 8, 4), 0x32);
}

int main(void) {
    test_msi();
    test_msix();
    test_msix_after_reset();
    test_adopt();
    return test_result();
}
