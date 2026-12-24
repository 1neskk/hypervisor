#include "vmx/ept.h"
#include "mm/page.h"
#include "vmx/vmcs.h"

// The end of the lower canonical half. The tree checks guest-physical addresses
// as it checks linear ones, so it maps nothing at or above this.
#define EPT_LIMIT_MAX (1ull << (PT_LINEAR_BITS - 1))

// The EPT memory-type encodings are the MTRR ones.
static kstatus_t map_run(pagetable_t *ept, uint64_t start, uint64_t end, uint8_t type) {
    if (start == end) {
        return KSTATUS_SUCCESS;
    }
    uint64_t flags = EPTE_RWX | ((uint64_t)type << EPTE_MEM_TYPE_SHIFT);
    return pagetable_map(ept, start, start, end - start, flags);
}

kstatus_t ept_map_identity(pagetable_t *ept, const mtrr_state_t *mtrr, uint64_t limit, const phys_holes_t *holes) {
    if (!ept || ept->format != &pt_format_ept || !mtrr || !holes || limit == 0 || (limit & PAGE_MASK)
        || limit > EPT_LIMIT_MAX || limit > (1ull << mtrr->phys_bits)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    // The memory type only changes at an edge of an MTRR range or a hole. Joining
    // neighbors of one type lets pagetable_map() pick the largest pages.
    uint64_t run_start = 0, run_end = 0;
    uint8_t run_type = 0;
    for (uint64_t at = 0; at < limit;) {
        uint64_t end = mtrr_next_edge(mtrr, at);
        uint64_t hole_edge = phys_holes_next_edge(holes, at);
        end = end < hole_edge ? end : hole_edge;
        end = end < limit ? end : limit;

        bool mapped = !phys_holes_contain(holes, at);
        uint8_t type = mtrr_type(mtrr, at);
        if (!mapped || at != run_end || type != run_type) {
            kstatus_t status = map_run(ept, run_start, run_end, run_type);
            if (kstatus_failed(status)) {
                return status;
            }
            run_start = run_end = at;
            run_type = type;
        }
        if (mapped) {
            run_end = end;
        }
        at = end;
    }
    return map_run(ept, run_start, run_end, run_type);
}

// A trapped leaf keeps its address and memory type and loses R, W and X, which makes
// it not present. SDM Vol. 3C, "EPT Translation Mechanism"
#define TRAPPED_OR_LEAF(entry) (((entry) & (PTE_ADDR_MASK | EPTE_MEM_TYPE_MASK)) != 0)

// Replaces a large leaf with a table that maps the same, in one write.
static kstatus_t split_leaf(pagetable_t *ept, uint64_t *entry, int level) {
    uint64_t table_phys;
    kstatus_t status = ept->alloc(&table_phys);
    if (kstatus_failed(status)) {
        return status;
    }
    uint64_t *table = ept->to_virt(table_phys);
    uint64_t piece = *entry;
    if (level + 1 == PT_LEVEL_PT) {
        piece &= ~(uint64_t)PTE_HUGE;
    }
    for (uint64_t i = 0; i < PT_ENTRIES; i++) {
        table[i] = piece + i * pt_page_size(level + 1);
    }
    __atomic_store_n(entry, table_phys | ept->format->table, __ATOMIC_RELEASE);
    return KSTATUS_SUCCESS;
}

kstatus_t ept_set_trapped(pagetable_t *ept, uint64_t page_phys, bool trapped) {
    uint64_t *table = ept->root;
    for (int level = PT_LEVEL_PML4; level < PT_LEVEL_PT; level++) {
        uint64_t *entry = &table[pt_index(page_phys, level)];
        if (!(*entry & ept->format->present)) {
            return KSTATUS_NOT_FOUND;
        }
        if (*entry & PTE_HUGE) {
            if (!trapped) {
                return KSTATUS_SUCCESS; // never split, so never trapped
            }
            kstatus_t status = split_leaf(ept, entry, level);
            if (kstatus_failed(status)) {
                return status;
            }
        }
        table = ept->to_virt(*entry & PTE_ADDR_MASK);
    }
    uint64_t *leaf = &table[pt_index(page_phys, PT_LEVEL_PT)];
    if (!TRAPPED_OR_LEAF(*leaf)) {
        return KSTATUS_NOT_FOUND;
    }
    __atomic_store_n(leaf, trapped ? *leaf & ~EPTE_RWX : *leaf | EPTE_RWX, __ATOMIC_RELEASE);
    return KSTATUS_SUCCESS;
}

bool ept_is_ram(const pagetable_t *ept, uint64_t page_phys) {
    const uint64_t *table = ept->root;
    for (int level = PT_LEVEL_PML4;; level++) {
        uint64_t entry = table[pt_index(page_phys, level)];
        if (!(entry & ept->format->present)) {
            return false;
        }
        if (level == PT_LEVEL_PT || (entry & PTE_HUGE)) {
            return (entry & EPTE_MEM_TYPE_MASK) >> EPTE_MEM_TYPE_SHIFT == MTRR_TYPE_WB;
        }
        table = ept->to_virt(entry & PTE_ADDR_MASK);
    }
}

uint64_t ept_pointer(const pagetable_t *ept) {
    return ept->root_phys | VMX_EPTP_MEM_TYPE_WB | ((uint64_t)(PT_LEVELS - 1) << VMX_EPTP_WALK_LENGTH_SHIFT);
}
