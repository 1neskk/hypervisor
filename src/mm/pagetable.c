#include "mm/pagetable.h"
#include "mem.h"

const pt_format_t pt_format_paging = {
    .present = PTE_PRESENT,
    .table = PTE_PRESENT | PTE_WRITE,
    .leaf = PTE_PRESENT,
    .map_flags = PTE_MAP_FLAGS,
};

const pt_format_t pt_format_ept = {
    .present = EPTE_RWX,
    .table = EPTE_RWX,
    .leaf = 0,
    .map_flags = EPTE_RWX | EPTE_MEM_TYPE_MASK | EPTE_IGNORE_PAT,
};

// Bits 63:47 all equal: all zeros in the low half, all ones in the high half.
static bool canonical(uint64_t addr) {
    uint64_t high = addr >> (PT_LINEAR_BITS - 1);
    return high == 0 || high == UINT64_MAX >> (PT_LINEAR_BITS - 1);
}

// Whole pages that do not wrap around and stay inside one canonical half.
static bool valid_virt_range(uint64_t virt, uint64_t size) {
    if (size == 0 || ((virt | size) & PAGE_MASK)) {
        return false;
    }
    uint64_t last = virt + size - 1;
    return last > virt && canonical(virt) && canonical(last)
           && (virt >> (PT_LINEAR_BITS - 1)) == (last >> (PT_LINEAR_BITS - 1));
}

static bool valid_phys_range(uint64_t phys, uint64_t size) {
    uint64_t last = phys + size - 1;
    return !(phys & PAGE_MASK) && last >= phys && (last >> PT_MAX_PHYS_BITS) == 0;
}

// An entry that maps a page rather than pointing at a table: every PTE, and a
// PDPTE or PDE with PS set. PS is reserved in a PML4E, and bit 7 of a PTE is
// its PAT bit (ignored in EPT), so neither of those reads as PS. This holds for
// both formats.
static bool is_leaf(uint64_t entry, int level) {
    return level == PT_LEVEL_PT || (level != PT_LEVEL_PML4 && (entry & PTE_HUGE));
}

static uint64_t entry_bytes_left(uint64_t virt, int level) {
    uint64_t span = pt_page_size(level);
    return span - (virt & (span - 1));
}

static int best_level(const pagetable_t *pt, uint64_t virt, uint64_t phys, uint64_t remaining) {
    for (int level = PT_LEVEL_PDPT; level < PT_LEVEL_PT; level++) {
        uint64_t page_size = pt_page_size(level);
        if (page_size <= pt->max_page_size && page_size <= remaining && !((virt | phys) & (page_size - 1))) {
            return level;
        }
    }
    return PT_LEVEL_PT;
}

