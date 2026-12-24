#include "acpi/acpi.h"
#include "acpi/tables.h"
#include "mm/hhdm.h"
#include "mm/page.h"
#include "serial.h"

static acpi_tables_t tables;
static acpi_platform_t platform;
static bool platform_ready;

// The HHDM already maps every table, so this only computes an address. A bad
// firmware pointer becomes an error here instead of a page fault.
static const void *map_hhdm(void *ctx, uint64_t phys, uint64_t len) {
    if (!hhdm_covers(phys, len)) {
        return nullptr;
    }
    return phys_to_virt(phys);
}

// Prints a fixed-size, unterminated name, with anything unprintable as '?'.
static void put_name(const char *name, size_t len) {
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        putc(c >= 0x20 && c < 0x7F ? c : '?');
    }
}

static void put_status(kstatus_t status) {
    puts(kstatus_str(status));
    puts("\n");
}

// Only the MADT and FADT must check out. A broken table the VMM never reads is
// reported, not fatal.
static void report_tables(void) {
    puts("[acpi] RSDP revision ");
    putdec(tables.rsdp_revision);
    puts(", OEM \"");
    put_name(tables.oem_id, sizeof tables.oem_id - 1);
    puts("\"\n");
    kv(tables.xsdt ? "[acpi] XSDT at " : "[acpi] RSDT at ", tables.root_phys);

    for (uint32_t i = 0; i < tables.count; i++) {
        uint64_t phys = acpi_table_phys(&tables, i);
        puts("[acpi]   ");
        if (!phys) {
            puts("(empty entry)\n");
            continue;
        }

        const acpi_sdt_header_t *header = map_hhdm(nullptr, phys, sizeof *header);
        if (!header) {
            puts("???? at ");
            puthex(phys);
            puts(", outside the HHDM\n");
            continue;
        }
        put_name(header->signature, sizeof header->signature);
        puts(" at ");
        puthex(phys);
        puts(", ");
        putdec(header->length);
        puts(" bytes");

        const acpi_sdt_header_t *table;
        kstatus_t status = acpi_table_map(&tables, phys, nullptr, &table);
        if (kstatus_failed(status)) {
            puts(", ");
            put_status(status);
            continue;
        }
        puts("\n");
    }
}

// Reads the MADT twice: once to count, then into lists allocated to size.
static kstatus_t read_madt(heap_t *heap) {
    const acpi_sdt_header_t *header;
    kstatus_t status = acpi_table_find(&tables, ACPI_SIG_MADT, 0, &header);
    if (kstatus_failed(status)) {
        puts("[acpi] ERROR: No valid MADT: ");
        put_status(status);
        return status;
    }
    const acpi_madt_t *madt = (const acpi_madt_t *)header;

    madt_info_t info;
    status = madt_parse(madt, &info, nullptr, 0, nullptr, 0);
    if (kstatus_failed(status)) {
        puts("[acpi] ERROR: The MADT is malformed: ");
        put_status(status);
        return status;
    }
    if (info.cpu_count == 0) {
        puts("[acpi] ERROR: The MADT lists no usable processor.\n");
        return KSTATUS_NOT_FOUND;
    }

    void *cpus = nullptr, *ioapics = nullptr;
    status = heap_alloc(heap, info.cpu_count * sizeof(madt_cpu_t), &cpus);
    if (kstatus_succeeded(status) && info.ioapic_count) {
        status = heap_alloc(heap, info.ioapic_count * sizeof(madt_ioapic_t), &ioapics);
    }
    if (kstatus_succeeded(status)) {
        status = madt_parse(madt, &platform.madt, cpus, info.cpu_count, ioapics, info.ioapic_count);
    }
    if (kstatus_failed(status)) {
        puts("[acpi] ERROR: Could not keep the MADT's lists: ");
        put_status(status);
        if (cpus) {
            (void)heap_free(heap, cpus);
        }
        if (ioapics) {
            (void)heap_free(heap, ioapics);
        }
        return status;
    }

    platform.cpus = cpus;
    platform.ioapics = ioapics;
    kv("[acpi] MADT at ", virt_to_phys(madt));
    return KSTATUS_SUCCESS;
}

static void report_count(const char *name, uint32_t count) {
    puts("[acpi] ");
    puts(name);
    putdec(count);
    puts("\n");
}

