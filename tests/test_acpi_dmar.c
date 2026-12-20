#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "acpi/dmar.h"
#include "test.h"

// DMARs are built here one structure at a time, each scope entry growing the
// structure it follows. dmar_parse() trusts the checksum acpi_table_find()
// already checked, so these tables don't set one.
static uint8_t table[2048] __attribute__((aligned(8)));
static size_t table_len;
static size_t current; // offset of the structure scope entries are added to

static void append(const void *bytes, size_t len) {
    memcpy(table + table_len, bytes, len);
    table_len += len;
}

static void begin(uint8_t haw_field, uint8_t flags) {
    memset(table, 0, sizeof table);
    acpi_dmar_t dmar = {.header = {.revision = 1}, .host_addr_width = haw_field, .flags = flags};
    memcpy(dmar.header.signature, ACPI_SIG_DMAR, sizeof dmar.header.signature);
    memcpy(dmar.header.oem_id, "INTEL ", sizeof dmar.header.oem_id);
    memcpy(dmar.header.oem_table_id, "EDK2    ", sizeof dmar.header.oem_table_id);
    memcpy(table, &dmar, sizeof dmar);
    table_len = sizeof dmar;
}

static void add_drhd(uint8_t flags, uint8_t size, uint16_t segment, uint64_t reg_base) {
    current = table_len;
    dmar_drhd_t drhd = {
        .entry = {DMAR_TYPE_DRHD, sizeof drhd}, .flags = flags, .size = size, .segment = segment, .reg_base = reg_base,
    };
    append(&drhd, sizeof drhd);
}

static void add_rmrr(uint16_t segment, uint64_t base, uint64_t limit) {
    current = table_len;
    dmar_rmrr_header_t rmrr = {
        .entry = {DMAR_TYPE_RMRR, sizeof rmrr}, .segment = segment, .base = base, .limit = limit,
    };
    append(&rmrr, sizeof rmrr);
}

// A structure of any type: the four-byte header, then zeroes up to length.
static void add_raw(uint16_t type, uint16_t length) {
    current = table_len;
    uint8_t bytes[256] = {0};
    dmar_entry_t entry = {type, length};
    memcpy(bytes, &entry, sizeof entry);
    append(bytes, length < sizeof entry ? sizeof entry : length);
}

// Appends bytes to the current structure and grows its length to match.
static void grow(const void *bytes, size_t len) {
    append(bytes, len);
    uint16_t length;
    memcpy(&length, table + current + offsetof(dmar_entry_t, length), sizeof length);
    length = (uint16_t)(length + len);
    memcpy(table + current + offsetof(dmar_entry_t, length), &length, sizeof length);
}

static void add_scope(uint8_t type, uint8_t enum_id, uint8_t start_bus, size_t hops, const dmar_path_t *path) {
    dmar_scope_header_t scope = {
        .type = type,
        .length = (uint8_t)(sizeof scope + hops * sizeof(dmar_path_t)),
        .enum_id = enum_id,
        .start_bus = start_bus,
    };
    grow(&scope, sizeof scope);
    grow(path, hops * sizeof(dmar_path_t));
}

// SCOPE(type, enum_id, start_bus, {device, function}, ...): one hop per pair.
#define SCOPE(type, enum_id, start_bus, ...)                                                       \
    add_scope(type, enum_id, start_bus, sizeof((dmar_path_t[]){__VA_ARGS__}) / sizeof(dmar_path_t), \
              (dmar_path_t[]){__VA_ARGS__})

static const acpi_dmar_t *end(void) {
    uint32_t length = (uint32_t)table_len;
    memcpy(table + offsetof(acpi_sdt_header_t, length), &length, sizeof length);
    return (const acpi_dmar_t *)table;
}

static kstatus_t count_only(const acpi_dmar_t *dmar) {
    dmar_info_t info;
    return dmar_parse(dmar, &info, nullptr, 0, nullptr, 0, nullptr, 0);
}

// The target's DMAR, dumped from /sys/firmware/acpi/tables/DMAR on its Arch
// install: revision 1, OEM "INTEL " / "EDK2    ", 136 bytes. It reports a
// 39-bit host address width and sets INTR_REMAP and DMA_CTRL_PLATFORM_OPT_IN,
// with X2APIC_OPT_OUT clear. Two units follow: one at 0xFED90000 for the iGPU
// (00:02.0), and one at 0xFED91000 with INCLUDE_PCI_ALL whose scope names
// IOAPIC 2 (00:1e.7) and HPET 0 (00:1e.6). Last comes an RMRR,
// 0x7C000000-0x807FFFFF, for the iGPU.
static const uint8_t target_dmar[] = {
#embed "fixtures/target-dmar.bin"
};

