#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "acpi/madt.h"
#include "acpi/tables.h"
#include "test.h"

// MADTs are built here one structure at a time. madt_parse() trusts the
// checksum acpi_table_find() already checked, so these tables don't set one.
static uint8_t table[2048] __attribute__((aligned(8)));
static size_t table_len;

static void begin(uint8_t revision, uint32_t lapic_phys, uint32_t flags) {
    memset(table, 0, sizeof table);
    acpi_madt_t madt = {.header = {.revision = revision}, .lapic_phys = lapic_phys, .flags = flags};
    memcpy(madt.header.signature, ACPI_SIG_MADT, sizeof madt.header.signature);
    memcpy(table, &madt, sizeof madt);
    table_len = sizeof madt;
}

static void append(const void *bytes, size_t len) {
    memcpy(table + table_len, bytes, len);
    table_len += len;
}

static void add_lapic(uint8_t uid, uint8_t apic_id, uint32_t flags) {
    madt_local_apic_t entry = {
        .entry = {MADT_TYPE_LOCAL_APIC, sizeof entry}, .uid = uid, .apic_id = apic_id, .flags = flags,
    };
    append(&entry, sizeof entry);
}

static void add_x2apic(uint32_t uid, uint32_t x2apic_id, uint32_t flags) {
    madt_local_x2apic_t entry = {
        .entry = {MADT_TYPE_LOCAL_X2APIC, sizeof entry}, .x2apic_id = x2apic_id, .flags = flags, .uid = uid,
    };
    append(&entry, sizeof entry);
}

static void add_ioapic(uint8_t id, uint32_t address, uint32_t gsi_base) {
    madt_io_apic_t entry = {
        .entry = {MADT_TYPE_IO_APIC, sizeof entry}, .ioapic_id = id, .address = address, .gsi_base = gsi_base,
    };
    append(&entry, sizeof entry);
}

static void add_source_override(uint8_t irq, uint32_t gsi, uint16_t flags) {
    madt_int_source_override_t entry = {
        .entry = {MADT_TYPE_INT_SOURCE_OVERRIDE, sizeof entry}, .bus = 0, .source = irq, .gsi = gsi, .flags = flags,
    };
    append(&entry, sizeof entry);
}

static void add_lapic_nmi(uint8_t uid, uint16_t flags, uint8_t lint) {
    madt_local_apic_nmi_t entry = {
        .entry = {MADT_TYPE_LOCAL_APIC_NMI, sizeof entry}, .uid = uid, .flags = flags, .lint = lint,
    };
    append(&entry, sizeof entry);
}

static void add_x2apic_nmi(uint32_t uid, uint16_t flags, uint8_t lint) {
    madt_local_x2apic_nmi_t entry = {
        .entry = {MADT_TYPE_LOCAL_X2APIC_NMI, sizeof entry}, .flags = flags, .uid = uid, .lint = lint,
    };
    append(&entry, sizeof entry);
}

static void add_lapic_override(uint64_t address) {
    madt_local_apic_override_t entry = {
        .entry = {MADT_TYPE_LOCAL_APIC_OVERRIDE, sizeof entry}, .address = address,
    };
    append(&entry, sizeof entry);
}

// A structure of any type: the two-byte header, then zeroes up to length.
static void add_raw(uint8_t type, uint8_t length) {
    uint8_t entry[256] = {type, length};
    append(entry, length < 2 ? 2 : length);
}

static const acpi_madt_t *end(void) {
    uint32_t length = (uint32_t)table_len;
    memcpy(table + offsetof(acpi_sdt_header_t, length), &length, sizeof length);
    return (const acpi_madt_t *)table;
}

#define MADT_LAPIC_DEFAULT  0xFEE00000u
#define IOAPIC_DEFAULT      0xFEC00000u
#define MPS_ACTIVE_HIGH     0x1 // MPS INTI flags, polarity
#define MPS_EDGE            0x4 // MPS INTI flags, trigger mode
#define MPS_LEVEL           0xC