static void report_madt(void) {
    const madt_info_t *info = &platform.madt;
    kv("[acpi] local APIC phys         ", info->lapic_phys);
    puts("[acpi] legacy 8259 PICs        ");
    puts(info->flags & MADT_FLAG_PCAT_COMPAT ? "yes\n" : "no\n");

    for (uint32_t i = 0; i < info->cpu_count; i++) {
        puts("[acpi] processor ");
        putdec(i);
        puts(": APIC ID ");
        putdec(platform.cpus[i].apic_id);
        puts(", UID ");
        putdec(platform.cpus[i].uid);
        puts("\n");
    }
    report_count("usable processors       ", info->cpu_count);
    report_count("online-capable entries  ", info->cpu_online_capable);
    report_count("disabled entries        ", info->cpu_disabled);
    report_count("duplicate entries       ", info->cpu_duplicate);

    for (uint32_t i = 0; i < info->ioapic_count; i++) {
        puts("[acpi] IOAPIC ");
        putdec(platform.ioapics[i].id);
        puts(" at ");
        puthex(platform.ioapics[i].phys);
        puts(", first GSI ");
        putdec(platform.ioapics[i].gsi_base);
        puts("\n");
    }
    if (info->ioapic_count == 0) {
        puts("[acpi] WARNING: The MADT lists no IOAPIC.\n");
    }
    report_count("interrupt overrides     ", info->override_count);
    report_count("local NMI entries       ", info->nmi_count);
    report_count("other entries           ", info->other_count);
}

static kstatus_t alloc_list(heap_t *heap, uint64_t count, uint64_t size, void **out) {
    *out = nullptr;
    return count ? heap_alloc(heap, count * size, out) : KSTATUS_SUCCESS;
}

static void free_list(heap_t *heap, void *list) {
    if (list) {
        (void)heap_free(heap, list);
    }
}

static void put_hex2(uint8_t value) {
    putc("0123456789abcdef"[value >> 4]);
    putc("0123456789abcdef"[value & 0xF]);
}

typedef struct {
    uint32_t bit;
    const char *name;
} flag_name_t;

// Prints the names of the set bits, comma separated. Bits with no name are left
// out, because the caller prints the raw value beside them.
static void put_flags(uint32_t flags, const flag_name_t *names, size_t count) {
    bool any = false;
    for (size_t i = 0; i < count; i++) {
        if (flags & names[i].bit) {
            puts(any ? ", " : "");
            puts(names[i].name);
            any = true;
        }
    }
    if (!any) {
        puts("none");
    }
}

static void put_gas(const acpi_gas_t *gas) {
    if (gas->address == 0) {
        puts("none");
        return;
    }
    if (gas->space_id == ACPI_GAS_SPACE_SYSTEM_IO) {
        puts("I/O ");
    } else if (gas->space_id == ACPI_GAS_SPACE_SYSTEM_MEMORY) {
        puts("MMIO ");
    } else {
        puts("address space ");
        putdec(gas->space_id);
        puts(" ");
    }
    puthex(gas->address);
    puts(", ");
    putdec(gas->bit_width);
    puts(" bits");
    if (gas->bit_offset) {
        puts(" from bit ");
        putdec(gas->bit_offset);
    }
}

static void report_gas(const char *name, const acpi_gas_t *gas) {
    puts("[acpi] ");
    puts(name);
    put_gas(gas);
    puts("\n");
}

static kstatus_t read_fadt(void) {
    const acpi_sdt_header_t *header;
    kstatus_t status = acpi_table_find(&tables, ACPI_SIG_FADT, 0, &header);
    if (kstatus_failed(status)) {
        puts("[acpi] ERROR: No valid FADT: ");
        put_status(status);
        return status;
    }
    status = fadt_parse(header, &platform.fadt);
    if (kstatus_failed(status)) {
        puts("[acpi] ERROR: The FADT is malformed: ");
        put_status(status);
        return status;
    }
    kv("[acpi] FADT at ", virt_to_phys(header));
    return KSTATUS_SUCCESS;
}

static const flag_name_t boot_arch_names[] = {
    {FADT_BOOT_ARCH_LEGACY_DEVICES, "legacy devices"},
    {FADT_BOOT_ARCH_8042, "8042"},
    {FADT_BOOT_ARCH_VGA_NOT_PRESENT, "no VGA"},
    {FADT_BOOT_ARCH_MSI_NOT_SUPPORTED, "no MSI"},
    {FADT_BOOT_ARCH_PCIE_ASPM_CONTROLS, "no OS ASPM"},
    {FADT_BOOT_ARCH_CMOS_RTC_NOT_PRESENT, "no CMOS RTC"},
};

