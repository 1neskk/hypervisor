#ifndef MM_PAGETABLE_H
#define MM_PAGETABLE_H

#include <stdint.h>
#include "mm/page.h"
#include "status.h"

// 4-level x86-64 page tables: the VMM's own paging tables today, and the
// shape every guest's EPT will have in M3.

// SDM Vol. 3A, "Linear-Address Translation with 4-Level Paging and 5-Level Paging".
#define PT_LEVELS     4
#define PT_LEVEL_PML4 0 // an entry covers 512 GiB and always points at a table
#define PT_LEVEL_PDPT 1 // an entry covers 1 GiB: a table, or a 1 GiB page if PS is set
#define PT_LEVEL_PD   2 // an entry covers 2 MiB: a table, or a 2 MiB page if PS is set
#define PT_LEVEL_PT   3 // an entry maps one 4 KiB page
#define PT_INDEX_BITS 9
#define PT_ENTRIES    (1u << PT_INDEX_BITS) // 512 entries fill one 4 KiB table
#define PT_INDEX_MASK (PT_ENTRIES - 1)
#define PT_LINEAR_BITS 48

// MAXPHYADDR, the physical-address width a CPU reports in
// CPUID.80000008H:EAX[7:0], is at most 52 bits.
#define PT_MAX_PHYS_BITS 52

#define PTE_PRESENT  (1ull << 0)  // P: the entry maps a page or points at a table
#define PTE_WRITE    (1ull << 1)  // R/W: writes allowed, if every entry on the walk allows them
#define PTE_USER     (1ull << 2)  // U/S: CPL 3 may access the page, if every entry on the walk sets it
#define PTE_PWT      (1ull << 3)  // page-level write-through: with PCD and PAT, picks a PAT memory type
#define PTE_PCD      (1ull << 4)  // page-level cache disable: with PWT and PAT, picks a PAT memory type
#define PTE_ACCESSED (1ull << 5)  // A: set by the CPU the first time it uses the entry
#define PTE_DIRTY    (1ull << 6)  // D: set by the CPU on a write to the page (leaves only)
#define PTE_HUGE     (1ull << 7)  // PS in a PDPTE (1 GiB page) or a PDE (2 MiB page); in a PTE, bit 7 is PAT
#define PTE_GLOBAL   (1ull << 8)  // G: with CR4.PGE = 1, the TLB keeps the translation across CR3 loads (leaves only)
#define PTE_NOEXEC   (1ull << 63) // XD: no instruction fetch from the page; a reserved bit unless IA32_EFER.NXE = 1
#define PTE_PAT_LARGE (1ull << 12) // PAT in a PDPTE or PDE that maps a page, below the page's address

// Address field of an entry that points at a table or maps a 4 KiB page:
// bits 51:12, as wide as MAXPHYADDR can get.
#define PTE_ADDR_MASK (((1ull << PT_MAX_PHYS_BITS) - 1) & ~PAGE_MASK)

// Everything a caller may pass to pagetable_map() as flags.
#define PTE_MAP_FLAGS (PTE_WRITE | PTE_PWT | PTE_PCD | PTE_NOEXEC)

static inline uint64_t pt_page_size(int level) {
    return 1ull << (PAGE_SHIFT + PT_INDEX_BITS * (PT_LEVEL_PT - level));
}

// Index of `virt` in the table at `level`: the PML4 reads bits 47:39 of the
// address, the page table bits 20:12.
static inline uint64_t pt_index(uint64_t virt, int level) {
    return (virt >> (PAGE_SHIFT + PT_INDEX_BITS * (PT_LEVEL_PT - level))) & PT_INDEX_MASK;
}

// Hands out one page for a table and returns its physical address. The tree
// zeroes the page itself.
typedef kstatus_t (*pt_alloc_fn)(uint64_t *phys_out);

// Virtual address of a table page.
typedef void *(*pt_virt_fn)(uint64_t table_phys);

typedef struct {
    uint64_t    root_phys;     // physical address of the PML4, for CR3
    void       *root;          // virtual address of the PML4
    uint64_t    max_page_size; // largest page a leaf may map: PAGE_SIZE_1G, PAGE_SIZE_2M or PAGE_SIZE
    pt_alloc_fn alloc;
    pt_virt_fn  to_virt;
} pagetable_t;

// Takes one page from `alloc` for an empty PML4.
kstatus_t pagetable_new(pagetable_t *pt, pt_alloc_fn alloc, pt_virt_fn to_virt, uint64_t max_page_size);

kstatus_t pagetable_map(pagetable_t *pt, uint64_t virt, uint64_t base_phys, uint64_t size, uint64_t flags);
kstatus_t pagetable_unmap(pagetable_t *pt, uint64_t virt, uint64_t size);

// Resolves one virtual address.
kstatus_t pagetable_translate(const pagetable_t *pt, uint64_t virt, uint64_t *phys_out, uint64_t *size_out);

#endif // MM_PAGETABLE_H
