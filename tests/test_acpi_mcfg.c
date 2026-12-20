#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "acpi/mcfg.h"
#include "test.h"

// MCFGs are built here one allocation at a time. mcfg_parse() trusts the
// checksum acpi_table_find() already checked, so these tables don't set one.
// The first allocation starts at offset 44, so its 64-bit base is never 8-byte
// aligned: UBSan would flag the read if the structures weren't packed.
static uint8_t table[512] __attribute__((aligned(8)));
static size_t table_len;

static void begin(void) {
    memset(table, 0, sizeof table);
    acpi_mcfg_t mcfg = {.header = {.revision = 1}};
    memcpy(mcfg.header.signature, ACPI_SIG_MCFG, sizeof mcfg.header.signature);
    memcpy(table, &mcfg, sizeof mcfg);
    table_len = sizeof mcfg;
}

static void add(uint64_t base, uint16_t segment, uint8_t bus_start, uint8_t bus_end) {
    mcfg_allocation_t alloc = {.base_phys = base, .segment = segment, .bus_start = bus_start, .bus_end = bus_end};
    memcpy(table + table_len, &alloc, sizeof alloc);
    table_len += sizeof alloc;
}

static const acpi_mcfg_t *end(void) {
    uint32_t length = (uint32_t)table_len;
    memcpy(table + offsetof(acpi_sdt_header_t, length), &length, sizeof length);
    return (const acpi_mcfg_t *)table;
}

// The target's MCFG, dumped from /sys/firmware/acpi/tables/MCFG on its Arch
// install: AMI firmware, OEM "ALASKA", revision 1, 60 bytes. It holds one
// window, for segment 0, buses 00-E0, at 0xC0000000.
static const uint8_t target_mcfg[] = {
#embed "fixtures/target-mcfg.bin"
};

#define TARGET_ECAM_BASE 0xC0000000ull
#define TARGET_BUS_END   0xE0

static void test_target(void) {
    const acpi_mcfg_t *mcfg = (const acpi_mcfg_t *)target_mcfg;
    CHECK(acpi_checksum_ok(target_mcfg, sizeof target_mcfg));
    CHECK_EQ(mcfg->header.length, sizeof target_mcfg);

    mcfg_ecam_t ecam[1];
    uint32_t count = 0;
    CHECK_EQ(mcfg_parse(mcfg, ecam, 1, &count), KSTATUS_SUCCESS);
    CHECK_EQ(count, 1);
    CHECK_EQ(ecam[0].base_phys, TARGET_ECAM_BASE);
    CHECK_EQ(ecam[0].segment, 0);
    CHECK_EQ(ecam[0].bus_start, 0x00);
    CHECK_EQ(ecam[0].bus_end, TARGET_BUS_END);

    // Counting alone gives the same answer.
    uint32_t counted = 0;
    CHECK_EQ(mcfg_parse(mcfg, nullptr, 0, &counted), KSTATUS_SUCCESS);
    CHECK_EQ(counted, count);
}

// Several segments, in table order. A window that starts past bus 0 keeps the
// base firmware gave, which is still the address of bus 0.
static void test_segments(void) {
    begin();
    add(0xE0000000ull, 0, 0x00, 0xFF);
    add(0x3F0000000ull, 1, 0x80, 0xBF);
    const acpi_mcfg_t *mcfg = end();

    mcfg_ecam_t ecam[2];
    uint32_t count = 0;
    CHECK_EQ(mcfg_parse(mcfg, ecam, 2, &count), KSTATUS_SUCCESS);
    CHECK_EQ(count, 2);
    CHECK_EQ(ecam[0].base_phys, 0xE0000000ull);
    CHECK_EQ(ecam[0].bus_end, 0xFF);
    CHECK_EQ(ecam[1].base_phys, 0x3F0000000ull);
    CHECK_EQ(ecam[1].segment, 1);
    CHECK_EQ(ecam[1].bus_start, 0x80);
    CHECK_EQ(ecam[1].bus_end, 0xBF);
}