// The target's 20 threads, with the APIC IDs Linux reports on it: each P-core
// at 8n and 8n + 1, the E-cores at 72, 74, 76 and 78. The real MADT lists them
// in APIC ID order, siblings side by side (test_target_madt). This synthetic
// one lists first threads first and second threads last on purpose: MADT
// order is then not APIC ID order, so a parser that sorts fails.
static const uint32_t desktop_ids[] = {
    0, 8, 16, 24, 32, 40, 48, 56, 72, 74, 76, 78, // first thread of every core
    1, 9, 17, 25, 33, 41, 49, 57,                 // second thread of every P-core
};
#define DESKTOP_CPUS (sizeof desktop_ids / sizeof desktop_ids[0])
#define DESKTOP_DISABLED 4

static const acpi_madt_t *desktop_madt(void) {
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, MADT_FLAG_PCAT_COMPAT);
    for (size_t i = 0; i < DESKTOP_CPUS; i++) {
        add_lapic((uint8_t)(i + 1), (uint8_t)desktop_ids[i], MADT_LAPIC_ENABLED);
    }
    // Entries for threads this part doesn't have, as firmware shared with
    // bigger parts lists them.
    for (size_t i = 0; i < DESKTOP_DISABLED; i++) {
        add_lapic((uint8_t)(DESKTOP_CPUS + i + 1), MADT_LAPIC_ID_BROADCAST, 0);
    }
    add_ioapic(2, IOAPIC_DEFAULT, 0);
    add_source_override(0, 2, 0);                       // the PIT's IRQ 0 arrives on GSI 2
    add_source_override(9, 9, MPS_ACTIVE_HIGH | MPS_LEVEL); // the SCI
    add_lapic_nmi(0xFF, MPS_ACTIVE_HIGH | MPS_EDGE, 1); // NMI on LINT1 of every CPU
    return end();
}