// The target's values. The synthetic tables below reuse them.
#define TARGET_HAW_FIELD       38
#define TARGET_GFX_UNIT        0xFED90000ull
#define TARGET_OTHER_UNIT      0xFED91000ull
#define TARGET_RMRR_BASE       0x7C000000ull
#define TARGET_RMRR_LIMIT      0x807FFFFFull
#define TARGET_GFX_DEVICE      0x02
#define TARGET_PCH_DEVICE      0x1E
#define TARGET_IOAPIC_FUNCTION 7
#define TARGET_HPET_FUNCTION   6

// The IOAPIC scope the synthetic tables use: F0:1F.0, not the target's
// 00:1e.7. Its start bus is nonzero, so a parser that drops start_bus shows.
#define IOAPIC_BUS 0xF0
#define LPC_DEVICE 0x1F

static void check_scope(const dmar_scope_t *scope, uint8_t type, uint8_t enum_id, uint8_t start_bus,
                        uint8_t device, uint8_t function) {
    CHECK_EQ(scope->type, type);
    CHECK_EQ(scope->enum_id, enum_id);
    CHECK_EQ(scope->start_bus, start_bus);
    CHECK_EQ(scope->hop_count, 1);
    CHECK_EQ(scope->path[0].device, device);
    CHECK_EQ(scope->path[0].function, function);
}