static void report_fadt(void) {
    const fadt_info_t *fadt = &platform.fadt;
    bool hw_reduced = fadt->flags & FADT_FLAG_HW_REDUCED_ACPI;

    puts("[acpi] FADT revision ");
    putdec(fadt->revision);
    puts(", SCI IRQ ");
    putdec(fadt->sci_irq);
    puts(", flags ");
    puthex(fadt->flags);
    puts("\n");
    report_gas("PM1a control      ", &fadt->pm1a_cnt);
    report_gas("PM1b control      ", &fadt->pm1b_cnt);

    puts("[acpi] PM timer          ");
    put_gas(&fadt->pm_tmr);
    if (fadt->pm_tmr.address) {
        puts(fadt->flags & FADT_FLAG_TMR_VAL_EXT ? ", 32-bit counter" : ", 24-bit counter");
    }
    puts("\n");

    puts("[acpi] reset register    ");
    if (fadt->flags & FADT_FLAG_RESET_REG_SUP) {
        put_gas(&fadt->reset_reg);
        puts(", value ");
        puthex(fadt->reset_value);
    } else {
        puts("none");
    }
    puts("\n");

    puts("[acpi] HW-reduced        ");
    puts(hw_reduced ? "yes" : "no");
    puts(", low-power S0 idle ");
    puts(fadt->flags & FADT_FLAG_LOW_POWER_S0_IDLE_CAPABLE ? "yes\n" : "no\n");
    if (hw_reduced) {
        report_gas("sleep control     ", &fadt->sleep_control);
        report_gas("sleep status      ", &fadt->sleep_status);
    }

    puts("[acpi] boot arch         ");
    puthex(fadt->boot_arch);
    puts(": ");
    put_flags(fadt->boot_arch, boot_arch_names, sizeof boot_arch_names / sizeof boot_arch_names[0]);
    puts("\n");
}

// Without an MCFG the VMM can't reach config space past 256 bytes, which only
// the PCI config filter (M5) needs.
static kstatus_t read_mcfg(heap_t *heap) {
    const acpi_sdt_header_t *header;
    kstatus_t status = acpi_table_find(&tables, ACPI_SIG_MCFG, 0, &header);
    if (status == KSTATUS_NOT_FOUND) {
        puts("[acpi] WARNING: No MCFG: PCI config space past 256 bytes is out of reach.\n");
        return KSTATUS_SUCCESS;
    }
    if (kstatus_failed(status)) {
        puts("[acpi] ERROR: The MCFG is invalid: ");
        put_status(status);
        return status;
    }
    const acpi_mcfg_t *mcfg = (const acpi_mcfg_t *)header;

    uint32_t count;
    status = mcfg_parse(mcfg, nullptr, 0, &count);
    if (kstatus_failed(status)) {
        puts("[acpi] ERROR: The MCFG is malformed: ");
        put_status(status);
        return status;
    }

    void *ecam;
    status = alloc_list(heap, count, sizeof(mcfg_ecam_t), &ecam);
    if (kstatus_succeeded(status)) {
        status = mcfg_parse(mcfg, ecam, count, &count);
    }
    if (kstatus_failed(status)) {
        puts("[acpi] ERROR: Could not keep the MCFG's windows: ");
        put_status(status);
        free_list(heap, ecam);
        return status;
    }

    platform.ecam = ecam;
    platform.ecam_count = count;
    kv("[acpi] MCFG at ", virt_to_phys(mcfg));
    return KSTATUS_SUCCESS;
}

static void report_mcfg(void) {
    for (uint32_t i = 0; i < platform.ecam_count; i++) {
        const mcfg_ecam_t *ecam = &platform.ecam[i];
        puts("[acpi] ECAM segment ");
        putdec(ecam->segment);
        puts(", buses ");
        put_hex2(ecam->bus_start);
        puts("-");
        put_hex2(ecam->bus_end);
        puts(", base ");
        puthex(ecam->base_phys);
        puts("\n");
    }
}

