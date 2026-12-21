#ifndef MM_PAGETABLE_H
#define MM_PAGETABLE_H

#include <stdint.h>
#include "mm/page.h"
#include "status.h"

// 4-level x86-64 page tables, in two entry formats: IA-32e paging for the
// VMM's own tables, and EPT for each guest's. Both walk the same four levels
// with the same 9-bit indices, put PS in bit 7 of a PDPTE or PDE, and keep the
// address in bits 51:12. They differ in which bits make an entry present and
// which bits a table entry and a leaf carry, which pt_format_t describes.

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
#define PTE_HUGE     (1ull << 7)  // PS in a PDPTE (1 GiB page) or a PDE (2 MiB page), EPT too; in a PTE, bit 7 is PAT
#define PTE_GLOBAL   (1ull << 8)  // G: with CR4.PGE = 1, the TLB keeps the translation across CR3 loads (leaves only)
#define PTE_NOEXEC   (1ull << 63) // XD: no instruction fetch from the page; a reserved bit unless IA32_EFER.NXE = 1
#define PTE_PAT_LARGE (1ull << 12) // PAT in a PDPTE or PDE that maps a page, below the page's address

// A PAE-paging PDPTE: bits 2:1 and 8:5 are reserved, and so are the address
// bits above MAXPHYADDR. SDM Vol. 3A, "PDPTE Registers".
#define PAE_PDPTE_RESERVED_MASK 0x1E6ull

// Address field of an entry that points at a table or maps a 4 KiB page:
// bits 51:12, as wide as MAXPHYADDR can get.
#define PTE_ADDR_MASK (((1ull << PT_MAX_PHYS_BITS) - 1) & ~PAGE_MASK)

// Everything a caller may pass to pagetable_map() as flags in a paging tree.
#define PTE_MAP_FLAGS (PTE_WRITE | PTE_PWT | PTE_PCD | PTE_NOEXEC)

// EPT entries. SDM Vol. 3C, "EPT Translation Mechanism". There is no P bit: an
// entry is present when any of bits 2:0 is set (bit 10 also counts under
// mode-based execute control, which the VMM leaves off). An access needs its
// right in every entry of the walk, as R/W does in paging. A table entry holds
// only the address and these three bits; bits 7:3 are reserved in it.
#define EPTE_READ  (1ull << 0)
#define EPTE_WRITE (1ull << 1)
#define EPTE_EXEC  (1ull << 2) // instruction fetches
#define EPTE_RWX   (EPTE_READ | EPTE_WRITE | EPTE_EXEC)

// A leaf's memory type, with the encodings the MTRRs use, and whether the
// guest's PAT still combines with it. SDM Vol. 3C, "Memory Type Used for
// Translated Guest-Physical Addresses". Write without read, or memory type 2,
// 3 or 7, is an EPT misconfiguration (SDM Vol. 3C, "EPT Misconfigurations"):
// pagetable_map() leaves that check to its callers.
#define EPTE_MEM_TYPE_SHIFT 3
#define EPTE_MEM_TYPE_MASK  (7ull << EPTE_MEM_TYPE_SHIFT)
#define EPTE_IGNORE_PAT     (1ull << 6)

// The entry format of one tree.
typedef struct {
    uint64_t present;   // an entry is present when (entry & present) != 0
    uint64_t table;     // bits besides the address in an entry that points at a table
    uint64_t leaf;      // bits every leaf gets besides the address, the caller's flags and PS
    uint64_t map_flags; // the flags pagetable_map() accepts
} pt_format_t;

// Paging: P makes an entry present. Table entries set R/W so the leaf alone
// decides whether a write is allowed (with CR0.WP = 1 a write needs R/W in
// every entry of the walk, SDM Vol. 3A, "Determination of Access Rights").
extern const pt_format_t pt_format_paging;

// EPT: R, W or X makes an entry present. Table entries allow all three, so the
// leaf alone decides; a leaf gets only what the caller passes.
extern const pt_format_t pt_format_ept;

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
    uint64_t           root_phys;     // physical address of the PML4, for CR3 or the EPTP
    void              *root;          // virtual address of the PML4
    const pt_format_t *format;        // pt_format_paging or pt_format_ept
    uint64_t           max_page_size; // largest page a leaf may map: PAGE_SIZE_1G, PAGE_SIZE_2M or PAGE_SIZE
    pt_alloc_fn        alloc;
    pt_virt_fn         to_virt;
} pagetable_t;

// Takes one page from `alloc` for an empty PML4 whose entries use `format`.
kstatus_t pagetable_new(pagetable_t *pt, const pt_format_t *format, pt_alloc_fn alloc, pt_virt_fn to_virt,
                        uint64_t max_page_size);

// Maps [virt, virt + size) to [base_phys, base_phys + size) with the largest
// pages that fit. `flags` are bits of the format's map_flags, and the leaves
// they make must be present: an EPT leaf with none of R, W and X would read as
// unmapped. In an EPT tree, virt is a guest-physical address.
kstatus_t pagetable_map(pagetable_t *pt, uint64_t virt, uint64_t base_phys, uint64_t size, uint64_t flags);
kstatus_t pagetable_unmap(pagetable_t *pt, uint64_t virt, uint64_t size);

// Resolves one virtual address.
kstatus_t pagetable_translate(const pagetable_t *pt, uint64_t virt, uint64_t *phys_out, uint64_t *size_out);

#endif // MM_PAGETABLE_H
