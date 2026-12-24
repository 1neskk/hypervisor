#include "acpi/build.h"
#include "acpi/fadt.h"
#include "acpi/madt.h"
#include "acpi/tables.h"
#include "mem.h"

#define TABLE_ALIGN   64u
#define FADT_REVISION 6u
#define FADT_MINOR    5u
#define XSDT_ENTRIES  3u // the FADT, MADT and MCFG

static const uint8_t dsdt[] = {
#embed "guest1.aml"
};

typedef struct {
    uint8_t *start;
    size_t   used, size;
    uint64_t phys;
} arena_t;

// Zeroed. nullptr once the space runs out.
static void *take(arena_t *arena, size_t size, uint64_t *phys_out) {
    size_t at = (arena->used + TABLE_ALIGN - 1) & ~(size_t)(TABLE_ALIGN - 1);
    *phys_out = arena->phys + at;
    if (at > arena->size || size > arena->size - at) {
        return nullptr;
    }
    arena->used = at + size;
    return memset(arena->start + at, 0, size);
}

static uint8_t checksum(const void *data, size_t size) {
    const uint8_t *bytes = data;
    uint8_t sum = 0;
    for (size_t i = 0; i < size; i++) {
        sum += bytes[i];
    }
    return (uint8_t)-sum;
}

static void start_table(acpi_sdt_header_t *header, const char *signature, size_t length, uint8_t revision) {
    memcpy(header->signature, signature, sizeof header->signature);
    header->length = (uint32_t)length;
    header->revision = revision;
    memcpy(header->oem_id, "ELFKRN", sizeof header->oem_id);
    memcpy(header->oem_table_id, "GUEST1  ", sizeof header->oem_table_id);
    header->oem_revision = 1;
    memcpy(&header->creator_id, "ELFK", sizeof header->creator_id);
    header->creator_revision = 1;
}

static acpi_gas_t io_byte(uint16_t port) {
    return (acpi_gas_t){.space_id = ACPI_GAS_SPACE_SYSTEM_IO, .bit_width = 8, .access_size = 1, .address = port};
}

static void fill_fadt(acpi_fadt_t *fadt, const acpi_build_config_t *config, uint64_t dsdt_phys) {
    start_table(&fadt->header, ACPI_SIG_FADT, sizeof *fadt, FADT_REVISION);
    fadt->minor_version = FADT_MINOR;
    fadt->x_dsdt = dsdt_phys;
    fadt->iapc_boot_arch = FADT_BOOT_ARCH_VGA_NOT_PRESENT | FADT_BOOT_ARCH_CMOS_RTC_NOT_PRESENT;
    fadt->flags = FADT_FLAG_WBINVD | FADT_FLAG_PWR_BUTTON | FADT_FLAG_SLP_BUTTON | FADT_FLAG_RESET_REG_SUP
                  | FADT_FLAG_HW_REDUCED_ACPI;
    fadt->reset_reg = io_byte(config->reset_port);
    fadt->reset_value = config->reset_value;
    fadt->sleep_control_reg = io_byte(config->sleep_control_port);
    fadt->sleep_status_reg = io_byte(config->sleep_status_port);
    fadt->header.checksum = checksum(fadt, sizeof *fadt);
}

static void fill_madt(acpi_madt_t *madt, const acpi_build_config_t *config, size_t length) {
    start_table(&madt->header, ACPI_SIG_MADT, length, MADT_REVISION_ONLINE_CAPABLE);
    madt->lapic_phys = config->lapic_phys;
    uint8_t *at = (uint8_t *)(madt + 1);
    for (uint32_t i = 0; i < config->cpu_count; i++) {
        const madt_local_apic_t entry = {
            .entry = {MADT_TYPE_LOCAL_APIC, sizeof entry},
            .uid = (uint8_t)i,
            .apic_id = config->apic_ids[i],
            .flags = MADT_LAPIC_ENABLED,
        };
        memcpy(at + i * sizeof entry, &entry, sizeof entry);
    }
    madt->header.checksum = checksum(madt, length);
}

static void fill_mcfg(acpi_mcfg_t *mcfg, const acpi_build_config_t *config, size_t length) {
    start_table(&mcfg->header, ACPI_SIG_MCFG, length, 1);
    const mcfg_allocation_t allocation = {
        .base_phys = config->ecam.base_phys,
        .segment = config->ecam.segment,
        .bus_start = config->ecam.bus_start,
        .bus_end = config->ecam.bus_end,
    };
    memcpy(mcfg + 1, &allocation, sizeof allocation);
    mcfg->header.checksum = checksum(mcfg, length);
}

kstatus_t acpi_build(const acpi_build_config_t *config, uint8_t *out, size_t size, uint64_t out_phys,
                     uint64_t *rsdp_phys) {
    size_t madt_size = sizeof(acpi_madt_t) + config->cpu_count * sizeof(madt_local_apic_t);
    size_t mcfg_size = sizeof(acpi_mcfg_t) + sizeof(mcfg_allocation_t);
    size_t xsdt_size = sizeof(acpi_sdt_header_t) + XSDT_ENTRIES * ACPI_XSDT_ENTRY_SIZE;
    arena_t arena = {.start = out, .size = size, .phys = out_phys};
    uint64_t dsdt_phys, xsdt_phys, entries[XSDT_ENTRIES];

    acpi_rsdp_t *rsdp = take(&arena, sizeof *rsdp, rsdp_phys);
    acpi_sdt_header_t *xsdt = take(&arena, xsdt_size, &xsdt_phys);
    acpi_fadt_t *fadt = take(&arena, sizeof *fadt, &entries[0]);
    acpi_madt_t *madt = take(&arena, madt_size, &entries[1]);
    acpi_mcfg_t *mcfg = take(&arena, mcfg_size, &entries[2]);
    void *dsdt_copy = take(&arena, sizeof dsdt, &dsdt_phys);
    if (!rsdp || !xsdt || !fadt || !madt || !mcfg || !dsdt_copy) {
        return KSTATUS_OUT_OF_MEMORY;
    }

    memcpy(dsdt_copy, dsdt, sizeof dsdt);
    fill_fadt(fadt, config, dsdt_phys);
    fill_madt(madt, config, madt_size);
    fill_mcfg(mcfg, config, mcfg_size);

    start_table(xsdt, ACPI_SIG_XSDT, xsdt_size, 1);
    memcpy(xsdt + 1, entries, sizeof entries);
    xsdt->checksum = checksum(xsdt, xsdt_size);

    memcpy(rsdp->signature, ACPI_RSDP_SIGNATURE, sizeof rsdp->signature);
    memcpy(rsdp->oem_id, "ELFKRN", sizeof rsdp->oem_id);
    rsdp->revision = ACPI_RSDP_REVISION_2;
    rsdp->length = sizeof *rsdp;
    rsdp->xsdt_phys = xsdt_phys;
    rsdp->checksum = checksum(rsdp, ACPI_RSDP_V1_SIZE);
    rsdp->ext_checksum = checksum(rsdp, sizeof *rsdp);
    return KSTATUS_SUCCESS;
}
