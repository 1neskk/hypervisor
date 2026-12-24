#include "pci/msi.h"
#include "console.h"
#include "guest/irq.h"
#include "guest/trap.h"
#include "mem.h"
#include "mm/device.h"
#include "mm/hhdm.h"
#include "mm/page.h"
#include "mm/pmm.h"
#include "pci/config.h"
#include "serial.h"
#include "vtd/irte.h"

// PCI Express Base Specification, "MSI Capability Structures"
#define MSI_CONTROL              0x2u
#define MSI_CONTROL_ENABLE       (1u << 0)
#define MSI_CONTROL_CAPABLE(c)   (((c) >> 1) & 7u) // log2 of the messages it can send
#define MSI_CONTROL_ENABLED(c)   (((c) >> 4) & 7u) // log2 of those the guest allows
#define MSI_CONTROL_64           (1u << 7)
#define MSI_ADDRESS              0x4u
#define MSI_ADDRESS_HIGH         0x8u
#define MSI_DATA(control)        ((control) & MSI_CONTROL_64 ? 0xCu : 0x8u)
#define MSI_MESSAGES_LOG2_MAX    5u
#define MSI_IMAGE_SIZE           16u

// PCI Express Base Specification, "MSI-X Capability and Table Structure"
#define MSIX_CONTROL             0x2u
#define MSIX_CONTROL_ENABLE      (1u << 15)
#define MSIX_CONTROL_COUNT(c)    (((c) & 0x7FFu) + 1)
#define MSIX_TABLE               0x4u
#define MSIX_TABLE_BAR_MASK      0x7u
#define MSIX_ENTRY_SIZE          16u
#define MSIX_ENTRY_CONTROL       3u // which dword
#define MSIX_ENTRY_MASKED        (1u << 0)

#define FUNCTIONS_MAX 64u
#define NO_INDEX      0xFFFFu

// MSI, while the function has it enabled.
typedef struct {
    guest_t *guest; // null for a free slot
    uint16_t bdf;
    uint16_t index;
    uint32_t count;
    uint32_t cap;
    uint32_t address, address_high, data; // the guest's
} msi_t;

typedef struct {
    uint32_t fields[3]; // the guest's address, upper address and data
    uint16_t index;     // NO_INDEX until the guest first unmasks the entry
    bool     changed;   // since the entry was last given to irq_set()
} msix_entry_t;

// MSI-X, while the function has it enabled.
typedef struct {
    guest_t      *guest; // null for a free slot
    uint16_t      bdf;
    uint32_t      cap;
    uint64_t      table_phys;
    uint32_t      count;
    msix_entry_t *entries;
    uint64_t      entries_phys;
    volatile uint32_t *table;
} msix_t;

static msi_t msis[FUNCTIONS_MAX];
static msix_t msixs[FUNCTIONS_MAX];

static void report(uint16_t bdf, const char *problem) {
    console_lock();
    puts("[pci] WARNING: requester ");
    puthex(bdf);
    puts(problem);
    console_unlock();
}

// Devices behind a PCIe-to-PCI bridge send their messages with the bridge's ID, so
// those can't be checked. They are the ones off bus 0 without the PCIe capability.
// VT-d 4.0, "Interrupts Originating from Devices Behind PCI Express-to-PCI Bridges"
static bool can_verify(uint16_t bdf) {
    return (bdf >> 8) == 0 || pci_find_capability(bdf, PCI_CAP_EXPRESS) != 0;
}

static msi_t *find_msi(uint16_t bdf) {
    for (uint32_t i = 0; i < FUNCTIONS_MAX; i++) {
        if (msis[i].guest && msis[i].bdf == bdf) {
            return &msis[i];
        }
    }
    return nullptr;
}

static msix_t *find_msix(uint16_t bdf) {
    for (uint32_t i = 0; i < FUNCTIONS_MAX; i++) {
        if (msixs[i].guest && msixs[i].bdf == bdf) {
            return &msixs[i];
        }
    }
    return nullptr;
}

static void drop_msi(msi_t *msi) {
    irq_free(msi->index, msi->count);
    msi->guest = nullptr;
}

// A reset disables MSI behind the VMM's back, and the registers are then the
// function's again.
static msi_t *live_msi(uint16_t bdf) {
    msi_t *msi = find_msi(bdf);
    if (msi
        && (!pci_present(bdf) || !(pci_read(bdf, msi->cap + MSI_CONTROL, 2) & MSI_CONTROL_ENABLE)
            || pci_read(bdf, msi->cap + MSI_ADDRESS, 4) != msi_remapped_address(msi->index))) {
        drop_msi(msi);
        return nullptr;
    }
    return msi;
}

