#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "acpi/tables.h"
#include "test.h"

// Fake physical memory, read through fake_map() as the kernel reads the HHDM. A
// read that leaves the window fails, so a parser that overruns shows.
#define FAKE_BASE 0x7FE00000ull
#define FAKE_SIZE 0x4000ull
static uint8_t fake_mem[FAKE_SIZE] __attribute__((aligned(4096)));

static const void *fake_map(void *ctx, uint64_t phys, uint64_t len) {
    (void)ctx;
    if (phys < FAKE_BASE || len > FAKE_SIZE || phys - FAKE_BASE > FAKE_SIZE - len) {
        return nullptr;
    }
    return fake_mem + (phys - FAKE_BASE);
}

static uint8_t *at(uint64_t phys) {
    return fake_mem + (phys - FAKE_BASE);
}

// The XSDT is 8-byte aligned, so its entries, at offset 36, are not.
#define RSDP_PHYS  (FAKE_BASE + 0x000)
#define XSDT_PHYS  (FAKE_BASE + 0x100)
#define RSDT_PHYS  (FAKE_BASE + 0x200)
#define FACP_PHYS  (FAKE_BASE + 0x400)
#define APIC_PHYS  (FAKE_BASE + 0x600)
#define SSDT1_PHYS (FAKE_BASE + 0x800)
#define SSDT2_PHYS (FAKE_BASE + 0xA00)
#define HPET_PHYS  (FAKE_BASE + 0xC00) // in memory, but no root lists it
#define OUTSIDE    (FAKE_BASE + FAKE_SIZE + 0x1000)

static void set_checksum(uint8_t *bytes, size_t len, size_t checksum_offset) {
    bytes[checksum_offset] = 0;
    uint8_t sum = 0;
    for (size_t i = 0; i < len; i++) {
        sum += bytes[i];
    }
    bytes[checksum_offset] = (uint8_t)-sum;
}

static void set_length(uint64_t phys, uint32_t length) {
    memcpy(at(phys) + offsetof(acpi_sdt_header_t, length), &length, sizeof length);
}

static void put_table(uint64_t phys, const char *sig, const void *body, uint32_t body_len) {
    acpi_sdt_header_t header = {
        .length = (uint32_t)sizeof header + body_len,
        .revision = 1,
        .oem_revision = 1,
        .creator_id = 0x4C544E49, // "INTL"
        .creator_revision = 0x20230628,
    };
    memcpy(header.signature, sig, sizeof header.signature);
    memcpy(header.oem_id, "HVTEST", sizeof header.oem_id);
    memcpy(header.oem_table_id, "HVTABLES", sizeof header.oem_table_id);
    memcpy(at(phys), &header, sizeof header);
    memcpy(at(phys) + sizeof header, body, body_len);
    set_checksum(at(phys), header.length, offsetof(acpi_sdt_header_t, checksum));
}

static void put_body_table(uint64_t phys, const char *sig) {
    uint8_t body[64];
    for (size_t i = 0; i < sizeof body; i++) {
        body[i] = (uint8_t)(i * 7 + sig[0]);
    }
    put_table(phys, sig, body, sizeof body);
}

static void put_rsdp(uint64_t phys, uint8_t revision, uint32_t rsdt_phys, uint64_t xsdt_phys) {
    acpi_rsdp_t rsdp = {
        .revision = revision,
        .rsdt_phys = rsdt_phys,
        .length = sizeof rsdp,
        .xsdt_phys = xsdt_phys,
    };
    memcpy(rsdp.signature, ACPI_RSDP_SIGNATURE, sizeof rsdp.signature);
    memcpy(rsdp.oem_id, "HVTEST", sizeof rsdp.oem_id);

    // An ACPI 1.0 RSDP is only the first 20 bytes. The extended checksum covers
    // the first one, so it goes second.
    memcpy(at(phys), &rsdp, revision >= ACPI_RSDP_REVISION_2 ? sizeof rsdp : ACPI_RSDP_V1_SIZE);
    set_checksum(at(phys), ACPI_RSDP_V1_SIZE, offsetof(acpi_rsdp_t, checksum));
    if (revision >= ACPI_RSDP_REVISION_2) {
        set_checksum(at(phys), sizeof rsdp, offsetof(acpi_rsdp_t, ext_checksum));
    }
}

static void put_xsdt(const uint64_t *entries, uint32_t count) {
    put_table(XSDT_PHYS, ACPI_SIG_XSDT, entries, count * (uint32_t)sizeof entries[0]);
}

static void put_rsdt(const uint32_t *entries, uint32_t count) {
    put_table(RSDT_PHYS, ACPI_SIG_RSDT, entries, count * (uint32_t)sizeof entries[0]);
}