static void test_desktop(void) {
    const acpi_madt_t *madt = desktop_madt();
    madt_cpu_t cpus[DESKTOP_CPUS];
    madt_ioapic_t ioapics[1];
    madt_info_t info;
    memset(&info, 0xA5, sizeof info);

    CHECK_EQ(madt_parse(madt, &info, cpus, DESKTOP_CPUS, ioapics, 1), KSTATUS_SUCCESS);
    CHECK_EQ(info.lapic_phys, MADT_LAPIC_DEFAULT);
    CHECK_EQ(info.flags, MADT_FLAG_PCAT_COMPAT);
    CHECK_EQ(info.cpu_count, DESKTOP_CPUS);
    CHECK_EQ(info.cpu_online_capable, 0);
    CHECK_EQ(info.cpu_disabled, DESKTOP_DISABLED);
    CHECK_EQ(info.cpu_duplicate, 0);
    CHECK_EQ(info.ioapic_count, 1);
    CHECK_EQ(info.override_count, 2);
    CHECK_EQ(info.nmi_count, 1);
    CHECK_EQ(info.other_count, 0);

    // In MADT order, which puts the boot processor (APIC ID 0) first.
    for (size_t i = 0; i < DESKTOP_CPUS; i++) {
        CHECK_EQ(cpus[i].apic_id, desktop_ids[i]);
        CHECK_EQ(cpus[i].uid, i + 1);
    }
    CHECK_EQ(ioapics[0].id, 2);
    CHECK_EQ(ioapics[0].phys, IOAPIC_DEFAULT);
    CHECK_EQ(ioapics[0].gsi_base, 0);

    // Counting alone gives the same answer.
    madt_info_t counted;
    CHECK_EQ(madt_parse(madt, &counted, nullptr, 0, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(counted.lapic_phys, info.lapic_phys);
    CHECK_EQ(counted.flags, info.flags);
    CHECK_EQ(counted.cpu_count, info.cpu_count);
    CHECK_EQ(counted.cpu_online_capable, info.cpu_online_capable);
    CHECK_EQ(counted.cpu_disabled, info.cpu_disabled);
    CHECK_EQ(counted.cpu_duplicate, info.cpu_duplicate);
    CHECK_EQ(counted.ioapic_count, info.ioapic_count);
    CHECK_EQ(counted.override_count, info.override_count);
    CHECK_EQ(counted.nmi_count, info.nmi_count);
    CHECK_EQ(counted.other_count, info.other_count);
}

// A list that is too small is filled up to its capacity, the counts still
// come back, and the call fails. The heap copy lets ASan catch any write past
// the end.
static void test_capacity(void) {
    const acpi_madt_t *madt = desktop_madt();
    madt_info_t info;
    madt_cpu_t *cpus = malloc((DESKTOP_CPUS - 1) * sizeof *cpus);
    CHECK(cpus != nullptr);

    CHECK_EQ(madt_parse(madt, &info, cpus, DESKTOP_CPUS - 1, nullptr, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(info.cpu_count, DESKTOP_CPUS);
    CHECK_EQ(cpus[DESKTOP_CPUS - 2].apic_id, desktop_ids[DESKTOP_CPUS - 2]);

    madt_ioapic_t ioapic;
    CHECK_EQ(madt_parse(madt, &info, nullptr, 0, &ioapic, 0), KSTATUS_INVALID_ARGUMENT);
    free(cpus);

    CHECK_EQ(madt_parse(nullptr, &info, nullptr, 0, nullptr, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(madt_parse(madt, nullptr, nullptr, 0, nullptr, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(madt_parse(madt, &info, nullptr, 1, nullptr, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(madt_parse(madt, &info, nullptr, 0, nullptr, 1), KSTATUS_INVALID_ARGUMENT);
}

// Firmware that hands over in x2APIC mode may list every processor in x2APIC
// structures, with IDs past 8 bits.
static void test_x2apic_only(void) {
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    // A 6-byte structure first, so the 32-bit fields after it are misaligned:
    // UBSan would flag them if the structures weren't packed.
    add_lapic_nmi(0xFF, 0, 1);
    add_x2apic(0x10000, 0, MADT_LAPIC_ENABLED);
    add_x2apic(0x10001, 1, MADT_LAPIC_ENABLED);
    add_x2apic(0x10002, 0x100, MADT_LAPIC_ENABLED);
    add_x2apic(0x10003, 0x101, MADT_LAPIC_ENABLED);
    add_x2apic(0x10004, MADT_X2APIC_ID_BROADCAST, MADT_LAPIC_ENABLED);
    add_x2apic(0x10005, 0x102, 0);
    add_x2apic_nmi(0xFFFFFFFF, 0, 1);
    const acpi_madt_t *madt = end();

    madt_cpu_t cpus[4];
    madt_info_t info;
    CHECK_EQ(madt_parse(madt, &info, cpus, 4, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(info.cpu_count, 4);
    CHECK_EQ(info.cpu_disabled, 2);
    CHECK_EQ(info.cpu_duplicate, 0);
    CHECK_EQ(info.nmi_count, 2);
    CHECK_EQ(info.ioapic_count, 0);

    const uint32_t ids[] = {0, 1, 0x100, 0x101};
    for (size_t i = 0; i < 4; i++) {
        CHECK_EQ(cpus[i].apic_id, ids[i]);
        CHECK_EQ(cpus[i].uid, 0x10000 + i);
    }
}

// With usable Local APIC structures in the table, an x2APIC structure below
// 255 is a duplicate or a mistake; at 255 and up it is a real processor.
static void test_x2apic_below_255_with_lapics(void) {
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    add_lapic(1, 0, MADT_LAPIC_ENABLED);
    add_lapic(2, 1, MADT_LAPIC_ENABLED);
    add_x2apic(1, 0, MADT_LAPIC_ENABLED);   // the same processor as the first entry
    add_x2apic(9, 5, MADT_LAPIC_ENABLED);   // below 255: belongs in a Local APIC structure
    add_x2apic(3, 300, MADT_LAPIC_ENABLED); // needs 32 bits
    const acpi_madt_t *madt = end();

    madt_cpu_t cpus[3];
    madt_info_t info;
    CHECK_EQ(madt_parse(madt, &info, cpus, 3, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(info.cpu_count, 3);
    CHECK_EQ(info.cpu_duplicate, 2);
    CHECK_EQ(cpus[0].apic_id, 0);
    CHECK_EQ(cpus[1].apic_id, 1);
    CHECK_EQ(cpus[2].apic_id, 300);
    CHECK_EQ(cpus[2].uid, 3);

    // Disabled Local APIC structures don't count: the x2APIC one is the
    // processor.
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    add_lapic(1, 3, 0);
    add_x2apic(1, 3, MADT_LAPIC_ENABLED);
    madt = end();
    CHECK_EQ(madt_parse(madt, &info, cpus, 3, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(info.cpu_count, 1);
    CHECK_EQ(info.cpu_disabled, 1);
    CHECK_EQ(info.cpu_duplicate, 0);
    CHECK_EQ(cpus[0].apic_id, 3);
}

static void test_duplicates_and_broadcast(void) {
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    add_lapic(1, 4, MADT_LAPIC_ENABLED);
    add_lapic(2, 4, MADT_LAPIC_ENABLED);                       // listed twice: the first one stays
    add_lapic(3, MADT_LAPIC_ID_BROADCAST, MADT_LAPIC_ENABLED); // enabled, but no processor has this ID
    add_lapic(4, 6, MADT_LAPIC_ENABLED);
    const acpi_madt_t *madt = end();

    madt_cpu_t cpus[2];
    madt_info_t info;
    CHECK_EQ(madt_parse(madt, &info, cpus, 2, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(info.cpu_count, 2);
    CHECK_EQ(info.cpu_duplicate, 1);
    CHECK_EQ(info.cpu_disabled, 1);
    CHECK_EQ(cpus[0].apic_id, 4);
    CHECK_EQ(cpus[0].uid, 1);
    CHECK_EQ(cpus[1].apic_id, 6);
}

// Online Capable exists from MADT revision 5; before that, the bit is
// reserved and the entry is just disabled. With Enabled set, it is ignored.
static void test_online_capable(void) {
    madt_info_t info;

    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    add_lapic(1, 0, MADT_LAPIC_ENABLED | MADT_LAPIC_ONLINE_CAPABLE);
    add_lapic(2, 1, MADT_LAPIC_ONLINE_CAPABLE);
    add_x2apic(3, 0x200, MADT_LAPIC_ONLINE_CAPABLE);
    CHECK_EQ(madt_parse(end(), &info, nullptr, 0, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(info.cpu_count, 1);
    CHECK_EQ(info.cpu_online_capable, 2);
    CHECK_EQ(info.cpu_disabled, 0);

    begin(MADT_REVISION_ONLINE_CAPABLE - 1, MADT_LAPIC_DEFAULT, 0);
    add_lapic(1, 0, MADT_LAPIC_ENABLED);
    add_lapic(2, 1, MADT_LAPIC_ONLINE_CAPABLE);
    CHECK_EQ(madt_parse(end(), &info, nullptr, 0, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(info.cpu_count, 1);
    CHECK_EQ(info.cpu_online_capable, 0);
    CHECK_EQ(info.cpu_disabled, 1);
}

static void test_lapic_address_override(void) {
    madt_info_t info;

    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    add_lapic(1, 0, MADT_LAPIC_ENABLED);
    add_lapic_override(0x0000001000000000ull);
    CHECK_EQ(madt_parse(end(), &info, nullptr, 0, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(info.lapic_phys, 0x0000001000000000ull);

    // At most one may appear.
    add_lapic_override(0x0000002000000000ull);
    CHECK_EQ(madt_parse(end(), &info, nullptr, 0, nullptr, 0), KSTATUS_MALFORMED);
}

// Types this parser doesn't read are skipped, whatever their length.
static void test_other_types(void) {
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    add_raw(MADT_TYPE_NMI_SOURCE, sizeof(madt_nmi_source_t));
    add_lapic(1, 0, MADT_LAPIC_ENABLED);
    add_raw(0x10, 16); // multiprocessor wakeup
    add_raw(0x80, 2);  // OEM-defined, header only
    add_raw(0x81, 40);
    madt_info_t info;
    CHECK_EQ(madt_parse(end(), &info, nullptr, 0, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(info.cpu_count, 1);
    CHECK_EQ(info.other_count, 4);
}

static void test_malformed(void) {
    madt_info_t info;

    // A table shorter than the fixed MADT fields.
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    const acpi_madt_t *madt = end();
    uint32_t short_length = sizeof(acpi_madt_t) - 1;
    memcpy(table + offsetof(acpi_sdt_header_t, length), &short_length, sizeof short_length);
    CHECK_EQ(madt_parse(madt, &info, nullptr, 0, nullptr, 0), KSTATUS_MALFORMED);

    // No structures at all is valid, if useless.
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    CHECK_EQ(madt_parse(end(), &info, nullptr, 0, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(info.cpu_count, 0);

    // A length of 0 or 1 can't even cover the header.
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    add_lapic(1, 0, MADT_LAPIC_ENABLED);
    add_raw(0x7F, 0);
    CHECK_EQ(madt_parse(end(), &info, nullptr, 0, nullptr, 0), KSTATUS_MALFORMED);
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    add_raw(0x7F, 1);
    CHECK_EQ(madt_parse(end(), &info, nullptr, 0, nullptr, 0), KSTATUS_MALFORMED);

    // Known types shorter than their structure.
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    add_raw(MADT_TYPE_LOCAL_APIC, sizeof(madt_local_apic_t) - 2);
    CHECK_EQ(madt_parse(end(), &info, nullptr, 0, nullptr, 0), KSTATUS_MALFORMED);
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    add_raw(MADT_TYPE_IO_APIC, sizeof(madt_io_apic_t) - 1);
    CHECK_EQ(madt_parse(end(), &info, nullptr, 0, nullptr, 0), KSTATUS_MALFORMED);
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    add_raw(MADT_TYPE_LOCAL_X2APIC, sizeof(madt_local_x2apic_t) - 4);
    CHECK_EQ(madt_parse(end(), &info, nullptr, 0, nullptr, 0), KSTATUS_MALFORMED);

    // A structure that runs past the end of the table.
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    add_lapic(1, 0, MADT_LAPIC_ENABLED);
    add_ioapic(2, IOAPIC_DEFAULT, 0);
    table_len -= 1;
    CHECK_EQ(madt_parse(end(), &info, nullptr, 0, nullptr, 0), KSTATUS_MALFORMED);

    // A stray byte after the last structure.
    begin(MADT_REVISION_ONLINE_CAPABLE, MADT_LAPIC_DEFAULT, 0);
    add_lapic(1, 0, MADT_LAPIC_ENABLED);
    append((const uint8_t[]){0}, 1);
    CHECK_EQ(madt_parse(end(), &info, nullptr, 0, nullptr, 0), KSTATUS_MALFORMED);
}

// The target's MADT, dumped from /sys/firmware/acpi/tables/APIC on its Arch
// install: AMI firmware, OEM "ALASKA", revision 5, 476 bytes.
static const uint8_t target_madt[] = {
#embed "fixtures/target-madt.bin"
};

// In MADT order: each P-core's two threads side by side, then the E-cores.
static const uint32_t target_ids[] = {
    0, 1, 8, 9, 16, 17, 24, 25, 32, 33, 40, 41, 48, 49, 56, 57, // P-cores
    72, 74, 76, 78,                                             // E-cores
};
#define TARGET_CPUS (sizeof target_ids / sizeof target_ids[0])

static void test_target_madt(void) {
    const acpi_madt_t *madt = (const acpi_madt_t *)target_madt;
    CHECK(acpi_checksum_ok(target_madt, sizeof target_madt));
    CHECK_EQ(madt->header.length, sizeof target_madt);

    madt_cpu_t cpus[TARGET_CPUS];
    madt_ioapic_t ioapics[1];
    madt_info_t info;
    CHECK_EQ(madt_parse(madt, &info, cpus, TARGET_CPUS, ioapics, 1), KSTATUS_SUCCESS);
    CHECK_EQ(info.lapic_phys, MADT_LAPIC_DEFAULT);
    CHECK_EQ(info.flags, MADT_FLAG_PCAT_COMPAT);
    CHECK_EQ(info.cpu_count, TARGET_CPUS);
    // Twelve more Local APIC entries, disabled with the broadcast ID: the
    // firmware is shared with parts that have more threads.
    CHECK_EQ(info.cpu_disabled, 12);
    CHECK_EQ(info.cpu_online_capable, 0);
    CHECK_EQ(info.cpu_duplicate, 0);
    CHECK_EQ(info.ioapic_count, 1);
    CHECK_EQ(info.override_count, 2);
    CHECK_EQ(info.nmi_count, 24);
    CHECK_EQ(info.other_count, 0);

    for (size_t i = 0; i < TARGET_CPUS; i++) {
        CHECK_EQ(cpus[i].apic_id, target_ids[i]);
        CHECK_EQ(cpus[i].uid, i);
    }
    CHECK_EQ(ioapics[0].id, 2);
    CHECK_EQ(ioapics[0].phys, IOAPIC_DEFAULT);
    CHECK_EQ(ioapics[0].gsi_base, 0);
}

int main(void) {
    test_target_madt();
    test_desktop();
    test_capacity();
    test_x2apic_only();
    test_x2apic_below_255_with_lapics();
    test_duplicates_and_broadcast();
    test_online_capable();
    test_lapic_address_override();
    test_other_types();
    test_malformed();
    return test_result();
}
