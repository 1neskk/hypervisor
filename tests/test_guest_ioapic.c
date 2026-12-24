#include <string.h>
#include "arch/apic.h"
#include "arch/ioapic.h"
#include "console.h"
#include "guest/ioapic.h"
#include "guest/irq.h"
#include "guest/mmio.h"
#include "mm/page.h"
#include "test.h"
#include "vtd/irte.h"

#define BASE 0xFEC00000ull
#define PINS 24u

static uint64_t entries[PINS];
static uint32_t ended[256];
static uint32_t masks; // writes that masked a pin

uint32_t ioapic_read(uint64_t base_phys, uint32_t reg) {
    CHECK_EQ(base_phys, BASE);
    if (reg == IOAPIC_REG_VERSION) {
        return (PINS - 1) << 16 | 0x20;
    }
    return reg >= 0x10 ? (uint32_t)(entries[(reg - 0x10) / 2] >> (reg % 2 * 32)) : 0;
}

void ioapic_write(uint64_t base_phys, uint32_t reg, uint32_t value) {
    uint32_t shift = reg % 2 * 32;
    uint64_t *entry = &entries[(reg - 0x10) / 2];
    *entry = (*entry & ~(0xFFFFFFFFull << shift)) | (uint64_t)value << shift;
    masks += shift == 0 && (value & IOAPIC_ENTRY_MASKED);
}

void ioapic_end(uint64_t base_phys, uint8_t vector) {
    ended[vector]++;
}

void console_lock(void) {}
void console_unlock(void) {}

static uint16_t allocated;
static irq_message_t messages[PINS];

kstatus_t irq_alloc(uint32_t count, uint16_t source, bool verify, uint16_t *index_out) {
    CHECK_EQ(source, 0x00F7);
    CHECK(verify);
    *index_out = allocated++;
    return KSTATUS_SUCCESS;
}

// Host vectors that differ from the guest's.
kstatus_t irq_set(uint16_t index, uint32_t guest, const irq_message_t *message, uint8_t *host_vector) {
    messages[index] = *message;
    *host_vector = (uint8_t)(0x80 + index);
    return message->delivery == APIC_DELIVERY_SMI ? KSTATUS_NOT_SUPPORTED : KSTATUS_SUCCESS;
}

static const mmio_region_t *region;

kstatus_t mmio_add(guest_t *guest, const mmio_region_t *added) {
    region = added;
    return KSTATUS_SUCCESS;
}

static guest_t guest = {.id = GUEST_0};

static uint32_t guest_read(uint32_t reg) {
    region->write(nullptr, BASE + IOAPIC_SELECT, 4, reg);
    return (uint32_t)region->read(nullptr, BASE + IOAPIC_WINDOW, 4);
}

static void guest_write(uint32_t reg, uint32_t value) {
    region->write(nullptr, BASE + IOAPIC_SELECT, 4, reg);
    region->write(nullptr, BASE + IOAPIC_WINDOW, 4, value);
}

static void setup(void) {
    static madt_ioapic_t listed = {.phys = BASE, .id = 2};
    static dmar_scope_t scope = {.type = DMAR_SCOPE_IOAPIC, .enum_id = 2, .hop_count = 1, .path = {{0x1E, 7}}};
    static acpi_platform_t platform;
    platform.madt.ioapic_count = 1;
    platform.ioapics = &listed;
    platform.dmar.scope_count = 1;
    platform.dmar_scopes = &scope;
    allocated = 0;
    for (uint32_t i = 0; i < PINS; i++) {
        entries[i] = IOAPIC_ENTRY_MASKED;
    }
    entries[2] = 0x0100000000000020;           // edge, vector 0x20, APIC ID 1
    entries[9] = 0x000000000000C030;           // level, and waiting for an EOI
    memset(ended, 0, sizeof ended);
    CHECK_EQ(ioapic_init(&guest, &platform), KSTATUS_SUCCESS);
}

