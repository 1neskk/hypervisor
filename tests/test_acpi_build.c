#include <string.h>
#include "acpi/build.h"
#include "acpi/fadt.h"
#include "acpi/madt.h"
#include "acpi/tables.h"
#include "test.h"

// The VMM's own parsers read what acpi_build() wrote, at its physical address.
#define OUT_PHYS 0xE0000u
#define CPUS     20u

static uint8_t memory[0x20000] __attribute__((aligned(16)));

static const void *map(void *ctx, uint64_t phys, uint64_t len) {
    (void)ctx;
    if (phys < OUT_PHYS || phys - OUT_PHYS > sizeof memory || len > sizeof memory - (phys - OUT_PHYS)) {
        return nullptr;
    }
    return memory + (phys - OUT_PHYS);
}

static uint8_t apic_ids[CPUS];

static acpi_build_config_t target(void) {
    for (uint32_t i = 0; i < CPUS; i++) {
        apic_ids[i] = (uint8_t)(i < 16 ? i / 2 * 8 + i % 2 : 72 + (i - 16) * 2); // as on the i7-12700K
    }
    return (acpi_build_config_t){
        .apic_ids = apic_ids,
        .cpu_count = CPUS,
        .lapic_phys = 0xFEE00000,
        .ecam = {.base_phys = 0xC0000000, .bus_end = 0xE0},
        .reset_port = 0xCF9,
        .reset_value = 6,
        .sleep_control_port = 0x600,
        .sleep_status_port = 0x601,
    };
}

static void test_tables(void) {
    acpi_build_config_t config = target();
    uint64_t rsdp_phys = 0;
    memset(memory, 0xAA, sizeof memory); // the tables' reserved fields must still be 0
    CHECK_EQ(acpi_build(&config, memory, sizeof memory, OUT_PHYS, &rsdp_phys), KSTATUS_SUCCESS);

    acpi_tables_t tables;
    CHECK_EQ(acpi_tables_init(&tables, rsdp_phys, map, nullptr), KSTATUS_SUCCESS);
    CHECK(tables.xsdt);
    CHECK_EQ(tables.count, 3);
    CHECK_EQ(rsdp_phys % 16, 0);

    const acpi_sdt_header_t *table;
    CHECK_EQ(acpi_table_find(&tables, ACPI_SIG_MADT, 0, &table), KSTATUS_SUCCESS);
    madt_info_t madt;
    madt_cpu_t cpus[CPUS];
    CHECK_EQ(madt_parse((const acpi_madt_t *)table, &madt, cpus, CPUS, nullptr, 0), KSTATUS_SUCCESS);
    CHECK_EQ(madt.cpu_count, CPUS);
    CHECK_EQ(madt.ioapic_count, 0);
    CHECK_EQ(madt.lapic_phys, 0xFEE00000);
    CHECK_EQ(cpus[1].apic_id, 1);
    CHECK_EQ(cpus[2].apic_id, 8);
    CHECK_EQ(cpus[19].apic_id, 78);

    CHECK_EQ(acpi_table_find(&tables, ACPI_SIG_MCFG, 0, &table), KSTATUS_SUCCESS);
    mcfg_ecam_t ecam;
    uint32_t count;
    CHECK_EQ(mcfg_parse((const acpi_mcfg_t *)table, &ecam, 1, &count), KSTATUS_SUCCESS);
    CHECK_EQ(count, 1);
    CHECK_EQ(ecam.base_phys, 0xC0000000);
    CHECK_EQ(ecam.bus_end, 0xE0);

    CHECK_EQ(acpi_table_find(&tables, ACPI_SIG_FADT, 0, &table), KSTATUS_SUCCESS);
    fadt_info_t fadt;
    CHECK_EQ(fadt_parse(table, &fadt), KSTATUS_SUCCESS);
    CHECK(fadt.flags & FADT_FLAG_HW_REDUCED_ACPI);
    CHECK(fadt.flags & FADT_FLAG_RESET_REG_SUP);
    CHECK_EQ(fadt.reset_reg.space_id, ACPI_GAS_SPACE_SYSTEM_IO);
    CHECK_EQ(fadt.reset_reg.address, 0xCF9);
    CHECK_EQ(fadt.reset_value, 6);
    CHECK_EQ(fadt.sleep_control.address, 0x600);
    CHECK_EQ(fadt.sleep_status.address, 0x601);
    CHECK_EQ(fadt.pm_tmr.address, 0);

    // The XSDT must not list the DSDT, which only the FADT points at.
    acpi_fadt_t raw;
    memcpy(&raw, table, sizeof raw);
    CHECK_EQ(acpi_table_map(&tables, raw.x_dsdt, "DSDT", &table), KSTATUS_SUCCESS);
}

// Every size below the needed one fails and stays inside the buffer.
static void test_too_small(void) {
    acpi_build_config_t config = target();
    uint64_t rsdp_phys;
    size_t size = 0;
    while (acpi_build(&config, memory, size, OUT_PHYS, &rsdp_phys) == KSTATUS_OUT_OF_MEMORY) {
        size++;
    }
    CHECK(size > 700 && size < 2048);
    memset(memory, 0xAA, sizeof memory);
    CHECK_EQ(acpi_build(&config, memory, size - 1, OUT_PHYS, &rsdp_phys), KSTATUS_OUT_OF_MEMORY);
    CHECK_EQ(memory[size - 1], 0xAA);
    CHECK_EQ(acpi_build(&config, memory, size, OUT_PHYS, &rsdp_phys), KSTATUS_SUCCESS);
    CHECK_EQ(memory[size], 0xAA);
}

int main(void) {
    test_tables();
    test_too_small();
    return test_result();
}
