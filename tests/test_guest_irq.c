#include <string.h>
#include "arch/apic.h"
#include "guest/irq.h"
#include "mm/page.h"
#include "mm/pmm.h"
#include "test.h"
#include "vtd/irte.h"
#include "vtd/vtd.h"

// Two processors of a machine whose APIC IDs have gaps.
#define CPUS 2u
static percpu_t cpus[CPUS];
static vcpu_t vcpus[CPUS];
static uint32_t apics[CPUS][XAPIC_SIZE / 4];

uint64_t hhdm_offset;

uint32_t percpu_count(void) {
    return CPUS;
}

percpu_t *percpu_get(uint32_t index) {
    return &cpus[index];
}

static _Alignas(PAGE_SIZE) uint8_t pool[8 * PAGE_SIZE];

kstatus_t pmm_alloc(uint64_t count, uint64_t align, uint64_t *phys_out) {
    CHECK(count <= 8 && align == PAGE_SIZE);
    memset(pool, 0, sizeof pool);
    *phys_out = (uint64_t)pool;
    return KSTATUS_SUCCESS;
}

static vtd_entry_t irt[IRT_ENTRIES];

void vtd_write_irte(uint16_t index, vtd_entry_t value) {
    irt[index] = value;
}

static void setup(bool with_vcpus) {
    memset(irt, 0, sizeof irt);
    for (uint32_t i = 0; i < CPUS; i++) {
        memset(&vcpus[i], 0, sizeof vcpus[i]);
        cpus[i].index = i;
        cpus[i].apic_id = i * 72;
        cpus[i].vcpus[GUEST_0] = with_vcpus ? &vcpus[i] : nullptr;
        vcpus[i].apic = apics[i];
        vapic_reset(apics[i], (uint8_t)cpus[i].apic_id);
        vapic_set(apics[i], APIC_LDR, 1u << i << 24);
    }
    CHECK_EQ(irq_init(), KSTATUS_SUCCESS);
}

static uint8_t host_vector(uint16_t index) {
    return (uint8_t)(irt[index].low >> 16);
}

static void test_fixed(void) {
    setup(true);
    uint16_t index;
    CHECK_EQ(irq_alloc(1, 0x0208, true, &index), KSTATUS_SUCCESS);
    irq_message_t message = irq_decode_msi(0xFEE48000, 0x0051);
    CHECK_EQ(message.dest, 72);
    CHECK_EQ(message.vector, 0x51);
    uint8_t vector;
    CHECK_EQ(irq_set(index, GUEST_0, &message, &vector), KSTATUS_SUCCESS);
    // Present, fixed, edge, that vector, x2APIC ID 72, and the source checked.
    CHECK_EQ(irt[index].low, 1ull | (uint64_t)vector << 16 | 72ull << 32);
    CHECK_EQ(irt[index].high, 0x0208 | 1ull << 18);
    irq_route_t route = irq_route(1, vector);
    CHECK(route.known && !route.level);
    CHECK_EQ(route.vector, 0x51);
    CHECK_EQ(route.guest, GUEST_0);
    CHECK(!irq_route(0, vector).known);

    // The same message again keeps its vector. Another one gets a new one, and the old
    // route stays for an interrupt on its way.
    CHECK_EQ(irq_set(index, GUEST_0, &message, nullptr), KSTATUS_SUCCESS);
    CHECK_EQ(host_vector(index), vector);
    message.vector = 0x61;
    CHECK_EQ(irq_set(index, GUEST_0, &message, nullptr), KSTATUS_SUCCESS);
    CHECK(host_vector(index) != vector);
    CHECK_EQ(irq_route(1, vector).vector, 0x51);
    CHECK_EQ(irq_route(1, host_vector(index)).vector, 0x61);

    irq_free(index, 1);
    CHECK_EQ(irt[index].low, 0);
}

static void test_destinations(void) {
    setup(true);
    uint16_t index;
    CHECK_EQ(irq_alloc(1, 0, false, &index), KSTATUS_SUCCESS);
    irq_message_t message = irq_decode_msi(0xFEE02004, 0x0151); // logical 2, lowest priority
    CHECK(message.logical);
    CHECK_EQ(irq_set(index, GUEST_0, &message, nullptr), KSTATUS_SUCCESS);
    CHECK_EQ(irt[index].low >> 32, 72);
    CHECK_EQ(irt[index].low >> 5 & 7, 0); // always fixed to the one it picked
    CHECK_EQ(irt[index].high, 0);
    message.dest = 3;
    CHECK_EQ(irq_set(index, GUEST_0, &message, nullptr), KSTATUS_SUCCESS);
    CHECK_EQ(irt[index].low >> 32, 0);
    message.dest = 0x80; // nobody
    CHECK_EQ(irq_set(index, GUEST_0, &message, nullptr), KSTATUS_SUCCESS);
    CHECK_EQ(irt[index].low >> 32, 0);

    // Before the vCPUs exist, only the physical ID counts.
    setup(false);
    CHECK_EQ(irq_alloc(1, 0, false, &index), KSTATUS_SUCCESS);
    message = irq_decode_msi(0xFEE48000, 0x51);
    CHECK_EQ(irq_set(index, GUEST_0, &message, nullptr), KSTATUS_SUCCESS);
    CHECK_EQ(irt[index].low >> 32, 72);
}