static void put32(uint8_t *image, uint32_t offset, uint32_t value) {
    memcpy(&image[offset], &value, sizeof value);
}

static uint32_t get32(const uint8_t *image, uint32_t offset) {
    uint32_t value;
    memcpy(&value, &image[offset], sizeof value);
    return value;
}

// The capability's first 16 bytes as the guest sees them.
static void msi_image(uint16_t bdf, uint32_t cap, const msi_t *msi, uint8_t image[MSI_IMAGE_SIZE]) {
    for (uint32_t i = 0; i < MSI_IMAGE_SIZE; i += 4) {
        put32(image, i, pci_read(bdf, cap + i, 4));
    }
    if (msi) {
        uint32_t control = get32(image, 0) >> 16;
        put32(image, MSI_ADDRESS, msi->address);
        if (control & MSI_CONTROL_64) {
            put32(image, MSI_ADDRESS_HIGH, msi->address_high);
        }
        memcpy(&image[MSI_DATA(control)], &msi->data, sizeof(uint16_t));
    }
}

static uint32_t msi_size(uint32_t control) {
    return MSI_DATA(control) + 2;
}

static void write_msi_message(uint16_t bdf, uint32_t cap, uint32_t control, uint32_t address, uint32_t high,
                              uint32_t data) {
    pci_write(bdf, cap + MSI_ADDRESS, 4, address);
    if (control & MSI_CONTROL_64) {
        pci_write(bdf, cap + MSI_ADDRESS_HIGH, 4, high);
    }
    pci_write(bdf, cap + MSI_DATA(control), 2, data);
}

static void route_msi(const msi_t *msi) {
    for (uint32_t i = 0; i < msi->count; i++) {
        // The function puts the message's number in the data's low bits.
        irq_message_t message = irq_decode_msi(msi->address, (msi->data & ~(msi->count - 1)) | i);
        if (kstatus_failed(irq_set((uint16_t)(msi->index + i), msi->guest->id, &message, nullptr))) {
            report(msi->bdf, " asked for an MSI the VMM can't send. Blocked it.\n");
        }
    }
}

static msi_t *start_msi(guest_t *guest, uint16_t bdf, uint32_t cap, uint32_t control) {
    msi_t *msi = nullptr;
    for (uint32_t i = 0; i < FUNCTIONS_MAX && !msi; i++) {
        msi = msis[i].guest ? nullptr : &msis[i];
    }
    uint32_t log2 = MSI_CONTROL_ENABLED(control);
    log2 = log2 < MSI_MESSAGES_LOG2_MAX ? log2 : MSI_MESSAGES_LOG2_MAX;
    uint16_t index;
    if (!msi || kstatus_failed(irq_alloc(1u << log2, bdf, can_verify(bdf), &index))) {
        return nullptr;
    }
    *msi = (msi_t){.guest = guest, .bdf = bdf, .index = index, .count = 1u << log2, .cap = cap};
    return msi;
}

static void set_msi(guest_t *guest, uint16_t bdf, uint32_t cap, msi_t *msi, const uint8_t image[MSI_IMAGE_SIZE]) {
    uint32_t control = get32(image, 0) >> 16;
    uint32_t address = get32(image, MSI_ADDRESS);
    uint32_t high = control & MSI_CONTROL_64 ? get32(image, MSI_ADDRESS_HIGH) : 0;
    uint32_t data = get32(image, MSI_DATA(control)) & 0xFFFF;

    if (msi && (!(control & MSI_CONTROL_ENABLE) || msi->count != 1u << MSI_CONTROL_ENABLED(control))) {
        pci_write(bdf, cap + MSI_CONTROL, 2, control & ~MSI_CONTROL_ENABLE);
        drop_msi(msi);
        msi = nullptr;
    }
    if (!(control & MSI_CONTROL_ENABLE)) {
        write_msi_message(bdf, cap, control, address, high, data);
        pci_write(bdf, cap + MSI_CONTROL, 2, control);
        return;
    }

    bool fresh = !msi;
    msi = msi ? msi : start_msi(guest, bdf, cap, control);
    if (!msi) {
        report(bdf, " gets no MSI: the VMM is out of table entries.\n");
        return;
    }
    msi->address = address;
    msi->address_high = high;
    msi->data = data;
    route_msi(msi);
    if (fresh) {
        write_msi_message(bdf, cap, control, msi_remapped_address(msi->index), 0, 0);
    }
    pci_write(bdf, cap + MSI_CONTROL, 2, control);
}