// Without VT-d, any device of the guest could write over the VMM.
static kstatus_t read_dmar(heap_t *heap) {
    const acpi_sdt_header_t *header;
    kstatus_t status = acpi_table_find(&tables, ACPI_SIG_DMAR, 0, &header);
    if (status == KSTATUS_NOT_FOUND) {
        puts("[acpi] ERROR: No DMAR, so the VMM can't block DMA to its memory. Turn VT-d on in firmware setup.\n");
        return status;
    }
    if (kstatus_failed(status)) {
        puts("[acpi] ERROR: The DMAR is invalid: ");
        put_status(status);
        return status;
    }
    const acpi_dmar_t *dmar = (const acpi_dmar_t *)header;

    dmar_info_t info;
    status = dmar_parse(dmar, &info, nullptr, 0, nullptr, 0, nullptr, 0);
    if (kstatus_failed(status)) {
        puts("[acpi] ERROR: The DMAR is malformed: ");
        put_status(status);
        return status;
    }

    void *units = nullptr, *rmrrs = nullptr, *scopes = nullptr;
    status = alloc_list(heap, info.unit_count, sizeof(dmar_unit_t), &units);
    if (kstatus_succeeded(status)) {
        status = alloc_list(heap, info.rmrr_count, sizeof(dmar_rmrr_t), &rmrrs);
    }
    if (kstatus_succeeded(status)) {
        status = alloc_list(heap, info.scope_count, sizeof(dmar_scope_t), &scopes);
    }
    if (kstatus_succeeded(status)) {
        status = dmar_parse(dmar, &info, units, info.unit_count, rmrrs, info.rmrr_count, scopes, info.scope_count);
    }
    if (kstatus_failed(status)) {
        puts("[acpi] ERROR: Could not keep the DMAR's lists: ");
        put_status(status);
        free_list(heap, units);
        free_list(heap, rmrrs);
        free_list(heap, scopes);
        return status;
    }

    platform.dmar = info;
    platform.dmar_units = units;
    platform.dmar_rmrrs = rmrrs;
    platform.dmar_scopes = scopes;
    kv("[acpi] DMAR at ", virt_to_phys(dmar));
    return KSTATUS_SUCCESS;
}

static const flag_name_t dmar_flag_names[] = {
    {DMAR_FLAG_INTR_REMAP, "interrupt remapping"},
    {DMAR_FLAG_X2APIC_OPT_OUT, "x2APIC opt-out"},
    {DMAR_FLAG_DMA_CTRL_PLATFORM_OPT_IN, "platform DMA opt-in"},
};

// Prints "PCI endpoint 00:02.0", "IOAPIC 2 f0:1f.0", or for a two-hop path
// "PCI sub-hierarchy 00:1c.0/00.0".
static void report_scope(const dmar_scope_t *scope) {
    puts("[acpi]   ");
    switch (scope->type) {
    case DMAR_SCOPE_PCI_ENDPOINT:     puts("PCI endpoint "); break;
    case DMAR_SCOPE_PCI_SUBHIERARCHY: puts("PCI sub-hierarchy "); break;
    case DMAR_SCOPE_IOAPIC:           puts("IOAPIC "); break;
    case DMAR_SCOPE_HPET:             puts("HPET "); break;
    case DMAR_SCOPE_ACPI_NAMESPACE:   puts("ACPI device "); break;
    default:
        puts("scope type ");
        putdec(scope->type);
        puts(" ");
        break;
    }
    if (scope->type == DMAR_SCOPE_IOAPIC || scope->type == DMAR_SCOPE_HPET
        || scope->type == DMAR_SCOPE_ACPI_NAMESPACE) {
        putdec(scope->enum_id);
        puts(" ");
    }
    put_hex2(scope->start_bus);
    for (uint8_t i = 0; i < scope->hop_count; i++) {
        puts(i ? "/" : ":");
        put_hex2(scope->path[i].device);
        puts(".");
        putdec(scope->path[i].function);
    }
    puts("\n");
}

static void report_scopes(uint32_t first, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        report_scope(&platform.dmar_scopes[first + i]);
    }
}

static void report_dmar(void) {
    const dmar_info_t *info = &platform.dmar;
    if (info->unit_count == 0) {
        return;
    }

    puts("[acpi] DMAR host address width ");
    putdec(info->host_addr_width);
    puts(" bits, flags ");
    puthex(info->flags);
    puts(": ");
    put_flags(info->flags, dmar_flag_names, sizeof dmar_flag_names / sizeof dmar_flag_names[0]);
    puts("\n");

    for (uint32_t i = 0; i < info->unit_count; i++) {
        const dmar_unit_t *unit = &platform.dmar_units[i];
        puts("[acpi] remapping unit ");
        putdec(i);
        puts(": registers ");
        puthex(unit->reg_phys);
        puts(", size ");
        puthex(unit->reg_size);
        puts(", segment ");
        putdec(unit->segment);
        puts(unit->flags & DMAR_DRHD_INCLUDE_PCI_ALL ? ", all other PCI devices\n" : "\n");
        report_scopes(unit->scope_first, unit->scope_count);
    }

    // Inclusive limits, as Linux prints RMRRs.
    for (uint32_t i = 0; i < info->rmrr_count; i++) {
        const dmar_rmrr_t *rmrr = &platform.dmar_rmrrs[i];
        puts("[acpi] RMRR ");
        putdec(i);
        puts(": ");
        puthex(rmrr->base_phys);
        puts("-");
        puthex(rmrr->base_phys + rmrr->size - 1);
        puts(", segment ");
        putdec(rmrr->segment);
        puts("\n");
        report_scopes(rmrr->scope_first, rmrr->scope_count);
    }
    report_count("remapping units         ", info->unit_count);
    report_count("reserved memory regions ", info->rmrr_count);
    report_count("other DMAR structures   ", info->other_count);

    // The design remaps every interrupt and runs the guests in x2APIC mode.
    if (!(info->flags & DMAR_FLAG_INTR_REMAP)) {
        puts("[acpi] WARNING: The DMAR reports no interrupt remapping, which the design requires.\n");
    } else if (info->flags & DMAR_FLAG_X2APIC_OPT_OUT) {
        puts("[acpi] WARNING: The DMAR asks the OS not to enable x2APIC, which the design uses.\n");
    }
}

