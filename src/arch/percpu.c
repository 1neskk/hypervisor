#include "arch/percpu.h"
#include "arch/cpuid.h"
#include "arch/idt.h"
#include "arch/msr.h"
#include "mm/hhdm.h"
#include "mm/pmm.h"
#include "serial.h"

static const gdt_t gdt_template = {
    .seg = {
        {0},
        {0x0000, 0x0000, 0x00, 0x9B, 0x20, 0x00}, // Code
        {0x0000, 0x0000, 0x00, 0x93, 0x00, 0x00}, // Data
    },
};

// Static, because percpu_init_boot() runs before the frame allocator exists.
static percpu_t boot_area;

// By processor number, once percpu_init() ran.
static percpu_t **areas;
static uint32_t area_count;

static inline void store_gdtr(gdt_ptr_t *gdtr) {
    __asm__ volatile("sgdt %0" : "=m"(*gdtr) : : "memory");
}

static inline uint16_t store_tr(void) {
    uint16_t selector;
    __asm__ volatile("str %0" : "=r"(selector) : : "memory");
    return selector;
}

// The IST slots point at the top of the area's stacks, which grow down. The TSS
// descriptor is written as available, so a loaded area can be prepared again.
// SDM Vol. 3A, "Interrupt Stack Table"
static kstatus_t percpu_prepare(percpu_t *cpu, uint32_t index, uint32_t apic_id) {
    cpu->self = cpu;
    cpu->index = index;
    cpu->apic_id = apic_id;
    cpu->gdt = gdt_template;
    // IST slots are 1-based in the gate and 0-based in the TSS. An I/O map base
    // past the TSS limit means there is no I/O permission bitmap.
    cpu->tss = (tss64_t){
        .ist = {
            [IST_DF - 1]  = (uint64_t)(cpu->ist_df + IST_STACK_SIZE),
            [IST_NMI - 1] = (uint64_t)(cpu->ist_nmi + IST_STACK_SIZE),
            [IST_MC - 1]  = (uint64_t)(cpu->ist_mc + IST_STACK_SIZE),
        },
        .iomap_base = sizeof(tss64_t),
    };
    return write_tss(&cpu->gdt.tss, (uint64_t)&cpu->tss);
}

// GS base comes last, because loading GS in reload_gdt zeroes it. LTR marks the
// descriptor busy, so loading an area twice raises #GP unless prepared again.
// SDM Vol. 3A, "Segment Loading Instructions in IA-32e Mode"
static void percpu_load(percpu_t *cpu) {
    __asm__ volatile("cli" : : : "memory", "cc"); // the VMM runs with interrupts off

    gdt_ptr_t gdt_ptr = {
        .limit = sizeof(cpu->gdt) - 1,
        .base  = (uint64_t)&cpu->gdt,
    };
    reload_gdt(&gdt_ptr, GDT_KERNEL_CODE_SELECTOR, GDT_KERNEL_DATA_SELECTOR); // lgdt + reload CS/SS/DS/ES/FS/GS
    load_tss(GDT_TSS_SELECTOR);
    wrmsr(IA32_GS_BASE, (uint64_t)cpu);
}

// Reads the registers back instead of trusting what was written.
static kstatus_t percpu_check_loaded(percpu_t *cpu) {
    gdt_ptr_t gdtr;
    store_gdtr(&gdtr);
    uint64_t gs_base = rdmsr(IA32_GS_BASE);
    uint16_t tr = store_tr();
    if (gs_base != (uint64_t)cpu || this_cpu() != cpu || gdtr.base != (uint64_t)&cpu->gdt
        || tr != GDT_TSS_SELECTOR) {
        puts("[percpu] ERROR: The processor with APIC ID ");
        putdec(cpu->apic_id);
        puts(" does not use its per-CPU area.\n");
        kv("[percpu] area     ", (uint64_t)cpu);
        kv("[percpu] GS base  ", gs_base);
        kv("[percpu] GDTR base", gdtr.base);
        kv("[percpu] TR       ", tr);
        return KSTATUS_FAILURE;
    }
    return KSTATUS_SUCCESS;
}

kstatus_t percpu_init_boot(void) {
    percpu_t *cpu = &boot_area;
    kstatus_t status = percpu_prepare(cpu, 0, cpuid_apic_id());
    if (kstatus_failed(status)) {
        puts("[percpu] ERROR: Could not prepare the boot CPU's area.\n");
        return status;
    }
    cpu->boot_cpu = true;
    percpu_load(cpu);

    status = percpu_check_loaded(cpu);
    if (kstatus_failed(status)) {
        return status;
    }

    kv("[percpu] boot CPU area at ", (uint64_t)cpu);
    return KSTATUS_SUCCESS;
}

kstatus_t percpu_init(const acpi_platform_t *platform, heap_t *heap) {
    if (!platform || !heap) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    uint32_t count = platform->madt.cpu_count;
    uint32_t boot_index = 0;
    while (boot_index < count && platform->cpus[boot_index].apic_id != boot_area.apic_id) {
        boot_index++;
    }
    if (boot_index == count) {
        puts("[percpu] ERROR: The MADT does not list the boot CPU, APIC ID ");
        putdec(boot_area.apic_id);
        puts(".\n");
        return KSTATUS_NOT_FOUND;
    }
    // ACPI asks firmware to list the boot CPU first, but numbering works without.
    // ACPI 6.5, "MADT Processor Local APIC / SAPIC Structure Entry Order"
    if (boot_index != 0) {
        puts("[percpu] WARNING: The boot CPU is MADT processor ");
        putdec(boot_index);
        puts(", not the first.\n");
    }

    void *table;
    kstatus_t status = heap_alloc(heap, count * sizeof(percpu_t *), &table);
    if (kstatus_failed(status)) {
        puts("[percpu] ERROR: No memory for the area table.\n");
        return status;
    }
    areas = table;
    area_count = count;

    // A failure here leaks the areas already allocated, but the boot panics anyway.
    for (uint32_t i = 0; i < count; i++) {
        if (i == boot_index) {
            boot_area.index = i;
            areas[i] = &boot_area;
            continue;
        }

        uint64_t area_phys;
        status = pmm_alloc(sizeof(percpu_t) / PAGE_SIZE, PAGE_SIZE, &area_phys);
        if (kstatus_failed(status)) {
            puts("[percpu] ERROR: No memory for processor ");
            putdec(i);
            puts("'s area.\n");
            return status;
        }
        areas[i] = phys_to_virt(area_phys);
        status = percpu_prepare(areas[i], i, platform->cpus[i].apic_id);
        if (kstatus_failed(status)) {
            return status;
        }
    }

    puts("[percpu] boot CPU is processor ");
    putdec(boot_area.index);
    puts(", APIC ID ");
    putdec(boot_area.apic_id);
    puts("\n[percpu] per-CPU areas ");
    putdec(area_count);
    puts(", ");
    putdec(sizeof(percpu_t));
    puts(" bytes each\n");
    return KSTATUS_SUCCESS;
}

kstatus_t percpu_init_ap(void) {
    uint32_t apic_id = cpuid_apic_id();
    for (uint32_t i = 0; i < area_count; i++) {
        if (areas[i]->apic_id == apic_id) {
            percpu_load(areas[i]);
            return percpu_check_loaded(areas[i]);
        }
    }

    puts("[percpu] ERROR: The MADT does not list this processor, APIC ID ");
    putdec(apic_id);
    puts(".\n");
    return KSTATUS_NOT_FOUND;
}

uint32_t percpu_count(void) {
    return area_count;
}

percpu_t *percpu_get(uint32_t index) {
    return index < area_count ? areas[index] : nullptr;
}
