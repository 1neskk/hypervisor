#include <stdbool.h>
#include <stddef.h>
#include "kernel.h"
#include "acpi/acpi.h"
#include "arch/clock.h"
#include "arch/cpuid.h"
#include "arch/exception.h"
#include "arch/mmu.h"
#include "arch/percpu.h"
#include "guest/guest1.h"
#include "guest/hpet.h"
#include "guest/ioapic.h"
#include "guest/irq.h"
#include "guest/ports.h"
#include "log/hvlog.h"
#include "mm/device.h"
#include "mm/hhdm.h"
#include "mm/heap.h"
#include "mm/holes.h"
#include "mm/pagetable.h"
#include "mm/pmm.h"
#include "pci/config.h"
#include "pci/filter.h"
#include "vmx/vmm.h"
#include "vtd/vtd.h"
#include "serial.h"

static uint64_t bss_probe[512];

static kstatus_t init_pagetables(boot_info_t *boot_info);
static kstatus_t pagetable_self_test(void);
static kstatus_t init_heap(void);
static kstatus_t collect_holes(const boot_info_t *boot_info, const acpi_platform_t *platform, phys_holes_t *holes);
static kstatus_t init_interrupts(guest_t *guest0, const acpi_platform_t *platform);

static pagetable_t vmm_pt;
static heap_t vmm_heap;

#define VMM_HEAP_SIZE (4ull << 20) // 0x400000

_Static_assert(sizeof(tss64_t)                  == 104, "TSS size");
_Static_assert(sizeof(tss_desc_t)               == 16, "TSS descriptor size");
_Static_assert(offsetof(tss64_t, ist)           == 0x24, "IST1 offset in TSS");
_Static_assert(offsetof(tss64_t, iomap_base)    == 0x66, "I/O map base offset in TSS");
_Static_assert(offsetof(gdt_t, seg[1])          == GDT_KERNEL_CODE_SELECTOR, "code selector");
_Static_assert(offsetof(gdt_t, seg[2])          == GDT_KERNEL_DATA_SELECTOR, "data selector");
_Static_assert(offsetof(gdt_t, tss)             == GDT_TSS_SELECTOR, "TSS selector");
_Static_assert(VMM_HEAP_SIZE % PAGE_SIZE_2M == 0, "VMM heap size must be page-aligned");