static void test_delivery_modes(void) {
    setup(true);
    uint16_t index;
    CHECK_EQ(irq_alloc(1, 0, false, &index), KSTATUS_SUCCESS);
    irq_message_t message = irq_decode_msi(0xFEE00000, 0x0400);
    CHECK_EQ(irq_set(index, GUEST_0, &message, nullptr), KSTATUS_SUCCESS);
    CHECK_EQ(irt[index].low, 1ull | 4ull << 5);
    static const uint32_t refused[] = {APIC_DELIVERY_SMI, APIC_DELIVERY_INIT, APIC_DELIVERY_STARTUP, 3};
    for (size_t i = 0; i < 4; i++) {
        message.delivery = APIC_DELIVERY_FIXED;
        CHECK_EQ(irq_set(index, GUEST_0, &message, nullptr), KSTATUS_SUCCESS);
        CHECK(irt[index].low & 1);
        message.delivery = (uint8_t)refused[i];
        CHECK_EQ(irq_set(index, GUEST_0, &message, nullptr), KSTATUS_NOT_SUPPORTED);
        CHECK_EQ(irt[index].low, 0);
    }

    message = (irq_message_t){.vector = 0x30, .level = true, .pin = 0x109};
    uint8_t vector;
    CHECK_EQ(irq_set(index, GUEST_0, &message, &vector), KSTATUS_SUCCESS);
    CHECK(irt[index].low & 1ull << 4);
    CHECK(irq_route(0, vector).level);
    CHECK_EQ(irq_route(0, vector).pin, 0x109);
}

static void test_exhaustion(void) {
    setup(true);
    // A block is aligned to its size, as multiple-message MSI needs.
    uint16_t one, block;
    CHECK_EQ(irq_alloc(1, 0, false, &one), KSTATUS_SUCCESS);
    CHECK_EQ(irq_alloc(32, 0, false, &block), KSTATUS_SUCCESS);
    CHECK_EQ(block % 32, 0);
    CHECK(block > one);

    // One processor has as many vectors as the VMM leaves, each used once.
    bool seen[256] = {0};
    uint16_t indices[256];
    irq_message_t message = {.vector = 0x40};
    uint32_t count = 0;
    for (;; count++) {
        CHECK_EQ(irq_alloc(1, 0, false, &indices[count]), KSTATUS_SUCCESS);
        if (kstatus_failed(irq_set(indices[count], GUEST_0, &message, nullptr))) {
            break;
        }
        uint8_t vector = host_vector(indices[count]);
        CHECK(vector >= 0x20 && vector < HOST_VECTOR_FIRST_VMM && !seen[vector]);
        seen[vector] = true;
    }
    CHECK_EQ(count, HOST_VECTOR_FIRST_VMM - 0x20);
    CHECK_EQ(irt[indices[count]].low, 0);
    irq_free(indices[7], 1);
    CHECK_EQ(irq_set(indices[count], GUEST_0, &message, nullptr), KSTATUS_SUCCESS);

    while (kstatus_succeeded(irq_alloc(32, 0, false, &block))) {
        CHECK(block + 32u <= IRT_ENTRIES);
    }
    irq_free(block, 32);
    CHECK_EQ(irq_alloc(32, 0, false, &one), KSTATUS_SUCCESS);
    CHECK_EQ(one, block);
}

static void test_formats(void) {
    CHECK_EQ(msi_remapped_address(0), 0xFEE00018);
    CHECK_EQ(msi_remapped_address(1), 0xFEE00038);
    CHECK_EQ(msi_remapped_address(0x8001), 0xFEE0003C);
    CHECK_EQ(ioapic_remapped_entry(1), 3ull << 48);
    CHECK_EQ(ioapic_remapped_entry(0x8000), 1ull << 48 | 1ull << 11);
}

int main(void) {
    test_fixed();
    test_destinations();
    test_delivery_modes();
    test_exhaustion();
    test_formats();
    return test_result();
}