// The XSDT lists four tables and the RSDT only two, so a test can tell which root
// was used.
static void standard_layout(void) {
    memset(fake_mem, 0, sizeof fake_mem);
    put_body_table(FACP_PHYS, "FACP");
    put_body_table(APIC_PHYS, "APIC");
    put_body_table(SSDT1_PHYS, "SSDT");
    put_body_table(SSDT2_PHYS, "SSDT");
    put_body_table(HPET_PHYS, "HPET");

    const uint64_t xsdt[] = {FACP_PHYS, APIC_PHYS, SSDT1_PHYS, SSDT2_PHYS};
    put_xsdt(xsdt, 4);
    const uint32_t rsdt[] = {FACP_PHYS, APIC_PHYS};
    put_rsdt(rsdt, 2);
    put_rsdp(RSDP_PHYS, ACPI_RSDP_REVISION_2, RSDT_PHYS, XSDT_PHYS);
}

static void test_uses_the_xsdt(void) {
    standard_layout();
    acpi_tables_t tables;
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_SUCCESS);
    CHECK(tables.xsdt);
    CHECK_EQ(tables.root_phys, XSDT_PHYS);
    CHECK_EQ(tables.rsdp_phys, RSDP_PHYS);
    CHECK_EQ(tables.rsdp_revision, ACPI_RSDP_REVISION_2);
    CHECK(strcmp(tables.oem_id, "HVTEST") == 0);
    CHECK_EQ(tables.count, 4);

    // The entries are 64-bit and misaligned, so UBSan would stop a plain
    // uint64_t read here.
    CHECK((uintptr_t)(at(XSDT_PHYS) + sizeof(acpi_sdt_header_t)) % 8 != 0);
    CHECK_EQ(acpi_table_phys(&tables, 0), FACP_PHYS);
    CHECK_EQ(acpi_table_phys(&tables, 1), APIC_PHYS);
    CHECK_EQ(acpi_table_phys(&tables, 3), SSDT2_PHYS);
    CHECK_EQ(acpi_table_phys(&tables, 4), 0); // past the end

    const acpi_sdt_header_t *table = nullptr;
    CHECK_EQ(acpi_table_find(&tables, "APIC", 0, &table), KSTATUS_SUCCESS);
    CHECK(table == (const void *)at(APIC_PHYS));
    CHECK_EQ(acpi_table_find(&tables, "SSDT", 0, &table), KSTATUS_SUCCESS);
    CHECK(table == (const void *)at(SSDT1_PHYS));
    CHECK_EQ(acpi_table_find(&tables, "SSDT", 1, &table), KSTATUS_SUCCESS);
    CHECK(table == (const void *)at(SSDT2_PHYS));

    table = nullptr;
    CHECK_EQ(acpi_table_find(&tables, "SSDT", 2, &table), KSTATUS_NOT_FOUND);
    CHECK_EQ(acpi_table_find(&tables, "DMAR", 0, &table), KSTATUS_NOT_FOUND);
    CHECK_EQ(acpi_table_find(&tables, "HPET", 0, &table), KSTATUS_NOT_FOUND); // in memory, but not listed
    CHECK(table == nullptr);
}

// An ACPI 1.0 RSDP has no length or XSDT. This one ends exactly where the fake
// memory does, so reading the 36 bytes of a 2.0 RSDP would fail.
static void test_acpi1_uses_the_rsdt(void) {
    standard_layout();
    uint64_t rsdp_phys = FAKE_BASE + FAKE_SIZE - ACPI_RSDP_V1_SIZE;
    put_rsdp(rsdp_phys, 0, RSDT_PHYS, 0);

    acpi_tables_t tables;
    CHECK_EQ(acpi_tables_init(&tables, rsdp_phys, fake_map, nullptr), KSTATUS_SUCCESS);
    CHECK(!tables.xsdt);
    CHECK_EQ(tables.root_phys, RSDT_PHYS);
    CHECK_EQ(tables.rsdp_revision, 0);
    CHECK_EQ(tables.count, 2);
    CHECK_EQ(acpi_table_phys(&tables, 1), APIC_PHYS);

    const acpi_sdt_header_t *table;
    CHECK_EQ(acpi_table_find(&tables, "APIC", 0, &table), KSTATUS_SUCCESS);
    CHECK(table == (const void *)at(APIC_PHYS));
    CHECK_EQ(acpi_table_find(&tables, "SSDT", 0, &table), KSTATUS_NOT_FOUND);
}

static void test_rsdt_when_there_is_no_xsdt(void) {
    standard_layout();
    put_rsdp(RSDP_PHYS, ACPI_RSDP_REVISION_2, RSDT_PHYS, 0);

    acpi_tables_t tables;
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_SUCCESS);
    CHECK(!tables.xsdt);
    CHECK_EQ(tables.root_phys, RSDT_PHYS);
    CHECK_EQ(tables.count, 2);
}

