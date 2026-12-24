#include "mm/device.h"
#include "lib/spinlock.h"
#include "mm/hhdm.h"

static pagetable_t *vmm_tables;
static spinlock_t tables_lock;

void device_map_init(pagetable_t *tables) {
    vmm_tables = tables;
}

// Pages past the HHDM's end go at the same offset, so phys_to_virt() holds for them
// too. A new mapping needs no TLB flush. The MTRRs make device memory UC in the HHDM.
// SDM Vol. 3A, "Invalidation of TLBs and Paging-Structure Caches"
void *device_map(uint64_t phys, uint64_t size) {
    if (hhdm_covers(phys, size)) {
        return phys_to_virt(phys);
    }
    if (size == 0 || phys + size < phys || phys + size > 1ull << (PT_LINEAR_BITS - 2)) {
        return nullptr;
    }
    kstatus_t status = KSTATUS_SUCCESS;
    spin_lock(&tables_lock);
    for (uint64_t at = phys & ~PAGE_MASK; at < phys + size && kstatus_succeeded(status); at += PAGE_SIZE) {
        uint64_t virt = (uint64_t)phys_to_virt(at);
        uint64_t mapped_phys, page_size;
        if (kstatus_failed(pagetable_translate(vmm_tables, virt, &mapped_phys, &page_size))) {
            status = pagetable_map(vmm_tables, virt, at, PAGE_SIZE, PTE_WRITE | PTE_PCD | PTE_PWT);
        }
    }
    spin_unlock(&tables_lock);
    return kstatus_succeeded(status) ? phys_to_virt(phys) : nullptr;
}