// The table is where a BAR points, at an offset. 0 if the BAR isn't a memory one.
static uint64_t msix_table_phys(uint16_t bdf, uint32_t cap) {
    uint32_t table = pci_read(bdf, cap + MSIX_TABLE, 4);
    uint32_t bar = PCI_BAR(table & MSIX_TABLE_BAR_MASK);
    uint32_t low = pci_read(bdf, bar, 4);
    if ((table & MSIX_TABLE_BAR_MASK) >= PCI_BAR_COUNT || (low & PCI_BAR_IO)) {
        return 0;
    }
    uint64_t base = low & PCI_BAR_ADDRESS_MASK;
    if ((low & PCI_BAR_TYPE_MASK) == PCI_BAR_TYPE_64) {
        base |= (uint64_t)pci_read(bdf, bar + 4, 4) << 32;
    }
    return base ? base + (table & ~MSIX_TABLE_BAR_MASK) : 0;
}

static uint64_t entries_pages(uint32_t count) {
    return (count * sizeof(msix_entry_t) + PAGE_SIZE - 1) / PAGE_SIZE;
}

static void free_msix(msix_t *msix) {
    for (uint32_t i = 0; i < msix->count; i++) {
        if (msix->entries[i].index != NO_INDEX) {
            irq_free(msix->entries[i].index, 1);
        }
    }
    if (kstatus_failed(trap_pages(msix->guest, msix->table_phys, msix->count * MSIX_ENTRY_SIZE, false))) {
        report(msix->bdf, "'s MSI-X table stays trapped.\n");
    }
    pmm_free(msix->entries_phys, entries_pages(msix->count));
    msix->guest = nullptr;
}

// After a reset, or once the device is gone or its BAR moved, the pages are no
// longer an MSI-X table that the VMM set up.
static bool msix_is_live(const msix_t *msix) {
    return pci_present(msix->bdf) && (pci_read(msix->bdf, msix->cap + MSIX_CONTROL, 2) & MSIX_CONTROL_ENABLE)
           && msix_table_phys(msix->bdf, msix->cap) == msix->table_phys;
}

// Gives the entry its place in the remapping table, and the hardware the message
// that names it, which never changes after that.
static void route_msix(msix_t *msix, uint32_t i) {
    msix_entry_t *entry = &msix->entries[i];
    if (entry->index == NO_INDEX) {
        if (kstatus_failed(irq_alloc(1, msix->bdf, can_verify(msix->bdf), &entry->index))) {
            entry->index = NO_INDEX;
            report(msix->bdf, " gets no MSI-X message: the VMM is out of table entries.\n");
            return;
        }
        volatile uint32_t *hardware = &msix->table[i * 4];
        hardware[0] = msi_remapped_address(entry->index);
        hardware[1] = 0;
        hardware[2] = 0;
    }
    irq_message_t message = irq_decode_msi(entry->fields[0], entry->fields[2]);
    if (kstatus_failed(irq_set(entry->index, msix->guest->id, &message, nullptr))) {
        report(msix->bdf, " asked for an MSI-X message the VMM can't send. Blocked it.\n");
    }
    entry->changed = false;
}

