#ifndef MM_PAGETABLE_H
#define MM_PAGETABLE_H

#include <stdint.h>
#include "mm/page.h"
#include "status.h"

// Four-level tables in three formats: paging for the VMM, EPT for each guest and
// VT-d second-stage for devices. The walk, PS bit and address field are the same,
// and pt_format_t has the rest.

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

// The widest MAXPHYADDR, which a CPU reports in CPUID.80000008H:EAX[7:0].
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

// Bits 2:1, 8:5 and those above MAXPHYADDR are reserved in a PAE-paging PDPTE.
// SDM Vol. 3A, "PDPTE Registers"
#define PAE_PDPTE_RESERVED_MASK 0x1E6ull

// Bits 51:12, the address of a table or a 4 KiB page.
#define PTE_ADDR_MASK (((1ull << PT_MAX_PHYS_BITS) - 1) & ~PAGE_MASK)

// The flags pagetable_map() accepts in a paging tree.
#define PTE_MAP_FLAGS (PTE_WRITE | PTE_PWT | PTE_PCD | PTE_NOEXEC)

// EPT has no P bit: an entry is present when any of bits 2:0 is set. A table
// entry holds only the address and these bits.
// SDM Vol. 3C, "EPT Translation Mechanism"
#define EPTE_READ  (1ull << 0)
#define EPTE_WRITE (1ull << 1)
#define EPTE_EXEC  (1ull << 2) // instruction fetches
#define EPTE_RWX   (EPTE_READ | EPTE_WRITE | EPTE_EXEC)

// A leaf's memory type, in the MTRR encodings. Callers must avoid write without
// read and types 2, 3 and 7, which are misconfigurations. SDM Vol. 3C, "Memory
// Type Used for Translated Guest-Physical Addresses", "EPT Misconfigurations"
#define EPTE_MEM_TYPE_SHIFT 3
#define EPTE_MEM_TYPE_MASK  (7ull << EPTE_MEM_TYPE_SHIFT)
#define EPTE_IGNORE_PAT     (1ull << 6)

// A VT-d second-stage entry is present when R or W is set. X, bit 2, is for execute
// requests, which need a PASID. Units without snoop control reserve SNP.
// VT-d 4.0, "Second-Stage Translation" and "Second-Stage Paging Entries"
#define SSPTE_READ  (1ull << 0)
#define SSPTE_WRITE (1ull << 1)
#define SSPTE_RW    (SSPTE_READ | SSPTE_WRITE)

typedef struct {
    uint64_t present;   // an entry is present when (entry & present) != 0
    uint64_t table;     // bits besides the address in an entry that points at a table
    uint64_t leaf;      // bits every leaf gets besides the address, the caller's flags and PS
    uint64_t map_flags; // the flags pagetable_map() accepts
} pt_format_t;

// Table entries set R/W so the leaf alone decides whether a write is allowed.
// SDM Vol. 3A, "Determination of Access Rights"
extern const pt_format_t pt_format_paging;

// Table entries allow R, W and X so the leaf alone decides. A leaf gets only
// what the caller passes.
extern const pt_format_t pt_format_ept;

// As EPT, with only R and W.
extern const pt_format_t pt_format_vtd;

static inline uint64_t pt_page_size(int level) {
    return 1ull << (PAGE_SHIFT + PT_INDEX_BITS * (PT_LEVEL_PT - level));
}

// The PML4 index is bits 47:39 of the address, and the page table's bits 20:12.
static inline uint64_t pt_index(uint64_t virt, int level) {
    return (virt >> (PAGE_SHIFT + PT_INDEX_BITS * (PT_LEVEL_PT - level))) & PT_INDEX_MASK;
}

// Hands out one page for a table. The tree zeroes it.
typedef kstatus_t (*pt_alloc_fn)(uint64_t *phys_out);

typedef void *(*pt_virt_fn)(uint64_t table_phys);

typedef struct {
    uint64_t           root_phys;     // physical address of the PML4, for CR3, the EPTP or a context entry
    void              *root;          // virtual address of the PML4
    const pt_format_t *format;        // one of the three above
    uint64_t           max_page_size; // largest page a leaf may map: PAGE_SIZE_1G, PAGE_SIZE_2M or PAGE_SIZE
    pt_alloc_fn        alloc;
    pt_virt_fn         to_virt;
} pagetable_t;

kstatus_t pagetable_new(pagetable_t *pt, const pt_format_t *format, pt_alloc_fn alloc, pt_virt_fn to_virt,
                        uint64_t max_page_size);

// Uses the largest pages that fit. flags are bits of the format's map_flags, and
// must make an EPT or VT-d leaf present. virt is guest-physical in EPT, and the
// address a device puts on the bus in VT-d.
kstatus_t pagetable_map(pagetable_t *pt, uint64_t virt, uint64_t base_phys, uint64_t size, uint64_t flags);
kstatus_t pagetable_unmap(pagetable_t *pt, uint64_t virt, uint64_t size);

kstatus_t pagetable_translate(const pagetable_t *pt, uint64_t virt, uint64_t *phys_out, uint64_t *size_out);

#endif // MM_PAGETABLE_H
