#include <stdbool.h>
#include <stddef.h>
#include "kernel.h"
#include "arch/cpuid.h"
#include "arch/exception.h"
#include "arch/idt.h"
#include "arch/mmu.h"
#include "log/hvlog.h"
#include "mm/hhdm.h"
#include "mm/heap.h"
#include "mm/pagetable.h"
#include "mm/pmm.h"
#include "vmx/vmm.h"
#include "serial.h"

static uint64_t bss_probe[512];

static kstatus_t init_pagetables(boot_info_t *boot_info);
static kstatus_t pagetable_self_test(void);
static kstatus_t init_heap(void);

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

// The VMM's own page tables and heap, which stay for the life of the kernel.
static pagetable_t vmm_pt;
static heap_t vmm_heap;

// How much of the VMM pool the heap takes. Page-aligned, and a multiple of the
// frame size so pmm() can hand it out in one piece.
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
    kv("[kernel] log ring     ", hvlog_attached() ? boot_info->log_phys : 0);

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

    status = init_pagetables(boot_info);
    if (kstatus_failed(status)) {
        return status;
    }

    status = init_heap();
    if (kstatus_failed(status)) {
        return status;
    }

    status = vmm_init();
    if (kstatus_failed(status)) {
        return status;
    }

    return KSTATUS_SUCCESS;
}

// One page of the VMM pool for a page table. pmm() zeroes it, and the page is
// reachable through the HHDM before anything maps it.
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
    kstatus_t status = pagetable_new(&vmm_pt, vmm_pt_alloc, phys_to_virt, max_page_size);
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

    // Install the tables before the self-test: the test writes through an
    // address only these tables know, and from here on the kernel runs on them.
    kv("[pt] loading cr3     ", vmm_pt.root_phys);
    write_cr3(vmm_pt.root_phys);
    puts("[pt] page tables installed.\n");

    status = pagetable_self_test();
    if (kstatus_failed(status)) {
        return status;
    }

    return KSTATUS_SUCCESS;
}

// Virtual address of a page nobody else maps, used only by the self-test
// below. It is in the lower half, which holds nothing once the loader's identity
// map is gone.
#define SCRATCH_VIRT 0x0000008000000000ull

// Maps one frame on the live tables, writes through it, and checks that the
// CPU and the page table agree it is the frame pmm() handed out. Then unmaps
// it, gives the frame back, and checks the tree no longer resolves the page.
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

    // The accesses above left the translation in the TLB, needs flushing.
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

    // A few allocations and frees, checking the bookkeeping and that the pages
    // are really usable through the HHDM.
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