static bool start_msix(guest_t *guest, uint16_t bdf, uint32_t cap, uint32_t control) {
    msix_t *msix = nullptr;
    for (uint32_t i = 0; i < FUNCTIONS_MAX && !msix; i++) {
        msix = msixs[i].guest ? nullptr : &msixs[i];
    }
    uint64_t table_phys = msix_table_phys(bdf, cap);
    uint32_t count = MSIX_CONTROL_COUNT(control);
    uint64_t size = count * MSIX_ENTRY_SIZE;
    volatile uint32_t *table = table_phys ? device_map(table_phys, size) : nullptr;
    uint64_t entries_phys;
    if (!msix || !table || kstatus_failed(pmm_alloc(entries_pages(count), PAGE_SIZE, &entries_phys))) {
        return false;
    }
    *msix = (msix_t){
        .guest = guest, .bdf = bdf, .cap = cap, .table_phys = table_phys, .count = count, .entries = phys_to_virt(entries_phys), .entries_phys = entries_phys,
        .table = table,
    };
    for (uint32_t i = 0; i < count; i++) {
        msix->entries[i].index = NO_INDEX;
    }
    if (kstatus_failed(trap_pages(guest, table_phys, size, true))) {
        free_msix(msix);
        return false;
    }

    if (!(pci_read(bdf, PCI_COMMAND, 2) & PCI_COMMAND_MEMORY)) {
        return true; // nothing there to read, and the reset state is all masked
    }
    for (uint32_t i = 0; i < count; i++) {
        for (uint32_t field = 0; field < 3; field++) {
            msix->entries[i].fields[field] = table[i * 4 + field];
        }
        msix->entries[i].changed = true;
        if (!(table[i * 4 + MSIX_ENTRY_CONTROL] & MSIX_ENTRY_MASKED)) {
            route_msix(msix, i);
        }
    }
    return true;
}

static void stop_msix(msix_t *msix) {
    for (uint32_t i = 0; i < msix->count; i++) {
        for (uint32_t field = 0; field < 3 && msix->entries[i].index != NO_INDEX; field++) {
            msix->table[i * 4 + field] = msix->entries[i].fields[field];
        }
    }
    free_msix(msix);
}

static void set_msix_control(guest_t *guest, uint16_t bdf, uint32_t cap, uint32_t control) {
    msix_t *msix = find_msix(bdf);
    if (msix && !msix_is_live(msix)) {
        free_msix(msix);
        msix = nullptr;
    }
    if ((control & MSIX_CONTROL_ENABLE) && !msix && !start_msix(guest, bdf, cap, pci_read(bdf, cap + MSIX_CONTROL, 2))) {
        report(bdf, " gets no MSI-X: the VMM can't shadow its table.\n");
        return;
    }
    pci_write(bdf, cap + MSIX_CONTROL, 2, control);
    if (msix && !(control & MSIX_CONTROL_ENABLE)) {
        stop_msix(msix);
    }
}

void msi_adopt(guest_t *guest, uint16_t bdf) {
    uint32_t cap = pci_find_capability(bdf, PCI_CAP_MSI);
    if (cap && (pci_read(bdf, cap + MSI_CONTROL, 2) & MSI_CONTROL_ENABLE)) {
        uint8_t image[MSI_IMAGE_SIZE];
        msi_image(bdf, cap, nullptr, image);
        set_msi(guest, bdf, cap, nullptr, image);
    }
    cap = pci_find_capability(bdf, PCI_CAP_MSIX);
    uint32_t control = cap ? pci_read(bdf, cap + MSIX_CONTROL, 2) : 0;
    if (control & MSIX_CONTROL_ENABLE) {
        set_msix_control(guest, bdf, cap, control);
    }
}

bool msi_config_read(uint16_t bdf, uint32_t offset, uint32_t size, uint32_t *value_out) {
    if (!find_msi(bdf)) {
        return false; // the common case, without a look at the hardware
    }
    const msi_t *msi = live_msi(bdf);
    if (!msi || offset < msi->cap || offset + size > msi->cap + MSI_IMAGE_SIZE) {
        return false;
    }
    uint8_t image[MSI_IMAGE_SIZE];
    msi_image(bdf, msi->cap, msi, image);
    *value_out = 0;
    memcpy(value_out, &image[offset - msi->cap], size);
    return true;
}

bool msi_config_write(guest_t *guest, uint16_t bdf, uint32_t offset, uint32_t size, uint32_t value) {
    uint32_t cap = pci_find_capability(bdf, PCI_CAP_MSI);
    if (cap && offset + size > cap + MSI_CONTROL
        && offset < cap + msi_size(pci_read(bdf, cap + MSI_CONTROL, 2))) {
        msi_t *msi = live_msi(bdf);
        uint8_t image[MSI_IMAGE_SIZE];
        msi_image(bdf, cap, msi, image);
        uint32_t control = get32(image, 0) >> 16;
        memcpy(&image[offset - cap], &value, size);
        // Software can write only the two fields of the control register.
        const uint32_t writable = MSI_CONTROL_ENABLE | 7u << 4;
        control = (control & ~writable) | ((get32(image, 0) >> 16) & writable);
        memcpy(&image[MSI_CONTROL], &control, sizeof(uint16_t));
        set_msi(guest, bdf, cap, msi, image);
        return true;
    }

    cap = pci_find_capability(bdf, PCI_CAP_MSIX);
    if (cap && offset + size > cap + MSIX_CONTROL && offset < cap + MSIX_TABLE) {
        uint8_t image[4];
        put32(image, 0, pci_read(bdf, cap, 4));
        memcpy(&image[offset - cap], &value, size);
        set_msix_control(guest, bdf, cap, get32(image, 0) >> 16);
        return true;
    }
    return false;
}