// A list that is too small is filled up to its capacity, the count still
// comes back, and the call fails. The heap copy lets ASan catch any write past
// the end.
static void test_capacity(void) {
    begin();
    add(0xE0000000ull, 0, 0x00, 0xFF);
    add(0x3F0000000ull, 1, 0x00, 0x3F);
    const acpi_mcfg_t *mcfg = end();

    mcfg_ecam_t *ecam = malloc(sizeof *ecam);
    CHECK(ecam != nullptr);
    uint32_t count = 0;
    CHECK_EQ(mcfg_parse(mcfg, ecam, 1, &count), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(count, 2);
    CHECK_EQ(ecam[0].base_phys, 0xE0000000ull);
    free(ecam);

    mcfg_ecam_t one;
    CHECK_EQ(mcfg_parse(mcfg, &one, 0, &count), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(mcfg_parse(nullptr, nullptr, 0, &count), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(mcfg_parse(mcfg, nullptr, 0, nullptr), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(mcfg_parse(mcfg, nullptr, 1, &count), KSTATUS_INVALID_ARGUMENT);
}

static void set_length(uint32_t length) {
    memcpy(table + offsetof(acpi_sdt_header_t, length), &length, sizeof length);
}

static kstatus_t parse_one(uint64_t base, uint8_t bus_start, uint8_t bus_end) {
    begin();
    add(base, 0, bus_start, bus_end);
    uint32_t count;
    return mcfg_parse(end(), nullptr, 0, &count);
}

static void test_malformed(void) {
    uint32_t count = 0xA5A5A5A5;

    // Shorter than the fixed MCFG fields.
    begin();
    const acpi_mcfg_t *mcfg = end();
    set_length(sizeof(acpi_mcfg_t) - 1);
    CHECK_EQ(mcfg_parse(mcfg, nullptr, 0, &count), KSTATUS_MALFORMED);

    // No allocation at all: the specification requires one or more.
    begin();
    CHECK_EQ(mcfg_parse(end(), nullptr, 0, &count), KSTATUS_MALFORMED);

    // A ragged tail after the last allocation.
    begin();
    add(TARGET_ECAM_BASE, 0, 0x00, TARGET_BUS_END);
    table_len += 8;
    CHECK_EQ(mcfg_parse(end(), nullptr, 0, &count), KSTATUS_MALFORMED);
    begin();
    add(TARGET_ECAM_BASE, 0, 0x00, TARGET_BUS_END);
    table_len -= 1;
    CHECK_EQ(mcfg_parse(end(), nullptr, 0, &count), KSTATUS_MALFORMED);

    // A bus range that runs backwards. A single bus is fine.
    CHECK_EQ(parse_one(TARGET_ECAM_BASE, 0x10, 0x0F), KSTATUS_MALFORMED);
    CHECK_EQ(parse_one(TARGET_ECAM_BASE, 0x10, 0x10), KSTATUS_SUCCESS);

    // Base 0.
    CHECK_EQ(parse_one(0, 0x00, 0xFF), KSTATUS_MALFORMED);

    // A window whose end, base + 256 MiB for 256 buses, doesn't fit in 64
    // bits. One byte lower, or one bus fewer, it does.
    CHECK_EQ(parse_one(0xFFFFFFFFF0000000ull, 0x00, 0xFF), KSTATUS_MALFORMED);
    CHECK_EQ(parse_one(0xFFFFFFFFEFFFFFFFull, 0x00, 0xFF), KSTATUS_SUCCESS);
    CHECK_EQ(parse_one(0xFFFFFFFFF0000000ull, 0x00, 0xFE), KSTATUS_SUCCESS);

    // One bad window fails the table, and nothing is copied.
    begin();
    add(TARGET_ECAM_BASE, 0, 0x00, TARGET_BUS_END);
    add(0, 1, 0x00, 0xFF);
    mcfg_ecam_t ecam[2];
    memset(ecam, 0xA5, sizeof ecam);
    CHECK_EQ(mcfg_parse(end(), ecam, 2, &count), KSTATUS_MALFORMED);
    CHECK_EQ(ecam[0].base_phys, 0xA5A5A5A5A5A5A5A5ull);
    CHECK_EQ(count, 0xA5A5A5A5);
}

int main(void) {
    test_target();
    test_segments();
    test_capacity();
    test_malformed();
    return test_result();
}