static void test_target(void) {
    const acpi_dmar_t *dmar = (const acpi_dmar_t *)target_dmar;
    CHECK(acpi_checksum_ok(target_dmar, sizeof target_dmar));
    CHECK_EQ(dmar->header.length, sizeof target_dmar);

    dmar_info_t info;
    dmar_unit_t units[2];
    dmar_rmrr_t rmrrs[1];
    dmar_scope_t scopes[4];
    memset(&info, 0xA5, sizeof info);
    CHECK_EQ(dmar_parse(dmar, &info, units, 2, rmrrs, 1, scopes, 4), KSTATUS_SUCCESS);
    CHECK_EQ(info.host_addr_width, 39);
    CHECK_EQ(info.flags, DMAR_FLAG_INTR_REMAP | DMAR_FLAG_DMA_CTRL_PLATFORM_OPT_IN);
    CHECK_EQ(info.unit_count, 2);
    CHECK_EQ(info.rmrr_count, 1);
    CHECK_EQ(info.scope_count, 4);
    CHECK_EQ(info.other_count, 0);

    CHECK_EQ(units[0].reg_phys, TARGET_GFX_UNIT);
    CHECK_EQ(units[0].reg_size, 0x1000);
    CHECK_EQ(units[0].segment, 0);
    CHECK_EQ(units[0].flags, 0);
    CHECK_EQ(units[0].scope_first, 0);
    CHECK_EQ(units[0].scope_count, 1);
    CHECK_EQ(units[1].reg_phys, TARGET_OTHER_UNIT);
    CHECK_EQ(units[1].reg_size, 0x1000);
    CHECK_EQ(units[1].flags, DMAR_DRHD_INCLUDE_PCI_ALL);
    CHECK_EQ(units[1].scope_first, 1);
    CHECK_EQ(units[1].scope_count, 2);

    CHECK_EQ(rmrrs[0].base_phys, TARGET_RMRR_BASE);
    CHECK_EQ(rmrrs[0].size, TARGET_RMRR_LIMIT + 1 - TARGET_RMRR_BASE);
    CHECK_EQ(rmrrs[0].size, 72ull << 20);
    CHECK_EQ(rmrrs[0].segment, 0);
    CHECK_EQ(rmrrs[0].scope_first, 3);
    CHECK_EQ(rmrrs[0].scope_count, 1);

    check_scope(&scopes[0], DMAR_SCOPE_PCI_ENDPOINT, 0, 0x00, TARGET_GFX_DEVICE, 0);
    check_scope(&scopes[1], DMAR_SCOPE_IOAPIC, 2, 0x00, TARGET_PCH_DEVICE, TARGET_IOAPIC_FUNCTION);
    check_scope(&scopes[2], DMAR_SCOPE_HPET, 0, 0x00, TARGET_PCH_DEVICE, TARGET_HPET_FUNCTION);
    check_scope(&scopes[3], DMAR_SCOPE_PCI_ENDPOINT, 0, 0x00, TARGET_GFX_DEVICE, 0);

    // Counting alone gives the same answer.
    dmar_info_t counted;
    CHECK_EQ(dmar_parse(dmar, &counted, nullptr, 0, nullptr, 0, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(counted.host_addr_width, info.host_addr_width);
    CHECK_EQ(counted.flags, info.flags);
    CHECK_EQ(counted.unit_count, info.unit_count);
    CHECK_EQ(counted.rmrr_count, info.rmrr_count);
    CHECK_EQ(counted.scope_count, info.scope_count);
    CHECK_EQ(counted.other_count, info.other_count);
}

// An array that is too small is filled up to its capacity, the counts still
// come back, and the call fails. The heap copies let ASan catch any write past
// the end.
static void test_capacity(void) {
    const acpi_dmar_t *dmar = (const acpi_dmar_t *)target_dmar;
    dmar_info_t info;

    dmar_unit_t *units = malloc(sizeof *units);
    CHECK(units != nullptr);
    CHECK_EQ(dmar_parse(dmar, &info, units, 1, nullptr, 0, nullptr, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(info.unit_count, 2);
    CHECK_EQ(units[0].reg_phys, TARGET_GFX_UNIT);
    free(units);

    dmar_scope_t *scopes = malloc(3 * sizeof *scopes);
    CHECK(scopes != nullptr);
    CHECK_EQ(dmar_parse(dmar, &info, nullptr, 0, nullptr, 0, scopes, 3), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(info.scope_count, 4);
    check_scope(&scopes[2], DMAR_SCOPE_HPET, 0, 0x00, TARGET_PCH_DEVICE, TARGET_HPET_FUNCTION);
    free(scopes);

    dmar_rmrr_t rmrr;
    CHECK_EQ(dmar_parse(dmar, &info, nullptr, 0, &rmrr, 0, nullptr, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(info.rmrr_count, 1);

    CHECK_EQ(dmar_parse(nullptr, &info, nullptr, 0, nullptr, 0, nullptr, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(dmar_parse(dmar, nullptr, nullptr, 0, nullptr, 0, nullptr, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(dmar_parse(dmar, &info, nullptr, 1, nullptr, 0, nullptr, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(dmar_parse(dmar, &info, nullptr, 0, nullptr, 1, nullptr, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(dmar_parse(dmar, &info, nullptr, 0, nullptr, 0, nullptr, 1), KSTATUS_INVALID_ARGUMENT);
}

// The types this parser doesn't keep are skipped by length and counted, and
// their scope entries are not kept. A 5-byte reserved type and a 20-byte RHSA
// come first, so every multi-byte field after them is misaligned: UBSan would
// flag the reads if the structures weren't packed.
static void test_skipped_types_and_misaligned(void) {
    begin(TARGET_HAW_FIELD, DMAR_FLAG_INTR_REMAP);
    add_raw(0x7F, 5);
    add_raw(DMAR_TYPE_RHSA, DMAR_RHSA_MIN_LENGTH);
    add_drhd(DMAR_DRHD_INCLUDE_PCI_ALL, 3, 0, 0xFED91000ull); // 2^3 pages
    SCOPE(DMAR_SCOPE_IOAPIC, 2, IOAPIC_BUS, {LPC_DEVICE, 0});
    add_rmrr(0, 0x7C000000ull, 0x7C000FFFull);
    SCOPE(DMAR_SCOPE_PCI_ENDPOINT, 0, 0x00, {0x14, 0});
    add_raw(DMAR_TYPE_ATSR, DMAR_ATSR_MIN_LENGTH);
    SCOPE(DMAR_SCOPE_PCI_SUBHIERARCHY, 0, 0x00, {0x1C, 0});
    add_raw(DMAR_TYPE_ANDD, DMAR_ANDD_MIN_LENGTH);
    grow("\\_SB.I2C0", sizeof "\\_SB.I2C0");
    add_raw(DMAR_TYPE_SATC, DMAR_SATC_MIN_LENGTH);
    SCOPE(DMAR_SCOPE_PCI_ENDPOINT, 0, 0x00, {0x02, 0});
    add_raw(DMAR_TYPE_SIDP, DMAR_SIDP_MIN_LENGTH);
    SCOPE(DMAR_SCOPE_PCI_ENDPOINT, 0, 0x00, {0x02, 0});
    add_raw(0x20, 4);
    const acpi_dmar_t *dmar = end();

    dmar_info_t info;
    dmar_unit_t units[1];
    dmar_rmrr_t rmrrs[1];
    dmar_scope_t scopes[2];
    CHECK_EQ(dmar_parse(dmar, &info, units, 1, rmrrs, 1, scopes, 2), KSTATUS_SUCCESS);
    CHECK_EQ(info.unit_count, 1);
    CHECK_EQ(info.rmrr_count, 1);
    CHECK_EQ(info.scope_count, 2);
    CHECK_EQ(info.other_count, 7);
    CHECK_EQ(units[0].reg_phys, 0xFED91000ull);
    CHECK_EQ(units[0].reg_size, 0x8000);
    CHECK_EQ(units[0].scope_first, 0);
    CHECK_EQ(units[0].scope_count, 1);
    CHECK_EQ(rmrrs[0].base_phys, 0x7C000000ull);
    CHECK_EQ(rmrrs[0].size, 0x1000);
    CHECK_EQ(rmrrs[0].scope_first, 1);
    check_scope(&scopes[0], DMAR_SCOPE_IOAPIC, 2, IOAPIC_BUS, LPC_DEVICE, 0);
    check_scope(&scopes[1], DMAR_SCOPE_PCI_ENDPOINT, 0, 0x00, 0x14, 0);
}

// Paths of several hops are kept whole, up to DMAR_SCOPE_MAX_HOPS; deeper
// ones are not supported. Unknown scope types are kept as they are.
static void test_scope_paths(void) {
    begin(TARGET_HAW_FIELD, 0);
    add_drhd(0, 0, 0, 0xFED90000ull);
    SCOPE(DMAR_SCOPE_PCI_SUBHIERARCHY, 0, 0x00, {0x1C, 0}, {0x00, 0});
    SCOPE(0x09, 7, 0x00, {0x1D, 2});
    SCOPE(DMAR_SCOPE_PCI_ENDPOINT, 0, 0x01,
          {1, 0}, {2, 1}, {3, 2}, {4, 3}, {5, 4}, {6, 5}, {7, 6}, {8, 7});
    const acpi_dmar_t *dmar = end();

    dmar_info_t info;
    dmar_scope_t scopes[3];
    CHECK_EQ(dmar_parse(dmar, &info, nullptr, 0, nullptr, 0, scopes, 3), KSTATUS_SUCCESS);
    CHECK_EQ(info.scope_count, 3);
    CHECK_EQ(scopes[0].type, DMAR_SCOPE_PCI_SUBHIERARCHY);
    CHECK_EQ(scopes[0].hop_count, 2);
    CHECK_EQ(scopes[0].path[0].device, 0x1C);
    CHECK_EQ(scopes[0].path[1].device, 0x00);
    check_scope(&scopes[1], 0x09, 7, 0x00, 0x1D, 2);
    CHECK_EQ(scopes[2].hop_count, DMAR_SCOPE_MAX_HOPS);
    CHECK_EQ(scopes[2].start_bus, 0x01);
    for (uint8_t i = 0; i < DMAR_SCOPE_MAX_HOPS; i++) {
        CHECK_EQ(scopes[2].path[i].device, i + 1);
        CHECK_EQ(scopes[2].path[i].function, i);
    }

    // One hop deeper than the VMM keeps, counting or not.
    begin(TARGET_HAW_FIELD, 0);
    add_drhd(0, 0, 0, 0xFED90000ull);
    SCOPE(DMAR_SCOPE_PCI_ENDPOINT, 0, 0x01,
          {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0}, {6, 0}, {7, 0}, {8, 0}, {9, 0});
    dmar = end();
    CHECK_EQ(count_only(dmar), KSTATUS_NOT_SUPPORTED);
    CHECK_EQ(dmar_parse(dmar, &info, nullptr, 0, nullptr, 0, scopes, 3), KSTATUS_NOT_SUPPORTED);

    // The same path in an RMRR, but not in a structure whose scopes are skipped.
    begin(TARGET_HAW_FIELD, 0);
    add_drhd(DMAR_DRHD_INCLUDE_PCI_ALL, 0, 0, 0xFED90000ull);
    add_rmrr(0, 0x7C000000ull, 0x7C000FFFull);
    SCOPE(DMAR_SCOPE_PCI_ENDPOINT, 0, 0x01,
          {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0}, {6, 0}, {7, 0}, {8, 0}, {9, 0});
    CHECK_EQ(count_only(end()), KSTATUS_NOT_SUPPORTED);
    begin(TARGET_HAW_FIELD, 0);
    add_drhd(DMAR_DRHD_INCLUDE_PCI_ALL, 0, 0, 0xFED90000ull);
    add_raw(DMAR_TYPE_ATSR, DMAR_ATSR_MIN_LENGTH);
    SCOPE(DMAR_SCOPE_PCI_SUBHIERARCHY, 0, 0x01,
          {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0}, {6, 0}, {7, 0}, {8, 0}, {9, 0});
    CHECK_EQ(count_only(end()), KSTATUS_SUCCESS);
}

// Structure order is not checked, and an RMRR with no scope is kept.
static void test_order_and_empty_rmrr(void) {
    begin(TARGET_HAW_FIELD, DMAR_FLAG_INTR_REMAP | DMAR_FLAG_X2APIC_OPT_OUT);
    add_rmrr(0, TARGET_RMRR_BASE, TARGET_RMRR_LIMIT);
    add_drhd(DMAR_DRHD_INCLUDE_PCI_ALL, 0, 0, TARGET_OTHER_UNIT);
    const acpi_dmar_t *dmar = end();

    dmar_info_t info;
    dmar_rmrr_t rmrrs[1];
    CHECK_EQ(dmar_parse(dmar, &info, nullptr, 0, rmrrs, 1, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(info.flags, DMAR_FLAG_INTR_REMAP | DMAR_FLAG_X2APIC_OPT_OUT);
    CHECK_EQ(info.unit_count, 1);
    CHECK_EQ(info.rmrr_count, 1);
    CHECK_EQ(info.scope_count, 0);
    CHECK_EQ(rmrrs[0].scope_count, 0);
}

static void test_host_address_width(void) {
    dmar_info_t info;

    begin(63, 0);
    add_drhd(DMAR_DRHD_INCLUDE_PCI_ALL, 0, 0, TARGET_OTHER_UNIT);
    CHECK_EQ(dmar_parse(end(), &info, nullptr, 0, nullptr, 0, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(info.host_addr_width, 64);

    begin(64, 0);
    add_drhd(DMAR_DRHD_INCLUDE_PCI_ALL, 0, 0, TARGET_OTHER_UNIT);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);
}

// A table with one valid unit, so each case below differs from a valid table
// only in what it adds.
static void begin_with_unit(void) {
    begin(TARGET_HAW_FIELD, DMAR_FLAG_INTR_REMAP);
    add_drhd(DMAR_DRHD_INCLUDE_PCI_ALL, 0, 0, TARGET_OTHER_UNIT);
}

static kstatus_t parse_drhd(uint8_t size, uint64_t reg_base) {
    begin(TARGET_HAW_FIELD, 0);
    add_drhd(0, size, 0, reg_base);
    return count_only(end());
}

static kstatus_t parse_rmrr(uint64_t base, uint64_t limit) {
    begin_with_unit();
    add_rmrr(0, base, limit);
    return count_only(end());
}

static void test_malformed_structures(void) {
    // Shorter than the fixed DMAR fields.
    begin_with_unit();
    const acpi_dmar_t *dmar = end();
    uint32_t short_length = sizeof(acpi_dmar_t) - 1;
    memcpy(table + offsetof(acpi_sdt_header_t, length), &short_length, sizeof short_length);
    CHECK_EQ(count_only(dmar), KSTATUS_MALFORMED);

    // No DRHD: none at all, or only an RMRR.
    begin(TARGET_HAW_FIELD, 0);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);
    begin(TARGET_HAW_FIELD, 0);
    add_rmrr(0, TARGET_RMRR_BASE, TARGET_RMRR_LIMIT);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);

    // A structure length of 0 or 3 can't cover the header.
    begin_with_unit();
    add_raw(0x7F, 0);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);
    begin_with_unit();
    add_raw(0x7F, 3);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);

    // Known types shorter than their structure.
    begin_with_unit();
    add_raw(DMAR_TYPE_DRHD, sizeof(dmar_drhd_t) - 4);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);
    begin_with_unit();
    add_raw(DMAR_TYPE_RMRR, sizeof(dmar_rmrr_header_t) - 8);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);
    begin_with_unit();
    add_raw(DMAR_TYPE_RHSA, DMAR_RHSA_MIN_LENGTH - 1);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);
    begin_with_unit();
    add_raw(DMAR_TYPE_ATSR, DMAR_ATSR_MIN_LENGTH - 1);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);

    // A structure that runs past the end of the table.
    begin_with_unit();
    SCOPE(DMAR_SCOPE_IOAPIC, 2, IOAPIC_BUS, {LPC_DEVICE, 0});
    table_len -= 1;
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);

    // Stray bytes after the last structure.
    begin_with_unit();
    append((const uint8_t[]){0, 0}, 2);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);
}

static void test_malformed_scopes(void) {
    dmar_scope_header_t scope = {.type = DMAR_SCOPE_PCI_ENDPOINT};

    // A scope with no hop: 6 bytes.
    begin_with_unit();
    scope.length = sizeof scope;
    grow(&scope, sizeof scope);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);

    // A length of 0, which must not loop.
    begin_with_unit();
    scope.length = 0;
    grow(&scope, sizeof scope);
    grow((const uint8_t[]){2, 0}, 2);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);

    // Half a hop: 9 bytes.
    begin_with_unit();
    scope.length = 9;
    grow(&scope, sizeof scope);
    grow((const uint8_t[]){2, 0, 0}, 3);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);

    // A scope that runs past the end of its structure.
    begin_with_unit();
    scope.length = 10;
    grow(&scope, sizeof scope);
    grow((const uint8_t[]){2, 0}, 2);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);

    // A stray byte after the last scope, too short for another header.
    begin_with_unit();
    SCOPE(DMAR_SCOPE_IOAPIC, 2, IOAPIC_BUS, {LPC_DEVICE, 0});
    grow((const uint8_t[]){0}, 1);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);

    // The same in an RMRR.
    begin_with_unit();
    add_rmrr(0, TARGET_RMRR_BASE, TARGET_RMRR_LIMIT);
    scope.length = sizeof scope;
    grow(&scope, sizeof scope);
    CHECK_EQ(count_only(end()), KSTATUS_MALFORMED);
}

static void test_malformed_fields(void) {
    // DRHD register base: nonzero, 4 KiB aligned, and the window inside 2^64.
    CHECK_EQ(parse_drhd(0, 0), KSTATUS_MALFORMED);
    CHECK_EQ(parse_drhd(0, 0xFED90800ull), KSTATUS_MALFORMED);
    CHECK_EQ(parse_drhd(1, 0xFFFFFFFFFFFFE000ull), KSTATUS_MALFORMED);
    CHECK_EQ(parse_drhd(0, 0xFFFFFFFFFFFFE000ull), KSTATUS_SUCCESS);

    // RMRR: base 4 KiB aligned, limit >= base, whole 4 KiB pages.
    CHECK_EQ(parse_rmrr(0x7C000800ull, TARGET_RMRR_LIMIT), KSTATUS_MALFORMED);
    CHECK_EQ(parse_rmrr(TARGET_RMRR_BASE, TARGET_RMRR_LIMIT - 1), KSTATUS_MALFORMED);
    CHECK_EQ(parse_rmrr(TARGET_RMRR_BASE, TARGET_RMRR_BASE - 1), KSTATUS_MALFORMED);
    CHECK_EQ(parse_rmrr(TARGET_RMRR_BASE, TARGET_RMRR_BASE + 0xFFF), KSTATUS_SUCCESS);
    // All of memory is 2^64 bytes, which no size holds.
    CHECK_EQ(parse_rmrr(0, UINT64_MAX), KSTATUS_MALFORMED);
    CHECK_EQ(parse_rmrr(0x1000, UINT64_MAX), KSTATUS_SUCCESS);
}

int main(void) {
    test_target();
    test_capacity();
    test_skipped_types_and_misaligned();
    test_scope_paths();
    test_order_and_empty_rmrr();
    test_host_address_width();
    test_malformed_structures();
    test_malformed_scopes();
    test_malformed_fields();
    return test_result();
}