static msix_t *msix_at(uint64_t phys) {
    for (uint32_t i = 0; i < FUNCTIONS_MAX; i++) {
        const msix_t *msix = &msixs[i];
        uint64_t first = msix->table_phys & ~PAGE_MASK;
        uint64_t end = (msix->table_phys + msix->count * MSIX_ENTRY_SIZE + PAGE_MASK) & ~PAGE_MASK;
        if (msix->guest && phys >= first && phys < end) {
            return &msixs[i];
        }
    }
    return nullptr;
}

bool msix_traps(uint64_t phys) {
    return msix_at(phys) != nullptr;
}

// Null, and the pages free again, if the table behind them is gone.
static msix_t *live_msix_at(uint64_t phys) {
    msix_t *msix = msix_at(phys);
    if (msix && !msix_is_live(msix)) {
        free_msix(msix);
        return nullptr;
    }
    return msix;
}

static uint64_t read_device(uint64_t phys, uint32_t size) {
    const volatile void *at = device_map(phys, size);
    if (!at) {
        return UINT64_MAX;
    }
    switch (size) {
    case 1:  return *(const volatile uint8_t *)at;
    case 2:  return *(const volatile uint16_t *)at;
    case 4:  return *(const volatile uint32_t *)at;
    default: return *(const volatile uint64_t *)at;
    }
}

static void write_device(uint64_t phys, uint32_t size, uint64_t value) {
    volatile void *at = device_map(phys, size);
    if (!at) {
        return;
    }
    switch (size) {
    case 1:  *(volatile uint8_t *)at = (uint8_t)value; break;
    case 2:  *(volatile uint16_t *)at = (uint16_t)value; break;
    case 4:  *(volatile uint32_t *)at = (uint32_t)value; break;
    default: *(volatile uint64_t *)at = value; break;
    }
}

// Software may only use whole dwords or qwords in the table.
static bool in_table(const msix_t *msix, uint64_t phys, uint32_t size) {
    return msix && phys >= msix->table_phys && phys < msix->table_phys + msix->count * MSIX_ENTRY_SIZE
           && size >= sizeof(uint32_t) && phys % size == 0;
}

uint64_t msix_page_read(uint64_t phys, uint32_t size) {
    const msix_t *msix = live_msix_at(phys);
    if (!in_table(msix, phys, size)) {
        return read_device(phys, size);
    }
    uint64_t value = 0;
    for (uint32_t i = 0; i < size / 4; i++) {
        uint32_t dword = (uint32_t)((phys - msix->table_phys) / 4) + i;
        uint32_t field = dword % 4;
        uint32_t part = field == MSIX_ENTRY_CONTROL ? msix->table[dword] : msix->entries[dword / 4].fields[field];
        value |= (uint64_t)part << (32 * i);
    }
    return value;
}

void msix_page_write(uint64_t phys, uint32_t size, uint64_t value) {
    msix_t *msix = live_msix_at(phys);
    if (!in_table(msix, phys, size)) {
        write_device(phys, size, value);
        return;
    }
    for (uint32_t i = 0; i < size / 4; i++) {
        uint32_t dword = (uint32_t)((phys - msix->table_phys) / 4) + i;
        uint32_t part = (uint32_t)(value >> (32 * i));
        msix_entry_t *entry = &msix->entries[dword / 4];
        volatile uint32_t *control = &msix->table[dword / 4 * 4 + MSIX_ENTRY_CONTROL];
        if (dword % 4 != MSIX_ENTRY_CONTROL) {
            entry->changed |= entry->fields[dword % 4] != part;
            entry->fields[dword % 4] = part;
            if (entry->changed && !(*control & MSIX_ENTRY_MASKED)) {
                route_msix(msix, dword / 4);
            }
        } else {
            if (!(part & MSIX_ENTRY_MASKED) && (entry->changed || entry->index == NO_INDEX)) {
                route_msix(msix, dword / 4);
            }
            *control = part;
        }
    }
}