// IA-PC HPET Specification 1.0a, "The ACPI 2.0 HPET Description Table (HPET)"
#define ACPI_SIG_HPET "HPET"
typedef struct __attribute__((packed)) {
    acpi_sdt_header_t header;
    uint32_t block_id;
    acpi_gas_t base;
    uint8_t number;
    uint16_t min_tick;
    uint8_t attributes;
} acpi_hpet_t;
_Static_assert(sizeof(acpi_hpet_t) == 56, "acpi_hpet_t size");

static kstatus_t read_hpet(void) {
    const acpi_sdt_header_t *header;
    kstatus_t status = acpi_table_find(&tables, ACPI_SIG_HPET, 0, &header);
    if (status == KSTATUS_NOT_FOUND) {
        return KSTATUS_SUCCESS;
    }
    const acpi_hpet_t *hpet = (const acpi_hpet_t *)header;
    if (kstatus_succeeded(status)
        && (header->length < sizeof *hpet || hpet->base.space_id != ACPI_GAS_SPACE_SYSTEM_MEMORY
            || (hpet->base.address & PAGE_MASK) || !hhdm_covers(hpet->base.address, PAGE_SIZE))) {
        status = KSTATUS_MALFORMED;
    }
    if (kstatus_failed(status)) {
        puts("[acpi] ERROR: The HPET table is unusable: ");
        put_status(status);
        return status;
    }
    platform.hpet_phys = hpet->base.address;
    platform.hpet_number = hpet->number;
    kv("[acpi] HPET at ", platform.hpet_phys);
    return KSTATUS_SUCCESS;
}

kstatus_t acpi_init(uint64_t rsdp_phys, heap_t *heap) {
    if (!heap) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    if (!rsdp_phys) {
        puts("[acpi] ERROR: The loader found no RSDP.\n");
        return KSTATUS_NOT_FOUND;
    }

    kstatus_t status = acpi_tables_init(&tables, rsdp_phys, map_hhdm, nullptr);
    if (kstatus_failed(status)) {
        kv("[acpi] RSDP at ", rsdp_phys);
        kv("[acpi] root table at ", tables.root_phys);
        puts("[acpi] ERROR: The RSDP or its root table is invalid: ");
        put_status(status);
        return status;
    }
    report_tables();

    status = read_madt(heap);
    if (kstatus_failed(status)) {
        return status;
    }
    report_madt();

    status = read_fadt();
    if (kstatus_failed(status)) {
        return status;
    }
    report_fadt();

    status = read_mcfg(heap);
    if (kstatus_failed(status)) {
        return status;
    }
    report_mcfg();

    status = read_hpet();
    if (kstatus_failed(status)) {
        return status;
    }

    status = read_dmar(heap);
    if (kstatus_failed(status)) {
        return status;
    }
    report_dmar();

    platform_ready = true;
    return KSTATUS_SUCCESS;
}

const acpi_platform_t *acpi_platform(void) {
    return platform_ready ? &platform : nullptr;
}

static void hide(const char *signature, const char *name) {
    uint32_t renamed = acpi_tables_rename(&tables, signature, name);
    puts("[acpi] hid the ");
    puts(signature);
    puts(" from guest 0, tables renamed to ");
    puts(name);
    puts(": ");
    putdec(renamed);
    puts("\n");
}

// Taking them out of the XSDT would move entries that firmware may still add to. Xen
// hides the DMAR under the same name.
void acpi_hide_tables(void) {
    hide(ACPI_SIG_DMAR, "XMAR");
    hide(ACPI_SIG_HPET, "XPET");
}
