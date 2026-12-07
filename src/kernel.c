#include <stddef.h>
#include "kernel.h"
#include "arch/exception.h"
#include "arch/idt.h"
#include "mm/hhdm.h"
#include "mm/pmm.h"
#include "serial.h"

static uint64_t bss_probe[512];

static gdt_t gdt __attribute((aligned(16))) = {
    .seg = {
        {0},
        {0x0000, 0x0000, 0x00, 0x9B, 0x20, 0x00}, // Code segment
        {0x0000, 0x0000, 0x00, 0x93, 0x00, 0x00}, // Data segment
    },
};

static tss64_t tss __attribute__((aligned(128)));

#define IST_STACK_SIZE 0x4000
static uint8_t ist_df [IST_STACK_SIZE] __attribute__((aligned(4096)));
static uint8_t ist_nmi[IST_STACK_SIZE] __attribute__((aligned(4096)));
static uint8_t ist_mc [IST_STACK_SIZE] __attribute__((aligned(4096)));

_Static_assert(sizeof(tss64_t)                  == 104, "TSS size");
_Static_assert(sizeof(tss_desc_t)               == 16, "TSS descriptor size");
_Static_assert(offsetof(tss64_t, ist)           == 0x24, "IST1 offset in TSS");
_Static_assert(offsetof(tss64_t, iomap_base)    == 0x66, "I/O map base offset in TSS");
_Static_assert(offsetof(gdt_t, seg[1])          == GDT_KERNEL_CODE_SELECTOR, "code selector");
_Static_assert(offsetof(gdt_t, seg[2])          == GDT_KERNEL_DATA_SELECTOR, "data selector");
_Static_assert(offsetof(gdt_t, tss)             == GDT_TSS_SELECTOR, "TSS selector");

kstatus_t kernel_init(boot_info_t *boot_info, uint64_t rsp, uint64_t cr3) {
    if (boot_info->magic != BOOT_INFO_MAGIC || boot_info->version != BOOT_INFO_VERSION
        || boot_info->size != sizeof(boot_info_t)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    kstatus_t status = hhdm_init(boot_info->hhdm_offset);
    if (kstatus_failed(status)) {
        return status;
    }

    kv("[kernel] boot_info    ", (uint64_t)boot_info);
    kv("[kernel] rsp          ", rsp);
    kv("[kernel] cr3          ", cr3);
    kv("[kernel] hhdm         ", boot_info->hhdm_offset);
    kv("[kernel] kernel phys  ", boot_info->kernel_phys_base);
    kv("[kernel] kernel virt  ", boot_info->kernel_virt_base);
    kv("[kernel] kernel_size  ", boot_info->kernel_size);
    kv("[kernel] mmap count   ", boot_info->mem_map_cnt);
    kv("[kernel] rsdp         ", boot_info->rsdp);
    kv("[kernel] fb base      ", boot_info->framebuffer.base);
    kv("[kernel] fb res       ", ((uint64_t)boot_info->framebuffer.width) << 32 | boot_info->framebuffer.height);
    kv("[kernel] fb pitch/bpp ", ((uint64_t)boot_info->framebuffer.pitch) << 32 | boot_info->framebuffer.bpp);

    for (int32_t i = 0; i < 512; i++) {
        if (bss_probe[i]) {
            return KSTATUS_FAILURE;
        }
    }

    uint64_t seen = 0, usable = 0;
    boot_mem_region_t *mem_map = phys_to_virt(boot_info->mem_map);
    for (uint64_t i = 0; i < boot_info->mem_map_cnt; i++) {
        seen |= 1ull << mem_map[i].type;
        if (mem_map[i].type == boot_mem_type_usable)
            usable += mem_map[i].size;
        if (i && mem_map[i].base < mem_map[i - 1].base + mem_map[i - 1].size) {
            return KSTATUS_FAILURE;
        }
    }

    kv("[kernel] seen memory types ", seen);
    kv("[kernel] usable memory     ", usable);

    if (!(seen & (1 << boot_mem_type_kernel)) || !(seen & (1 << boot_mem_type_page_table))
        || !(seen & (1 << boot_mem_type_boot_data))) {
        return KSTATUS_FAILURE;
    }

    const char* sig = phys_to_virt(boot_info->rsdp);
    const char* expected_sig = "RSD PTR ";
    for (int i = 0; i < 8; i++) {
        if (!boot_info->rsdp || sig[i] != expected_sig[i]) {
            return KSTATUS_FAILURE;
        }
    }

    kv("[kernel] RSDP signature    ", (uint64_t)sig);

    // UEFI handoff is in long mode, so we should be in long mode as well.
    if (!check_long_mode()) {
        puts("[kernel] ERROR: Long mode not enabled.\n");
        return KSTATUS_FAILURE;
    }
    else {
        puts("[kernel] Long mode enabled.\n");
    }

    status = init_gdt();
    if (kstatus_failed(status)) {
        return status;
    }

    status = exception_init(GDT_KERNEL_CODE_SELECTOR);
    if (kstatus_failed(status)) {
        puts("[kernel] ERROR: Failed to install the IDT.\n");
        return status;
    }
    puts("[kernel] IDT installed.\n");

    status = pmm_init(boot_info);
    if (kstatus_failed(status)) {
        return status;
    }

    status = pmm_self_test();
    if (kstatus_failed(status)) {
        return status;
    }

    return KSTATUS_SUCCESS;
}

kstatus_t init_gdt(void) {
    __asm__ volatile("cli");
    kstatus_t status;

    // IST slots are 1-based in the IDT gate and 0-based in the TSS.
    tss.ist[IST_DF  - 1] = (uint64_t)(ist_df  + IST_STACK_SIZE);
    tss.ist[IST_NMI - 1] = (uint64_t)(ist_nmi + IST_STACK_SIZE);
    tss.ist[IST_MC  - 1] = (uint64_t)(ist_mc  + IST_STACK_SIZE);
    tss.iomap_base = sizeof(tss64_t);

    status = write_tss(&gdt.tss, (uint64_t)&tss);
    if (kstatus_failed(status)) {
        puts("[kernel] ERROR: Failed to write TSS descriptor.\n");
        return status;
    }

    gdt_ptr_t gdt_ptr = {
        .limit = sizeof(gdt) - 1,
        .base = (uint64_t)&gdt
    };

    reload_gdt(&gdt_ptr, GDT_KERNEL_CODE_SELECTOR, GDT_KERNEL_DATA_SELECTOR); // lgdt + reload CS/SS/DS/ES
    load_tss(GDT_TSS_SELECTOR);                                               // ltr

    return KSTATUS_SUCCESS;
}

kstatus_t write_tss(tss_desc_t* tss_desc, uint64_t tss_addr) {
    if (!tss_desc || !tss_addr) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    uint32_t limit = sizeof(tss64_t) - 1;

    tss_desc->limit_low = limit & 0xFFFF;
    tss_desc->flags_limit_high = (limit >> 16) & 0x0F;
    tss_desc->access_byte = 0x89; // Present, DPL=0, Type=9 (Available 64-bit TSS)

    tss_desc->base_low = (uint16_t)(tss_addr & 0xFFFF);
    tss_desc->base_mid = (uint8_t)((tss_addr >> 16) & 0xFF);
    tss_desc->base_high = (uint8_t)((tss_addr >> 24) & 0xFF);
    tss_desc->base_upper = (uint32_t)((tss_addr >> 32) & 0xFFFFFFFF);

    tss_desc->reserved = 0;

    return KSTATUS_SUCCESS;
}