// A root whose length ends partway through an entry leaves that entry out.
static void test_partial_entry_left_out(void) {
    standard_layout();
    uint8_t body[2 * sizeof(uint32_t) + 3] = {0};
    const uint32_t entries[] = {FACP_PHYS, APIC_PHYS};
    memcpy(body, entries, sizeof entries);
    put_table(RSDT_PHYS, ACPI_SIG_RSDT, body, sizeof body);
    put_rsdp(RSDP_PHYS, 0, RSDT_PHYS, 0);

    acpi_tables_t tables;
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_SUCCESS);
    CHECK_EQ(tables.count, 2);
}

static void test_refuses_bad_rsdps(void) {
    acpi_tables_t tables;

    standard_layout();
    CHECK_EQ(acpi_tables_init(nullptr, RSDP_PHYS, fake_map, nullptr), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, nullptr, nullptr), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(acpi_tables_init(&tables, 0, fake_map, nullptr), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(acpi_tables_init(&tables, OUTSIDE, fake_map, nullptr), KSTATUS_MALFORMED);

    // The signature is checked before either checksum.
    at(RSDP_PHYS)[0] = 'X';
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_MALFORMED);

    // A byte inside the first 20 changes both checksums; the first one fails.
    standard_layout();
    at(RSDP_PHYS)[offsetof(acpi_rsdp_t, oem_id)] ^= 1;
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_BAD_CHECKSUM);

    // A byte past the first 20 changes only the extended checksum.
    standard_layout();
    at(RSDP_PHYS)[offsetof(acpi_rsdp_t, reserved)] ^= 1;
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_BAD_CHECKSUM);

    // A 2.0 RSDP shorter than the 2.0 structure.
    standard_layout();
    uint32_t length = ACPI_RSDP_V1_SIZE;
    memcpy(at(RSDP_PHYS) + offsetof(acpi_rsdp_t, length), &length, sizeof length);
    set_checksum(at(RSDP_PHYS), sizeof(acpi_rsdp_t), offsetof(acpi_rsdp_t, ext_checksum));
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_MALFORMED);

    // One whose length runs out of memory.
    length = FAKE_SIZE + 1;
    memcpy(at(RSDP_PHYS) + offsetof(acpi_rsdp_t, length), &length, sizeof length);
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_MALFORMED);

    // No root table at all.
    standard_layout();
    put_rsdp(RSDP_PHYS, 0, 0, 0);
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_MALFORMED);
    put_rsdp(RSDP_PHYS, ACPI_RSDP_REVISION_2, 0, 0);
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_MALFORMED);
}

static void test_refuses_bad_roots(void) {
    acpi_tables_t tables;

    // The XSDT's address holds something else.
    standard_layout();
    put_body_table(XSDT_PHYS, "RSDT");
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_MALFORMED);

    standard_layout();
    at(XSDT_PHYS)[sizeof(acpi_sdt_header_t)] ^= 1;
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_BAD_CHECKSUM);

    // Shorter than its own header.
    standard_layout();
    set_length(XSDT_PHYS, sizeof(acpi_sdt_header_t) - 1);
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_MALFORMED);

    // Longer than the memory it is in.
    standard_layout();
    set_length(XSDT_PHYS, FAKE_SIZE);
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_MALFORMED);

    // Pointing outside memory.
    standard_layout();
    put_rsdp(RSDP_PHYS, ACPI_RSDP_REVISION_2, RSDT_PHYS, OUTSIDE);
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_MALFORMED);
}

