#include <stdbool.h>
#include "mm/pmm.h"
#include "lib/spinlock.h"
#include "mem.h"
#include "mm/frame_alloc.h"
#include "mm/hhdm.h"
#include "panic.h"
#include "serial.h"

static frame_alloc_t pool;
static spinlock_t pool_lock;

static bool pool_in_map(const boot_info_t *boot_info) {
    const boot_mem_region_t *map = phys_to_virt(boot_info->mem_map);
    uint64_t start = boot_info->vmm_pool_phys;
    uint64_t end = start + boot_info->vmm_pool_size;

    for (uint64_t i = 0; i < boot_info->mem_map_cnt; i++) {
        if (map[i].type == boot_mem_type_vmm_pool && map[i].base <= start
            && end <= map[i].base + map[i].size) {
            return true;
        }
    }
    return false;
}

kstatus_t pmm_init(const boot_info_t *boot_info) {
    uint64_t base = boot_info->vmm_pool_phys;
    uint64_t size = boot_info->vmm_pool_size;

    if (size == 0 || base + size < base || !pool_in_map(boot_info)) {
        puts("[pmm] ERROR: the VMM pool is not inside a vmm_pool region of the memory map\n");
        return KSTATUS_INVALID_ARGUMENT;
    }

    kstatus_t status = frame_alloc_init(&pool, base, size, phys_to_virt(base));
    if (kstatus_failed(status)) {
        puts("[pmm] ERROR: the VMM pool is unaligned or too small\n");
        return status;
    }

    kv("[pmm] pool base        ", base);
    kv("[pmm] pool size        ", size);
    kv("[pmm] bitmap frames    ", pool.bitmap_frames);
    kv("[pmm] free frames      ", pool.free_frames);
    return KSTATUS_SUCCESS;
}

kstatus_t pmm_alloc(uint64_t count, uint64_t align, uint64_t *phys_out) {
    spin_lock(&pool_lock);
    kstatus_t status = frame_alloc(&pool, count, align, phys_out);
    spin_unlock(&pool_lock);
    if (kstatus_failed(status)) {
        return status;
    }

    memset(phys_to_virt(*phys_out), 0, count * PAGE_SIZE);
    return status;
}

void pmm_free(uint64_t phys, uint64_t count) {
    spin_lock(&pool_lock);
    kstatus_t status = frame_free(&pool, phys, count);
    spin_unlock(&pool_lock);
    if (kstatus_failed(status)) {
        kv("[pmm] bad free at      ", phys);
        kv("[pmm] frames           ", count);
        panic("[pmm] freed frames that the pool did not hand out (double free?)");
    }
}

uint64_t pmm_free_frames(void) {
    return pool.free_frames;
}

static kstatus_t self_test_failed(const char *what) {
    puts("[pmm] ERROR: self-test failed: ");
    puts(what);
    puts("\n");
    return KSTATUS_FAILURE;
}

kstatus_t pmm_self_test(void) {
    const uint64_t free_before = pool.free_frames;
    uint64_t first, again, block;

    // Dirty a frame and free it. First fit hands the same one back, which must
    // then read as zeros.
    kstatus_t status = pmm_alloc(1, PAGE_SIZE, &first);
    if (kstatus_failed(status)) {
        return status;
    }
    memset(phys_to_virt(first), 0xA5, PAGE_SIZE);
    pmm_free(first, 1);

    status = pmm_alloc(1, PAGE_SIZE, &again);
    if (kstatus_failed(status)) {
        return status;
    }
    if (again != first) {
        return self_test_failed("a freed frame was not reused first");
    }
    const uint8_t *bytes = phys_to_virt(again);
    for (uint64_t i = 0; i < PAGE_SIZE; i++) {
        if (bytes[i] != 0) {
            return self_test_failed("a reused frame was not zeroed");
        }
    }

    status = pmm_alloc(PAGE_SIZE_2M / PAGE_SIZE, PAGE_SIZE_2M, &block);
    if (kstatus_failed(status)) {
        return status;
    }
    if (block & (PAGE_SIZE_2M - 1)) {
        return self_test_failed("a 2 MiB block is misaligned");
    }
    ((volatile uint8_t *)phys_to_virt(block))[PAGE_SIZE_2M - 1] = 0xA5;

    pmm_free(block, PAGE_SIZE_2M / PAGE_SIZE);
    pmm_free(again, 1);
    if (pool.free_frames != free_before) {
        return self_test_failed("the free count did not come back");
    }

    puts("[pmm] self-test passed\n");
    return KSTATUS_SUCCESS;
}
