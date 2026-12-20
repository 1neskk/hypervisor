#include "acpi/acpi.h"
#include "acpi/tables.h"
#include "arch/cpuid.h"
#include "mm/hhdm.h"
#include "serial.h"

static acpi_tables_t tables;
static acpi_platform_t platform;
static bool platform_ready;

// Every ACPI table sits in RAM the memory map lists, and the HHDM maps all of
// it, so "mapping" a table is an address computation and nothing is ever
// unmapped. The check turns a firmware pointer past the HHDM into an error
// instead of a page fault.
static const void *map_hhdm(void *ctx, uint64_t phys, uint64_t len) {
    if (!hhdm_covers(phys, len)) {
        return nullptr;
    }
    return phys_to_virt(phys);
}

// Prints a fixed-size, unterminated name such as a signature or an OEM ID,
// with anything unprintable as '?'.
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

// Lists every table the root names and whether it checks out. Only the MADT
// has to: a broken table the VMM never reads is reported, not fatal.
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

// This CPU's APIC ID (SDM Vol. 3A, "CPUID Extensions And Topology Enumeration"
// and "Consistency of APIC IDs and CPUID"). When leaf 0BH exists, its EDX holds
// all 32 bits, in xAPIC and x2APIC mode alike; the leaf exists when the CPU
// implements it and its EBX is nonzero. CPUID.01H:EBX[31:24], the initial APIC
// ID, holds only the low 8 bits.
static uint32_t current_apic_id(void) {
    if (cpuid(CPUID_LEAF_VENDOR, 0).eax >= CPUID_LEAF_EXT_TOPOLOGY) {
        cpuid_regs_t regs = cpuid(CPUID_LEAF_EXT_TOPOLOGY, 0);
        if (regs.ebx != 0) {
            return regs.edx;
        }
    }
    return cpuid(CPUID_LEAF_FEATURES, 0).ebx >> CPUID_FEATURES_EBX_APIC_ID_SHIFT;
}

// ACPI asks firmware to list the boot processor first. Says whether it did,
// since per-CPU numbering will start from that list.
static void report_boot_cpu(void) {
    uint32_t apic_id = current_apic_id();
    puts("[acpi] boot CPU APIC ID        ");
    putdec(apic_id);
    puts("\n");

    for (uint32_t i = 0; i < platform.madt.cpu_count; i++) {
        if (platform.cpus[i].apic_id != apic_id) {
            continue;
        }
        if (i == 0) {
            puts("[acpi] The boot CPU is the MADT's first processor.\n");
        } else {
            puts("[acpi] WARNING: The boot CPU is MADT processor ");
            putdec(i);
            puts(", not the first.\n");
        }
        return;
    }
    puts("[acpi] WARNING: The MADT does not list the boot CPU.\n");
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
    report_boot_cpu();

    platform_ready = true;
    return KSTATUS_SUCCESS;
}

const acpi_platform_t *acpi_platform(void) {
    return platform_ready ? &platform : nullptr;
}