static void test_adopts(void) {
    setup();
    CHECK_EQ(allocated, PINS);
    CHECK_EQ(messages[2].vector, 0x20);
    CHECK_EQ(messages[2].dest, 1);
    CHECK_EQ(entries[2], ioapic_remapped_entry(2) | 0x82);
    CHECK_EQ(entries[9], ioapic_remapped_entry(9) | 0x89 | IOAPIC_ENTRY_LEVEL);
    CHECK_EQ(ended[0x30], 1); // the old vector, which the EOI could no longer name
    CHECK(entries[3] & IOAPIC_ENTRY_MASKED);
    CHECK_EQ(guest_read(0x14), 0x20);
    CHECK_EQ(guest_read(0x15), 0x01000000);
    CHECK_EQ(guest_read(0x22), 0x8030);
}

static void test_level(void) {
    setup();
    guest_write(0x31, 0x09000000);
    guest_write(0x30, 0xA051); // level, active low
    CHECK_EQ(entries[16], ioapic_remapped_entry(16) | 0x90 | IOAPIC_ENTRY_LEVEL | IOAPIC_ENTRY_ACTIVE_LOW);
    CHECK(messages[16].level);
    CHECK_EQ(messages[16].pin, 16);

    ioapic_mask_until_eoi(16);
    CHECK(entries[16] & IOAPIC_ENTRY_MASKED);
    CHECK_EQ(ended[0x90], 1);
    CHECK_EQ(guest_read(0x30), 0xE051); // the guest sees remote IRR, and no mask
    ioapic_guest_eoi(&guest, 0x52);
    CHECK(entries[16] & IOAPIC_ENTRY_MASKED);
    // Moving it while it is in service must not unmask it.
    guest_write(0x31, 0x08000000);
    CHECK(entries[16] & IOAPIC_ENTRY_MASKED);
    CHECK_EQ(messages[16].dest, 8);
    ioapic_guest_eoi(&guest, 0x51);
    CHECK(!(entries[16] & IOAPIC_ENTRY_MASKED));
    CHECK_EQ(guest_read(0x30), 0xA051);

    // The guest masks it before its EOI, which then leaves it masked.
    ioapic_mask_until_eoi(16);
    guest_write(0x30, 0x1A051);
    ioapic_guest_eoi(&guest, 0x51);
    CHECK(entries[16] & IOAPIC_ENTRY_MASKED);

    // The EOI register, and the trick with the trigger mode.
    guest_write(0x30, 0xA051);
    ioapic_mask_until_eoi(16);
    region->write(nullptr, BASE + IOAPIC_EOI, 4, 0x51);
    CHECK(!(entries[16] & IOAPIC_ENTRY_MASKED));
    ioapic_mask_until_eoi(16);
    guest_write(0x30, 0x12051);
    guest_write(0x30, 0xA051);
    CHECK(!(entries[16] & IOAPIC_ENTRY_MASKED));
}

// An edge that comes while its pin is masked is lost, so the VMM may only mask one
// that the guest masked.
static void test_edge(void) {
    setup();
    masks = 0;
    guest_write(0x15, 0x02000000);
    CHECK_EQ(messages[2].dest, 2);
    guest_write(0x14, 0x21);
    CHECK_EQ(messages[2].vector, 0x21);
    CHECK_EQ(entries[2], ioapic_remapped_entry(2) | 0x82);
    CHECK_EQ(masks, 0);
    guest_write(0x14, 0x10021);
    CHECK_EQ(masks, 1);
    CHECK(entries[2] & IOAPIC_ENTRY_MASKED);
    guest_write(0x14, 0x21);
    CHECK_EQ(entries[2], ioapic_remapped_entry(2) | 0x82);

    guest_write(0x14, 0x200); // SMI
    CHECK(entries[2] & IOAPIC_ENTRY_MASKED);
}

static void test_refused(void) {
    setup();
    guest_write(0x18, 0x200); // SMI
    CHECK(entries[4] & IOAPIC_ENTRY_MASKED);
    CHECK_EQ(guest_read(0x18), 0x200);
    CHECK_EQ(guest_read(IOAPIC_REG_VERSION), (PINS - 1) << 16 | 0x20);
}

int main(void) {
    test_adopts();
    test_level();
    test_edge();
    test_refused();
    return test_result();
}