kstatus_t kernel_init(boot_info_t *boot_info, uint64_t rsp, uint64_t cr3) {
    if (boot_info->magic != BOOT_INFO_MAGIC || boot_info->version != BOOT_INFO_VERSION
        || boot_info->size != sizeof(boot_info_t)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    kstatus_t status = hhdm_init(boot_info->hhdm_offset);
    if (kstatus_failed(status)) {
        return status;
    }

    // Not fatal: without the ring, output still goes to serial.
    if (boot_info->log_phys
        && kstatus_failed(hvlog_attach(phys_to_virt(boot_info->log_phys), boot_info->log_size))) {
        puts("[kernel] WARNING: boot_info names a log ring, but it is not valid.\n");
    }
    uint64_t ring_phys = hvlog_attached() ? boot_info->log_phys : 0;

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
    kv("[kernel] log ring     ", ring_phys);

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

    if (!check_long_mode()) {
        puts("[kernel] ERROR: Long mode not enabled.\n");
        return KSTATUS_FAILURE;
    }
    else {
        puts("[kernel] Long mode enabled.\n");
    }

    status = percpu_init_boot();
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

    status = init_pagetables(boot_info);
    if (kstatus_failed(status)) {
        return status;
    }

    status = init_heap();
    if (kstatus_failed(status)) {
        return status;
    }

    status = acpi_init(boot_info->rsdp, &vmm_heap);
    if (kstatus_failed(status)) {
        return status;
    }

    status = percpu_init(acpi_platform(), &vmm_heap);
    if (kstatus_failed(status)) {
        return status;
    }

    status = pci_config_init(acpi_platform());
    if (kstatus_failed(status)) {
        return status;
    }

    phys_holes_t holes = {0};
    status = collect_holes(boot_info, acpi_platform(), &holes);
    if (kstatus_failed(status)) {
        return status;
    }

    status = vtd_init(acpi_platform(), &holes, ring_phys, boot_info->log_size);
    if (kstatus_failed(status)) {
        return status;
    }
    acpi_hide_tables();

    status = clock_init(&acpi_platform()->fadt);
    if (kstatus_failed(status)) {
        return status;
    }

    status = vmm_init(&holes, boot_info->apic_access_phys);
    if (kstatus_failed(status)) {
        return status;
    }

    status = init_interrupts(vmm_guest0(), acpi_platform());
    if (kstatus_succeeded(status)) {
        guest1_init(boot_info);
    }
    return status;
}

// The IDT's IST gates need the per-CPU TSS, so percpu comes first. The IDT comes
// before the CR3 switch, because the VMM's tables don't map the firmware's.
kstatus_t kernel_init_ap(void) {
    kstatus_t status = percpu_init_ap();
    if (kstatus_failed(status)) {
        return status;
    }

    exception_load();
    write_cr3(vmm_pt.root_phys);
    return KSTATUS_SUCCESS;
}

// Every device interrupt goes through the VMM from here on. The sources are redone
// right after the units start to block what isn't remapped.
static kstatus_t init_interrupts(guest_t *guest0, const acpi_platform_t *platform) {
    kstatus_t status = irq_init();
    if (kstatus_succeeded(status)) {
        status = ports_init(guest0, &platform->fadt);
    }
    if (kstatus_succeeded(status)) {
        status = vtd_remap_interrupts();
    }
    if (kstatus_succeeded(status)) {
        status = ioapic_init(guest0, platform);
    }
    if (kstatus_succeeded(status)) {
        status = hpet_init(guest0, platform);
    }
    if (kstatus_succeeded(status)) {
        status = pci_filter_init(guest0);
    }
    return status;
}

static bool vmm_block(uint32_t type) {
    return type == boot_mem_type_kernel || type == boot_mem_type_page_table || type == boot_mem_type_boot_data
           || type == boot_mem_type_vmm_pool || type == boot_mem_type_log || type == boot_mem_type_apic_access
           || type == boot_mem_type_guest1_ram || type == boot_mem_type_guest1_image;
}

// Guest 0 owns everything except the blocks hvboot gave the VMM and the VT-d
// registers, which could turn the protection off. It reaches the registers that the
// VMM emulates or filters only through a VM exit.
static kstatus_t collect_holes(const boot_info_t *boot_info, const acpi_platform_t *platform, phys_holes_t *holes) {
    const boot_mem_region_t *map = phys_to_virt(boot_info->mem_map);
    kstatus_t status = KSTATUS_SUCCESS;
    uint64_t base = 0;
    for (uint64_t i = 0; kstatus_succeeded(status) && i < boot_info->mem_map_cnt; i++) {
        if (vmm_block(map[i].type)) {
            base = map[i].base;
            status = phys_holes_add(holes, base, map[i].size);
        }
    }
    for (uint32_t i = 0; kstatus_succeeded(status) && i < platform->dmar.unit_count; i++) {
        base = platform->dmar_units[i].reg_phys;
        status = phys_holes_add(holes, base, platform->dmar_units[i].reg_size);
    }
    for (uint32_t i = 0; kstatus_succeeded(status) && i < platform->madt.ioapic_count; i++) {
        base = platform->ioapics[i].phys;
        status = phys_holes_add(holes, base, PAGE_SIZE);
    }
    if (kstatus_succeeded(status) && platform->hpet_phys) {
        base = platform->hpet_phys;
        status = phys_holes_add(holes, base, PAGE_SIZE);
    }
    if (kstatus_succeeded(status)) {
        base = pci_ecam()->base_phys;
        status = phys_holes_add(holes, base, (pci_ecam()->bus_end + 1ull) << ECAM_BUS_SHIFT);
    }
    if (kstatus_failed(status)) {
        puts("[kernel] ERROR: Can't keep guest 0 out of the VMM range at ");
        puthex(base);
        puts(": ");
        puts(kstatus_str(status));
        puts("\n");
    }
    return status;
}

static kstatus_t vmm_pt_alloc(uint64_t *phys_out) {
    return pmm_alloc(1, PAGE_SIZE, phys_out);
}

static uint64_t vmm_max_page_size(void) {
    if (cpuid(CPUID_LEAF_EXT_MAX, 0).eax >= CPUID_LEAF_EXT_FEATURES
        && (cpuid(CPUID_LEAF_EXT_FEATURES, 0).edx & CPUID_EXT_FEATURES_EDX_PAGE1GB)) {
        return PAGE_SIZE_1G;
    }
    return PAGE_SIZE_2M;
}

static kstatus_t init_pagetables(boot_info_t *boot_info) {
    uint64_t max_page_size = vmm_max_page_size();
    kstatus_t status = pagetable_new(&vmm_pt, &pt_format_paging, vmm_pt_alloc, phys_to_virt, max_page_size);
    if (kstatus_failed(status)) {
        return status;
    }

    uint64_t span;
    status = hhdm_span(phys_to_virt(boot_info->mem_map), boot_info->mem_map_cnt, &boot_info->framebuffer, &span);
    if (kstatus_failed(status)) {
        return status;
    }
    status = pagetable_map(&vmm_pt, hhdm_offset, 0, span, PTE_WRITE);
    if (kstatus_failed(status)) {
        return status;
    }

    status = pagetable_map(&vmm_pt, boot_info->kernel_virt_base, boot_info->kernel_phys_base,
                           boot_info->kernel_size, PTE_WRITE);
    if (kstatus_failed(status)) {
        return status;
    }

    kv("[pt] pml4 phys       ", vmm_pt.root_phys);
    kv("[pt] largest page    ", max_page_size);
    kv("[pt] hhdm span       ", span);

    // The self-test writes through an address only these tables know.
    kv("[pt] loading cr3     ", vmm_pt.root_phys);
    write_cr3(vmm_pt.root_phys);
    hhdm_set_end(span);
    device_map_init(&vmm_pt);
    puts("[pt] page tables installed.\n");

    status = pagetable_self_test();
    if (kstatus_failed(status)) {
        return status;
    }

    return KSTATUS_SUCCESS;
}

// Lower half, which is empty once the loader's identity map is gone.
#define SCRATCH_VIRT 0x0000008000000000ull

// Maps a frame on the live tables, writes through it, and checks that the CPU
// and the page table agree on which frame it is. Then undoes it all.
static kstatus_t pagetable_self_test(void) {
    uint64_t frame_phys;
    kstatus_t status = pmm_alloc(1, PAGE_SIZE, &frame_phys);
    if (kstatus_failed(status)) {
        return status;
    }

    status = pagetable_map(&vmm_pt, SCRATCH_VIRT, frame_phys, PAGE_SIZE, PTE_WRITE);
    if (kstatus_failed(status)) {
        pmm_free(frame_phys, 1);
        return status;
    }

    volatile uint64_t *scratch = (volatile uint64_t *)SCRATCH_VIRT;
    scratch[0] = 0xDEADBEEFCAFEBABEull;
    scratch[1] = 0x0123456789ABCDEFull;

    uint64_t translated_phys, size;
    status = pagetable_translate(&vmm_pt, SCRATCH_VIRT + 8, &translated_phys, &size);
    bool ok = kstatus_succeeded(status) && translated_phys == frame_phys + 8 && size == PAGE_SIZE
              && scratch[0] == 0xDEADBEEFCAFEBABEull && scratch[1] == 0x0123456789ABCDEFull
              && ((volatile uint64_t *)phys_to_virt(frame_phys))[0] == 0xDEADBEEFCAFEBABEull;

    status = pagetable_unmap(&vmm_pt, SCRATCH_VIRT, PAGE_SIZE);
    if (kstatus_failed(status)) {
        puts("[pt] ERROR: Page table self-test could not unmap its page.\n");
        return status; // the frame is still mapped, so it stays out of the pool
    }

    // The accesses above left the translation in the TLB.
    invlpg((const void *)SCRATCH_VIRT);
    pmm_free(frame_phys, 1);

    ok = ok && pagetable_translate(&vmm_pt, SCRATCH_VIRT, &translated_phys, &size) == KSTATUS_NOT_FOUND;
    if (!ok) {
        puts("[pt] ERROR: Page table self-test failed.\n");
        return KSTATUS_FAILURE;
    }

    puts("[pt] page table self-test passed.\n");
    return KSTATUS_SUCCESS;
}

static kstatus_t init_heap(void) {
    uint64_t heap_phys;
    kstatus_t status = pmm_alloc(VMM_HEAP_SIZE / PAGE_SIZE, PAGE_SIZE, &heap_phys);
    if (kstatus_failed(status)) {
        return status;
    }

    status = heap_init(&vmm_heap, phys_to_virt(heap_phys), VMM_HEAP_SIZE);
    if (kstatus_failed(status)) {
        return status;
    }

    kv("[heap] base phys      ", heap_phys);
    kv("[heap] free           ", heap_free_bytes(&vmm_heap));

    void *blocks[8];
    for (int i = 0; i < 8; i++) {
        status = heap_alloc(&vmm_heap, 64 + i * 32, &blocks[i]);
        if (kstatus_failed(status)) {
            return status;
        }
        ((uint8_t *)blocks[i])[0] = (uint8_t)(i + 1);
    }
    for (int i = 0; i < 8; i++) {
        if (((uint8_t *)blocks[i])[0] != (uint8_t)(i + 1)) {
            puts("[heap] ERROR: Heap self-test failed.\n");
            return KSTATUS_FAILURE;
        }
        status = heap_free(&vmm_heap, blocks[i]);
        if (kstatus_failed(status)) {
            return status;
        }
    }

    if (heap_free_bytes(&vmm_heap) != VMM_HEAP_SIZE - HEAP_HEADER_SIZE) {
        puts("[heap] ERROR: Heap did not give everything back.\n");
        return KSTATUS_FAILURE;
    }

    puts("[heap] self-test passed.\n");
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