static void test_find_checks_each_table(void) {
    acpi_tables_t tables;
    const acpi_sdt_header_t *table;

    // An empty slot is skipped.
    standard_layout();
    const uint64_t with_hole[] = {0, APIC_PHYS};
    put_xsdt(with_hole, 2);
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_SUCCESS);
    CHECK_EQ(acpi_table_phys(&tables, 0), 0);
    CHECK_EQ(acpi_table_find(&tables, "APIC", 0, &table), KSTATUS_SUCCESS);
    CHECK(table == (const void *)at(APIC_PHYS));

    // An entry pointing outside memory stops only a search that reaches it.
    const uint64_t bad_last[] = {APIC_PHYS, OUTSIDE};
    put_xsdt(bad_last, 2);
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_SUCCESS);
    CHECK_EQ(acpi_table_find(&tables, "APIC", 0, &table), KSTATUS_SUCCESS);
    CHECK_EQ(acpi_table_find(&tables, "FACP", 0, &table), KSTATUS_MALFORMED);

    // A table with a bad checksum or length is refused when found, and the others
    // are still found.
    standard_layout();
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_SUCCESS);
    at(APIC_PHYS)[sizeof(acpi_sdt_header_t) + 5] ^= 0x40;
    CHECK_EQ(acpi_table_find(&tables, "APIC", 0, &table), KSTATUS_BAD_CHECKSUM);
    CHECK_EQ(acpi_table_find(&tables, "FACP", 0, &table), KSTATUS_SUCCESS);

    set_length(APIC_PHYS, 8);
    CHECK_EQ(acpi_table_find(&tables, "APIC", 0, &table), KSTATUS_MALFORMED);
    set_length(APIC_PHYS, FAKE_SIZE);
    CHECK_EQ(acpi_table_find(&tables, "APIC", 0, &table), KSTATUS_MALFORMED);

    // acpi_table_map() on its own.
    standard_layout();
    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_SUCCESS);
    CHECK_EQ(acpi_table_map(&tables, FACP_PHYS, nullptr, &table), KSTATUS_SUCCESS);
    CHECK(table == (const void *)at(FACP_PHYS));
    CHECK_EQ(acpi_table_map(&tables, FACP_PHYS, "FACP", &table), KSTATUS_SUCCESS);
    CHECK_EQ(acpi_table_map(&tables, FACP_PHYS, "APIC", &table), KSTATUS_MALFORMED);
    CHECK_EQ(acpi_table_map(&tables, HPET_PHYS, "HPET", &table), KSTATUS_SUCCESS); // listed or not
    CHECK_EQ(acpi_table_map(&tables, 0, nullptr, &table), KSTATUS_MALFORMED);
    CHECK_EQ(acpi_table_map(&tables, OUTSIDE, nullptr, &table), KSTATUS_MALFORMED);

    CHECK_EQ(acpi_table_find(nullptr, "APIC", 0, &table), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(acpi_table_find(&tables, nullptr, 0, &table), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(acpi_table_find(&tables, "APIC", 0, nullptr), KSTATUS_INVALID_ARGUMENT);
    acpi_tables_t empty = {0};
    CHECK_EQ(acpi_table_find(&empty, "APIC", 0, &table), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(acpi_table_phys(&empty, 0), 0);
}

static void test_rename(void) {
    acpi_tables_t tables;
    const acpi_sdt_header_t *table;

    // Every match is renamed, among an empty slot and an entry outside memory. The
    // second one's bad checksum stays bad by as much.
    standard_layout();
    const uint64_t entries[] = {0, OUTSIDE, SSDT1_PHYS, APIC_PHYS, SSDT2_PHYS};
    put_xsdt(entries, 5);
    at(SSDT2_PHYS)[offsetof(acpi_sdt_header_t, checksum)] += 3;
    static uint8_t before[FAKE_SIZE];
    memcpy(before, fake_mem, sizeof before);

    CHECK_EQ(acpi_tables_init(&tables, RSDP_PHYS, fake_map, nullptr), KSTATUS_SUCCESS);
    CHECK_EQ(acpi_tables_rename(&tables, "SSDT", "XSDS"), 2);
    CHECK_EQ(acpi_table_map(&tables, SSDT1_PHYS, "XSDS", &table), KSTATUS_SUCCESS);
    CHECK_EQ(acpi_table_map(&tables, SSDT2_PHYS, "XSDS", &table), KSTATUS_BAD_CHECKSUM);
    at(SSDT2_PHYS)[offsetof(acpi_sdt_header_t, checksum)] -= 3;
    CHECK_EQ(acpi_table_map(&tables, SSDT2_PHYS, "XSDS", &table), KSTATUS_SUCCESS);
    CHECK_EQ(acpi_tables_rename(&tables, "SSDT", "XSDS"), 0);

    // Only the two signatures and checksums differ.
    const uint64_t renamed[] = {SSDT1_PHYS, SSDT2_PHYS};
    for (size_t i = 0; i < 2; i++) {
        uint8_t *old = before + (renamed[i] - FAKE_BASE);
        memcpy(old, at(renamed[i]), 4);
        old[offsetof(acpi_sdt_header_t, checksum)] = at(renamed[i])[offsetof(acpi_sdt_header_t, checksum)];
    }
    CHECK(memcmp(before, fake_mem, sizeof before) == 0);
}

static void test_checksum(void) {
    const uint8_t sums_to_zero[] = {0x01, 0xFF};      // 0x100
    const uint8_t sums_to_one[] = {0x80, 0x80, 0x01}; // 0x101
    CHECK(acpi_checksum_ok(sums_to_zero, sizeof sums_to_zero));
    CHECK(!acpi_checksum_ok(sums_to_one, sizeof sums_to_one));
    CHECK(acpi_checksum_ok(sums_to_one, 0)); // nothing to sum
}

int main(void) {
    test_uses_the_xsdt();
    test_acpi1_uses_the_rsdt();
    test_rsdt_when_there_is_no_xsdt();
    test_partial_entry_left_out();
    test_refuses_bad_rsdps();
    test_refuses_bad_roots();
    test_find_checks_each_table();
    test_rename();
    test_checksum();
    return test_result();
}