static kstatus_t new_table(pt_alloc_fn alloc, pt_virt_fn to_virt, uint64_t *table_phys_out, void **table_out) {
    uint64_t table_phys;
    kstatus_t status = alloc(&table_phys);
    if (kstatus_failed(status)) {
        return status;
    }
    if (!table_phys || !valid_phys_range(table_phys, PAGE_SIZE)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    void *table = to_virt(table_phys);
    if (!table) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    memset(table, 0, PAGE_SIZE);

    *table_phys_out = table_phys;
    *table_out = table;
    return KSTATUS_SUCCESS;
}

static kstatus_t walk(const pagetable_t *pt, uint64_t virt, uint64_t **entry_out, int *level_out) {
    uint64_t *table = (uint64_t *)pt->root;

    for (int level = PT_LEVEL_PML4;; level++) {
        uint64_t *entry = &table[pt_index(virt, level)];
        if (!(*entry & pt->format->present) || is_leaf(*entry, level)) {
            *entry_out = entry;
            *level_out = level;
            return KSTATUS_SUCCESS;
        }

        table = (uint64_t *)pt->to_virt(*entry & PTE_ADDR_MASK);
        if (!table) {
            return KSTATUS_INVALID_ARGUMENT;
        }
    }
}

static kstatus_t descend(pagetable_t *pt, uint64_t virt, int level, uint64_t **entry_out, int *level_out) {
    uint64_t *table = (uint64_t *)pt->root;

    for (int current = PT_LEVEL_PML4;; current++) {
        uint64_t *entry = &table[pt_index(virt, current)];

        if (!(*entry & pt->format->present)) {
            if (current >= level) {
                *entry_out = entry;
                *level_out = current;
                return KSTATUS_SUCCESS;
            }

            uint64_t table_phys;
            void *next;
            kstatus_t status = new_table(pt->alloc, pt->to_virt, &table_phys, &next);
            if (kstatus_failed(status)) {
                return status;
            }
            // Access rights combine along the walk, in paging and in EPT alike:
            // an access needs its right in every entry on the way. The format's
            // table bits allow everything and leave the decision to the leaf.
            *entry = table_phys | pt->format->table;
        } else if (is_leaf(*entry, current)) {
            return KSTATUS_ALREADY_EXISTS; // the caller checked the range first
        }

        table = (uint64_t *)pt->to_virt(*entry & PTE_ADDR_MASK);
        if (!table) {
            return KSTATUS_INVALID_ARGUMENT;
        }
    }
}

static kstatus_t check_unmapped(const pagetable_t *pt, uint64_t virt, uint64_t size) {
    for (uint64_t offset = 0; offset < size;) {
        uint64_t *entry;
        int level;
        kstatus_t status = walk(pt, virt + offset, &entry, &level);
        if (kstatus_failed(status)) {
            return status;
        }
        if (*entry & pt->format->present) {
            return KSTATUS_ALREADY_EXISTS; // a walk only stops at a present entry if it maps a page
        }
        offset += entry_bytes_left(virt + offset, level);
    }
    return KSTATUS_SUCCESS;
}

static kstatus_t check_mapped(const pagetable_t *pt, uint64_t virt, uint64_t size) {
    uint64_t last = virt + size - 1;

    for (uint64_t offset = 0; offset < size;) {
        uint64_t *entry;
        int level;
        kstatus_t status = walk(pt, virt + offset, &entry, &level);
        if (kstatus_failed(status)) {
            return status;
        }
        if (!(*entry & pt->format->present)) {
            return KSTATUS_NOT_FOUND;
        }

        uint64_t page_size = pt_page_size(level);
        uint64_t page_start = (virt + offset) & ~(page_size - 1);
        if (page_start < virt || page_start + (page_size - 1) > last) {
            return KSTATUS_NOT_IMPLEMENTED; // a large page sticks out of the range
        }
        offset += entry_bytes_left(virt + offset, level);
    }
    return KSTATUS_SUCCESS;
}

static void clear_range(pagetable_t *pt, uint64_t virt, uint64_t size) {
    for (uint64_t offset = 0; offset < size;) {
        uint64_t *entry;
        int level;
        if (kstatus_failed(walk(pt, virt + offset, &entry, &level))) {
            return;
        }
        if (*entry & pt->format->present) {
            *entry = 0;
        }
        offset += entry_bytes_left(virt + offset, level);
    }
}

kstatus_t pagetable_new(pagetable_t *pt, const pt_format_t *format, pt_alloc_fn alloc, pt_virt_fn to_virt,
                        uint64_t max_page_size) {
    if (!pt || !format || !alloc || !to_virt
        || (max_page_size != PAGE_SIZE && max_page_size != PAGE_SIZE_2M && max_page_size != PAGE_SIZE_1G)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    uint64_t root_phys;
    void *root;
    kstatus_t status = new_table(alloc, to_virt, &root_phys, &root);
    if (kstatus_failed(status)) {
        return status;
    }

    pt->root_phys = root_phys;
    pt->root = root;
    pt->format = format;
    pt->max_page_size = max_page_size;
    pt->alloc = alloc;
    pt->to_virt = to_virt;
    return KSTATUS_SUCCESS;
}

kstatus_t pagetable_map(pagetable_t *pt, uint64_t virt, uint64_t base_phys, uint64_t size, uint64_t flags) {
    if (!pt || !pt->root || (flags & ~pt->format->map_flags) || !((pt->format->leaf | flags) & pt->format->present)
        || !valid_virt_range(virt, size) || !valid_phys_range(base_phys, size)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    // Look before writing anything, so that a conflict halfway through the
    // range leaves no half-made mapping behind.
    kstatus_t status = check_unmapped(pt, virt, size);
    if (kstatus_failed(status)) {
        return status;
    }

    for (uint64_t offset = 0; offset < size;) {
        int level = best_level(pt, virt + offset, base_phys + offset, size - offset);

        uint64_t *entry;
        status = descend(pt, virt + offset, level, &entry, &level);
        if (kstatus_failed(status)) {
            // A table could not be allocated. Everything before `offset` was
            // mapped by this call, so taking it back leaves the tree as the
            // caller had it.
            clear_range(pt, virt, offset);
            return status;
        }

        *entry = (base_phys + offset) | flags | pt->format->leaf | (level == PT_LEVEL_PT ? 0 : PTE_HUGE);
        offset += pt_page_size(level);
    }

    return KSTATUS_SUCCESS;
}

kstatus_t pagetable_unmap(pagetable_t *pt, uint64_t virt, uint64_t size) {
    if (!pt || !pt->root || !valid_virt_range(virt, size)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    kstatus_t status = check_mapped(pt, virt, size);
    if (kstatus_failed(status)) {
        return status;
    }

    clear_range(pt, virt, size);
    return KSTATUS_SUCCESS;
}

kstatus_t pagetable_translate(const pagetable_t *pt, uint64_t virt, uint64_t *phys_out, uint64_t *size_out) {
    if (!pt || !pt->root || !phys_out || !size_out || !canonical(virt)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    uint64_t *entry;
    int level;
    kstatus_t status = walk(pt, virt, &entry, &level);
    if (kstatus_failed(status)) {
        return status;
    }
    if (!(*entry & pt->format->present)) {
        return KSTATUS_NOT_FOUND;
    }

    // The entry holds the start of the page, and the caller asked for a byte
    // inside it. A large page's address starts above its PAT bit (bit 12, a
    // reserved bit in EPT), so the low bits of the field are masked off, not
    // read as address.
    uint64_t page_size = pt_page_size(level);
    *phys_out = (*entry & PTE_ADDR_MASK & ~(page_size - 1)) | (virt & (page_size - 1));
    *size_out = page_size;
    return KSTATUS_SUCCESS;
}
