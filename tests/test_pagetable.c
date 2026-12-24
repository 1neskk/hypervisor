#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "arch/mtrr.h"
#include "mm/pagetable.h"
#include "test.h"

// Tables live in one malloc'd arena, described as fake physical addresses that
// only to_virt() can reach, as in the kernel.
#define ARENA_BASE 0x100000ull // physical, page aligned
#define ARENA_PAGES 64

typedef struct {
    uint8_t *mem;
    uint64_t next_phys;
    uint64_t handed_out;
    uint64_t limit; // test_alloc() fails once handed_out reaches it
} arena_t;

// The callbacks take no user data, so the test keeps one arena per process.
static arena_t arena;

static void arena_finish(void) {
    free(arena.mem);
    arena.mem = nullptr;
}

static void arena_reset(void) {
    free(arena.mem); // null after arena_finish(), so this is safe once per run
    arena.mem = malloc(ARENA_PAGES * PAGE_SIZE);
    memset(arena.mem, 0xA5, ARENA_PAGES * PAGE_SIZE); // init must not rely on zeroed memory
    arena.next_phys = ARENA_BASE;
    arena.handed_out = 0;
    arena.limit = ARENA_PAGES;
}

static kstatus_t test_alloc(uint64_t *phys_out) {
    if (arena.handed_out >= arena.limit) {
        return KSTATUS_OUT_OF_MEMORY;
    }
    *phys_out = arena.next_phys;
    arena.next_phys += PAGE_SIZE;
    arena.handed_out++;
    return KSTATUS_SUCCESS;
}

static void *test_to_virt(uint64_t phys) {
    if (phys < ARENA_BASE || phys >= ARENA_BASE + ARENA_PAGES * PAGE_SIZE) {
        return nullptr;
    }
    return arena.mem + (phys - ARENA_BASE);
}

static pagetable_t new_tree(const pt_format_t *format, uint64_t max_page_size) {
    pagetable_t pt;
    CHECK_EQ(pagetable_new(&pt, format, test_alloc, test_to_virt, max_page_size), KSTATUS_SUCCESS);
    return pt;
}

static pagetable_t new_table_with(uint64_t max_page_size) {
    return new_tree(&pt_format_paging, max_page_size);
}

// A tree for a CPU with 1 GiB pages, like the kernel's on the target machine.
static pagetable_t new_table(void) {
    return new_table_with(PAGE_SIZE_1G);
}

// Below the 2^52 limit and outside the arena, so a wrong translate() can't pass by
// accident.
#define MAP_PHYS 0x40000000ull

static uint64_t *level_table(const pagetable_t *pt, int level, uint64_t virt) {
    uint64_t *table = (uint64_t *)pt->root;
    for (int current = 0; current < level; current++) {
        CHECK(table[pt_index(virt, current)] & PTE_PRESENT);
        table = (uint64_t *)test_to_virt(table[pt_index(virt, current)] & PTE_ADDR_MASK);
        CHECK(table);
    }
    return table;
}

static void test_new(void) {
    arena_reset();

    pagetable_t pt;
    const pt_format_t *paging = &pt_format_paging;
    CHECK_EQ(pagetable_new(nullptr, paging, test_alloc, test_to_virt, PAGE_SIZE_1G), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_new(&pt, nullptr, test_alloc, test_to_virt, PAGE_SIZE_1G), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_new(&pt, paging, nullptr, test_to_virt, PAGE_SIZE_1G), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_new(&pt, paging, test_alloc, nullptr, PAGE_SIZE_1G), KSTATUS_INVALID_ARGUMENT);

    // The largest page has to be one of the three sizes 4-level paging has.
    CHECK_EQ(pagetable_new(&pt, paging, test_alloc, test_to_virt, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_new(&pt, paging, test_alloc, test_to_virt, PAGE_SIZE_2M + PAGE_SIZE), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_new(&pt, paging, test_alloc, test_to_virt, 2 * PAGE_SIZE_1G), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(arena.handed_out, 0); // refused before taking a page

    CHECK_EQ(pagetable_new(&pt, paging, test_alloc, test_to_virt, PAGE_SIZE_1G), KSTATUS_SUCCESS);
    CHECK_EQ(pt.root_phys, ARENA_BASE);
    CHECK_EQ(pt.root, arena.mem);
    CHECK_EQ(pt.format, paging);
    CHECK_EQ(pt.max_page_size, PAGE_SIZE_1G);

    // The arena hands out dirty memory.
    for (unsigned i = 0; i < PT_ENTRIES; i++) {
        CHECK_EQ(((uint64_t *)pt.root)[i], 0);
    }

    // The leaf is in the PDPT, so only the entries it didn't touch are still zero.
    CHECK_EQ(pagetable_map(&pt, PAGE_SIZE_1G, MAP_PHYS, PAGE_SIZE_1G, 0), KSTATUS_SUCCESS);
    uint64_t *pdpt = (uint64_t *)test_to_virt(((uint64_t *)pt.root)[pt_index(PAGE_SIZE_1G, PT_LEVEL_PML4)]
                                              & PTE_ADDR_MASK);
    CHECK(pdpt);
    CHECK_EQ(pdpt[pt_index(PAGE_SIZE_1G, PT_LEVEL_PDPT)], MAP_PHYS | PTE_PRESENT | PTE_HUGE);
    for (uint64_t i = 0; i < PT_ENTRIES; i++) {
        if (i != pt_index(PAGE_SIZE_1G, PT_LEVEL_PDPT)) {
            CHECK_EQ(pdpt[i], 0);
        }
    }

    arena_finish();
}

static void test_map_4k(void) {
    arena_reset();
    pagetable_t pt = new_table();

    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, PTE_WRITE), KSTATUS_SUCCESS);

    uint64_t *pte = &level_table(&pt, PT_LEVEL_PT, 0x1000)[pt_index(0x1000, PT_LEVEL_PT)];
    CHECK_EQ(*pte, MAP_PHYS | PTE_PRESENT | PTE_WRITE);
    CHECK((*pte & PTE_HUGE) == 0);

    // Intermediate entries are writable so the leaf alone decides.
    for (int level = PT_LEVEL_PML4; level < PT_LEVEL_PT; level++) {
        uint64_t entry = level_table(&pt, level, 0x1000)[pt_index(0x1000, level)];
        CHECK_EQ(entry & (PTE_PRESENT | PTE_WRITE), PTE_PRESENT | PTE_WRITE);
    }

    uint64_t phys, size;
    CHECK_EQ(pagetable_translate(&pt, 0x1000, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS);
    CHECK_EQ(size, PAGE_SIZE);

    arena_finish();
}

static void test_map_large_pages(void) {
    arena_reset();
    pagetable_t pt = new_table();

    CHECK_EQ(pagetable_map(&pt, PAGE_SIZE_1G, MAP_PHYS, PAGE_SIZE_1G, PTE_PCD), KSTATUS_SUCCESS);
    uint64_t *pdpte = &level_table(&pt, PT_LEVEL_PDPT, PAGE_SIZE_1G)[pt_index(PAGE_SIZE_1G, PT_LEVEL_PDPT)];
    CHECK_EQ(*pdpte, MAP_PHYS | PTE_PCD | PTE_PRESENT | PTE_HUGE);
    uint64_t phys, size;
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_1G + 0x1234, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + 0x1234);
    CHECK_EQ(size, PAGE_SIZE_1G);

    // 2 MiB page: the PDE carries PTE_HUGE and no PT is allocated below it.
    CHECK_EQ(pagetable_map(&pt, PAGE_SIZE_2M, MAP_PHYS + PAGE_SIZE_1G, PAGE_SIZE_2M, 0), KSTATUS_SUCCESS);
    uint64_t *pd = &level_table(&pt, PT_LEVEL_PD, PAGE_SIZE_2M)[pt_index(PAGE_SIZE_2M, PT_LEVEL_PD)];
    CHECK_EQ(*pd, (MAP_PHYS + PAGE_SIZE_1G) | PTE_PRESENT | PTE_HUGE);
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_2M + PAGE_SIZE - 1, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + PAGE_SIZE_1G + PAGE_SIZE - 1);
    CHECK_EQ(size, PAGE_SIZE_2M);

    // A range that is not aligned to a big page gets 4 KiB pages instead.
    CHECK_EQ(pagetable_map(&pt, 0x402000, MAP_PHYS + 2 * PAGE_SIZE_1G, 0x1000, 0), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, 0x402800, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + 2 * PAGE_SIZE_1G + 0x800);
    CHECK_EQ(size, PAGE_SIZE);

    CHECK_EQ(pagetable_map(&pt, 0x600000, MAP_PHYS + 3 * PAGE_SIZE_1G, 3 * PAGE_SIZE_2M + PAGE_SIZE, 0),
             KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, 0x600000, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + 3 * PAGE_SIZE_1G);
    CHECK_EQ(size, PAGE_SIZE_2M);

    // The range ends between two 2 MiB boundaries, so its tail is 4 KiB pages.
    CHECK_EQ(pagetable_translate(&pt, 0xC00000, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + 3 * PAGE_SIZE_1G + 3 * PAGE_SIZE_2M);
    CHECK_EQ(size, PAGE_SIZE);

    arena_finish();
}

static void test_map_mixed_sizes(void) {
    arena_reset();
    pagetable_t pt = new_table();

    // 1 GiB + 2 MiB + 4 KiB + 8 KiB: the largest page that fits at each step.
    uint64_t virt = 2 * PAGE_SIZE_1G;
    uint64_t size_1g = PAGE_SIZE_1G + PAGE_SIZE_2M + 3 * PAGE_SIZE;
    CHECK_EQ(pagetable_map(&pt, virt, MAP_PHYS, size_1g, 0), KSTATUS_SUCCESS);

    uint64_t phys, size;
    CHECK_EQ(pagetable_translate(&pt, virt, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS);
    CHECK_EQ(size, PAGE_SIZE_1G);
    CHECK_EQ(pagetable_translate(&pt, virt + PAGE_SIZE_1G, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + PAGE_SIZE_1G);
    CHECK_EQ(size, PAGE_SIZE_2M);
    CHECK_EQ(pagetable_translate(&pt, virt + PAGE_SIZE_1G + PAGE_SIZE_2M + 2 * PAGE_SIZE, &phys, &size),
             KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + PAGE_SIZE_1G + PAGE_SIZE_2M + 2 * PAGE_SIZE);
    CHECK_EQ(size, PAGE_SIZE);

    // Mapping the same range twice is a bug in the caller, not a silent redo.
    CHECK_EQ(pagetable_map(&pt, virt, MAP_PHYS, PAGE_SIZE, 0), KSTATUS_ALREADY_EXISTS);

    arena_finish();
}

// PS in a PDPTE is reserved on a CPU without 1 GiB pages, so a 1 GiB range lands
// as 2 MiB pages under a page directory.
static void test_max_page_size(void) {
    arena_reset();
    pagetable_t pt = new_table_with(PAGE_SIZE_2M);

    CHECK_EQ(pagetable_map(&pt, PAGE_SIZE_1G, MAP_PHYS, PAGE_SIZE_1G, 0), KSTATUS_SUCCESS);
    uint64_t pdpte = level_table(&pt, PT_LEVEL_PDPT, PAGE_SIZE_1G)[pt_index(PAGE_SIZE_1G, PT_LEVEL_PDPT)];
    CHECK_EQ(pdpte & (PTE_PRESENT | PTE_HUGE), PTE_PRESENT);

    uint64_t phys, size;
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_1G + 0x1234, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + 0x1234);
    CHECK_EQ(size, PAGE_SIZE_2M);
    CHECK_EQ(pagetable_translate(&pt, 2 * PAGE_SIZE_1G - 1, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + PAGE_SIZE_1G - 1);
    CHECK_EQ(size, PAGE_SIZE_2M);
    CHECK_EQ(arena.handed_out, 3); // PML4, PDPT and one page directory, no page table

    arena_finish();

    // A tree limited to 4 KiB pages uses nothing else, even where 2 MiB fit.
    arena_reset();
    pt = new_table_with(PAGE_SIZE);

    CHECK_EQ(pagetable_map(&pt, PAGE_SIZE_2M, MAP_PHYS, 2 * PAGE_SIZE_2M, 0), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_2M, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS);
    CHECK_EQ(size, PAGE_SIZE);
    CHECK_EQ(pagetable_translate(&pt, 3 * PAGE_SIZE_2M - 1, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + 2 * PAGE_SIZE_2M - 1);
    CHECK_EQ(size, PAGE_SIZE);
    CHECK_EQ(arena.handed_out, 5); // PML4, PDPT, page directory and two page tables

    arena_finish();
}

static void test_map_refuses(void) {
    arena_reset();
    pagetable_t pt = new_table();

    // Empty, unaligned, past the 52-bit address field, non-canonical, flags the
    // tree sets itself or doesn't offer, and sizes that wrap.
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, 0, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x800, MAP_PHYS, PAGE_SIZE, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS + 0x800, PAGE_SIZE, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, 0x800, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, 1ull << 52, PAGE_SIZE, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, (1ull << 52) - PAGE_SIZE, 2 * PAGE_SIZE, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x0000FFFF00001000ull, MAP_PHYS, PAGE_SIZE, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, PTE_PRESENT), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, PTE_HUGE), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, PTE_USER), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, UINT64_MAX, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, UINT64_MAX & ~PAGE_MASK, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, UINT64_MAX & ~PAGE_MASK, 2 * PAGE_SIZE, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(arena.handed_out, 1); // just the PML4: each was refused before any table was built

    // Out of tables.
    arena.limit = arena.handed_out;
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, 0), KSTATUS_OUT_OF_MEMORY);

    arena_finish();
}

// Two pages from 0x00007FFFFFFFF000 would "continue" at 0xFFFF800000000000, past
// 2^64 - 2^48 non-canonical addresses.
static void test_range_stays_in_one_half(void) {
    arena_reset();
    pagetable_t pt = new_table();
    uint64_t phys, size;

    CHECK_EQ(pagetable_map(&pt, 0x00007FFFFFFFF000ull, MAP_PHYS, 2 * PAGE_SIZE, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_translate(&pt, 0x00007FFFFFFFF000ull, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_translate(&pt, 0xFFFF800000000000ull, &phys, &size), KSTATUS_NOT_FOUND);

    // The last page of each half is fine on its own.
    CHECK_EQ(pagetable_map(&pt, 0x00007FFFFFFFF000ull, MAP_PHYS, PAGE_SIZE, 0), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_map(&pt, 0xFFFFFFFFFFFFF000ull, MAP_PHYS + PAGE_SIZE, PAGE_SIZE, 0), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, UINT64_MAX, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + 2 * PAGE_SIZE - 1);
    CHECK_EQ(pagetable_translate(&pt, 0xFFFF800000000000ull, &phys, &size), KSTATUS_NOT_FOUND);

    // unmap() checks ranges the same way.
    CHECK_EQ(pagetable_unmap(&pt, 0x00007FFFFFFFF000ull, 2 * PAGE_SIZE), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_translate(&pt, 0x00007FFFFFFFF000ull, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_unmap(&pt, 0xFFFFFFFFFFFFF000ull, PAGE_SIZE), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, UINT64_MAX, &phys, &size), KSTATUS_NOT_FOUND);

    arena_finish();
}

// A map() that fails leaves the tree as it found it.
static void test_map_all_or_nothing(void) {
    arena_reset();
    pagetable_t pt = new_table();
    uint64_t phys, size;

    // The last page of the range is taken, so none of the range gets mapped.
    CHECK_EQ(pagetable_map(&pt, 0x3000, MAP_PHYS + 0x10000, PAGE_SIZE, 0), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, 3 * PAGE_SIZE, 0), KSTATUS_ALREADY_EXISTS);
    CHECK_EQ(pagetable_translate(&pt, 0x1000, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_translate(&pt, 0x2000, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_translate(&pt, 0x3000, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + 0x10000); // the mapping that was there is untouched

    // So does a large page that starts before the range and reaches into it.
    CHECK_EQ(pagetable_map(&pt, 2 * PAGE_SIZE_2M, MAP_PHYS, PAGE_SIZE_2M, 0), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_map(&pt, 2 * PAGE_SIZE_2M - PAGE_SIZE, MAP_PHYS + PAGE_SIZE_1G, 2 * PAGE_SIZE, 0),
             KSTATUS_ALREADY_EXISTS);
    CHECK_EQ(pagetable_map(&pt, 2 * PAGE_SIZE_2M + PAGE_SIZE, MAP_PHYS + PAGE_SIZE_1G, PAGE_SIZE, 0),
             KSTATUS_ALREADY_EXISTS);
    CHECK_EQ(pagetable_translate(&pt, 2 * PAGE_SIZE_2M - PAGE_SIZE, &phys, &size), KSTATUS_NOT_FOUND);

    // The range straddles a 2 MiB boundary, so it needs a page directory and two
    // page tables. The second page table can't be had, so map() undoes the rest.
    uint64_t virt = PAGE_SIZE_1G + PAGE_SIZE_2M - PAGE_SIZE;
    arena.limit = arena.handed_out + 2;
    CHECK_EQ(pagetable_map(&pt, virt, MAP_PHYS, 2 * PAGE_SIZE, 0), KSTATUS_OUT_OF_MEMORY);
    CHECK_EQ(pagetable_translate(&pt, virt, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_translate(&pt, virt + PAGE_SIZE, &phys, &size), KSTATUS_NOT_FOUND);

    // The tables it did get stay, so the retry only needs the missing one.
    arena.limit = ARENA_PAGES;
    uint64_t before = arena.handed_out;
    CHECK_EQ(pagetable_map(&pt, virt, MAP_PHYS, 2 * PAGE_SIZE, 0), KSTATUS_SUCCESS);
    CHECK_EQ(arena.handed_out, before + 1);
    CHECK_EQ(pagetable_translate(&pt, virt + PAGE_SIZE, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + PAGE_SIZE);

    arena_finish();
}

// unmap() leaves tables behind. A later map() of a larger range must not mistake
// an empty table for a mapping, and fills it with smaller pages instead.
static void test_map_over_left_tables(void) {
    arena_reset();
    pagetable_t pt = new_table();

    CHECK_EQ(pagetable_map(&pt, PAGE_SIZE_1G, MAP_PHYS, PAGE_SIZE, 0), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_unmap(&pt, PAGE_SIZE_1G, PAGE_SIZE), KSTATUS_SUCCESS);

    uint64_t before = arena.handed_out;
    CHECK_EQ(pagetable_map(&pt, PAGE_SIZE_1G, MAP_PHYS, PAGE_SIZE_1G, 0), KSTATUS_SUCCESS);
    CHECK_EQ(arena.handed_out, before);

    // The first 2 MiB went into the page table that was left, the rest into the
    // page directory above it.
    uint64_t phys, size;
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_1G, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS);
    CHECK_EQ(size, PAGE_SIZE);
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_1G + PAGE_SIZE_2M - 1, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + PAGE_SIZE_2M - 1);
    CHECK_EQ(size, PAGE_SIZE);
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_1G + PAGE_SIZE_2M, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + PAGE_SIZE_2M);
    CHECK_EQ(size, PAGE_SIZE_2M);
    CHECK_EQ(pagetable_translate(&pt, 2 * PAGE_SIZE_1G - 1, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + PAGE_SIZE_1G - 1);

    // And all of it comes off again in one call.
    CHECK_EQ(pagetable_unmap(&pt, PAGE_SIZE_1G, PAGE_SIZE_1G), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_1G, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_1G + PAGE_SIZE_2M, &phys, &size), KSTATUS_NOT_FOUND);

    arena_finish();
}

static void test_unmap(void) {
    arena_reset();
    pagetable_t pt = new_table();
    uint64_t phys, size;

    // Refused, without building tables to find that out.
    CHECK_EQ(pagetable_unmap(&pt, 0x1000, PAGE_SIZE), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_unmap(&pt, PAGE_SIZE_1G, PAGE_SIZE_1G), KSTATUS_NOT_FOUND);
    CHECK_EQ(arena.handed_out, 1);

    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, 3 * PAGE_SIZE, 0), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_unmap(&pt, 0x2000, PAGE_SIZE), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, 0x1000, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, 0x2000, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_translate(&pt, 0x3000, &phys, &size), KSTATUS_SUCCESS);

    // A range with a hole is refused as a whole: the pages on either side stay.
    CHECK_EQ(pagetable_unmap(&pt, 0x1000, 3 * PAGE_SIZE), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_translate(&pt, 0x1000, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, 0x3000, &phys, &size), KSTATUS_SUCCESS);

    // The tables stay, so remapping the hole allocates nothing.
    uint64_t before = arena.handed_out;
    CHECK_EQ(pagetable_map(&pt, 0x2000, MAP_PHYS + PAGE_SIZE, PAGE_SIZE, 0), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_unmap(&pt, 0x1000, 3 * PAGE_SIZE), KSTATUS_SUCCESS);
    CHECK_EQ(arena.handed_out, before);
    CHECK_EQ(pagetable_translate(&pt, 0x1000, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_translate(&pt, 0x2000, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_translate(&pt, 0x3000, &phys, &size), KSTATUS_NOT_FOUND);

    // Large pages come off whole when the range covers them...
    CHECK_EQ(pagetable_map(&pt, PAGE_SIZE_2M, MAP_PHYS, PAGE_SIZE_2M, 0), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_unmap(&pt, PAGE_SIZE_2M, PAGE_SIZE_2M), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_2M, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_map(&pt, PAGE_SIZE_1G, MAP_PHYS, PAGE_SIZE_1G, 0), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_unmap(&pt, PAGE_SIZE_1G, PAGE_SIZE_1G), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_1G, &phys, &size), KSTATUS_NOT_FOUND);

    // ...and refused when the range would have to split one. Nothing changes.
    uint64_t large = 2 * PAGE_SIZE_2M;
    CHECK_EQ(pagetable_map(&pt, large - PAGE_SIZE, MAP_PHYS, PAGE_SIZE, 0), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_map(&pt, large, MAP_PHYS + PAGE_SIZE_2M, PAGE_SIZE_2M, 0), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_unmap(&pt, large - PAGE_SIZE, 2 * PAGE_SIZE), KSTATUS_NOT_IMPLEMENTED);
    CHECK_EQ(pagetable_unmap(&pt, large + PAGE_SIZE, PAGE_SIZE), KSTATUS_NOT_IMPLEMENTED);
    CHECK_EQ(pagetable_translate(&pt, large - PAGE_SIZE, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(size, PAGE_SIZE);
    CHECK_EQ(pagetable_translate(&pt, large, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(size, PAGE_SIZE_2M);
    CHECK_EQ(pagetable_unmap(&pt, large - PAGE_SIZE, PAGE_SIZE + PAGE_SIZE_2M), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, large - PAGE_SIZE, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_translate(&pt, large, &phys, &size), KSTATUS_NOT_FOUND);

    CHECK_EQ(pagetable_unmap(&pt, 0x800, PAGE_SIZE), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_unmap(&pt, 0x1000, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_unmap(&pt, 0x1000, 0x800), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_unmap(&pt, 0x1000, UINT64_MAX), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_unmap(&pt, 0x0000FFFF00001000ull, PAGE_SIZE), KSTATUS_INVALID_ARGUMENT);

    arena_finish();
}

static void test_translate_refuses(void) {
    arena_reset();
    pagetable_t pt = new_table();

    uint64_t phys, size;
    CHECK_EQ(pagetable_translate(&pt, 0x1000, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_translate(&pt, 0x0000FFFF00001000ull, &phys, &size), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_translate(&pt, 0x1000, nullptr, &size), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_translate(&pt, 0x1000, &phys, nullptr), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_translate(nullptr, 0x1000, &phys, &size), KSTATUS_INVALID_ARGUMENT);

    // A missing entry below a PD that is present is a hole, not a crash.
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, 0), KSTATUS_SUCCESS);
    uint64_t *pd = level_table(&pt, PT_LEVEL_PD, 0x1000);
    pd[pt_index(0x200000, PT_LEVEL_PD)] = pd[pt_index(0x1000, PT_LEVEL_PD)]; // a PT for a different range
    CHECK_EQ(pagetable_translate(&pt, 0x200000, &phys, &size), KSTATUS_NOT_FOUND);

    // Bit 12 of a large page's entry is its PAT bit, not part of its address.
    pd[pt_index(2 * PAGE_SIZE_2M, PT_LEVEL_PD)] = MAP_PHYS | PTE_PAT_LARGE | PTE_PRESENT | PTE_HUGE;
    CHECK_EQ(pagetable_translate(&pt, 2 * PAGE_SIZE_2M + 0x10, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + 0x10);
    CHECK_EQ(size, PAGE_SIZE_2M);

    arena_finish();
}

// The kernel runs in the top half of the address space, so the tree has to take
// addresses from there too.
#define HHDM_OFFSET 0xFFFF800000000000ull
#define KERNEL_VIRT 0xFFFFFFFF80000000ull

static void test_map_high_half(void) {
    arena_reset();
    pagetable_t pt = new_table();

    // The HHDM: 4 GiB of physical memory from zero, as 1 GiB pages.
    CHECK_EQ(pagetable_map(&pt, HHDM_OFFSET, 0, 4ull * PAGE_SIZE_1G, 0), KSTATUS_SUCCESS);
    uint64_t *pdpte = &level_table(&pt, PT_LEVEL_PDPT, HHDM_OFFSET)[pt_index(HHDM_OFFSET, PT_LEVEL_PDPT)];
    CHECK_EQ(*pdpte, PTE_PRESENT | PTE_HUGE);

    uint64_t phys, size;
    CHECK_EQ(pagetable_translate(&pt, HHDM_OFFSET + 3 * PAGE_SIZE_1G + 0x800, &phys, &size),
             KSTATUS_SUCCESS);
    CHECK_EQ(phys, 3 * PAGE_SIZE_1G + 0x800);
    CHECK_EQ(size, PAGE_SIZE_1G);

    // The virtual address is 2 MiB aligned but the physical one isn't, so the
    // range lands as 4 KiB pages.
    CHECK_EQ(pagetable_map(&pt, KERNEL_VIRT, MAP_PHYS + 0x2000, 3 * PAGE_SIZE, PTE_WRITE),
             KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, KERNEL_VIRT + 2 * PAGE_SIZE, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + 0x4000);
    CHECK_EQ(size, PAGE_SIZE);

    CHECK_EQ(pagetable_unmap(&pt, KERNEL_VIRT, 3 * PAGE_SIZE), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, KERNEL_VIRT, &phys, &size), KSTATUS_NOT_FOUND);

    // The last byte of the HHDM range still resolves, one 1 GiB page at a time.
    CHECK_EQ(pagetable_translate(&pt, HHDM_OFFSET + 4 * PAGE_SIZE_1G - 1, &phys, &size),
             KSTATUS_SUCCESS);
    CHECK_EQ(phys, 4 * PAGE_SIZE_1G - 1);
    CHECK_EQ(size, PAGE_SIZE_1G);

    arena_finish();
}

// Table entries carry R, W and X and nothing else, and a leaf carries exactly what
// the caller passed, plus PS for a large page.
#define EPT_WB  ((uint64_t)MTRR_TYPE_WB << EPTE_MEM_TYPE_SHIFT)
#define EPT_UC  ((uint64_t)MTRR_TYPE_UC << EPTE_MEM_TYPE_SHIFT)

static void test_ept_map_translate_unmap(void) {
    arena_reset();
    pagetable_t pt = new_tree(&pt_format_ept, PAGE_SIZE_1G);
    uint64_t phys, size;

    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, EPTE_RWX | EPT_WB), KSTATUS_SUCCESS);
    uint64_t *pte = &level_table(&pt, PT_LEVEL_PT, 0x1000)[pt_index(0x1000, PT_LEVEL_PT)];
    CHECK_EQ(*pte, MAP_PHYS | EPTE_RWX | EPT_WB);
    for (int level = PT_LEVEL_PML4; level < PT_LEVEL_PT; level++) {
        uint64_t entry = level_table(&pt, level, 0x1000)[pt_index(0x1000, level)];
        CHECK_EQ(entry & ~PTE_ADDR_MASK, EPTE_RWX); // no P (it is R here), no memory type, no PS
    }
    CHECK_EQ(pagetable_translate(&pt, 0x1010, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + 0x10);
    CHECK_EQ(size, PAGE_SIZE);

    // Large pages set PS, bit 7, in the PDPTE or PDE as paging does.
    CHECK_EQ(pagetable_map(&pt, PAGE_SIZE_1G, MAP_PHYS, PAGE_SIZE_1G, EPTE_RWX | EPT_UC | EPTE_IGNORE_PAT),
             KSTATUS_SUCCESS);
    uint64_t *pdpte = &level_table(&pt, PT_LEVEL_PDPT, PAGE_SIZE_1G)[pt_index(PAGE_SIZE_1G, PT_LEVEL_PDPT)];
    CHECK_EQ(*pdpte, MAP_PHYS | EPTE_RWX | EPT_UC | EPTE_IGNORE_PAT | PTE_HUGE);
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_1G + 0x123456, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + 0x123456);
    CHECK_EQ(size, PAGE_SIZE_1G);

    CHECK_EQ(pagetable_map(&pt, PAGE_SIZE_2M, MAP_PHYS + PAGE_SIZE_1G, PAGE_SIZE_2M, EPTE_READ | EPT_WB),
             KSTATUS_SUCCESS);
    uint64_t *pde = &level_table(&pt, PT_LEVEL_PD, PAGE_SIZE_2M)[pt_index(PAGE_SIZE_2M, PT_LEVEL_PD)];
    CHECK_EQ(*pde, (MAP_PHYS + PAGE_SIZE_1G) | EPTE_READ | EPT_WB | PTE_HUGE);
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_2M + PAGE_SIZE, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + PAGE_SIZE_1G + PAGE_SIZE);
    CHECK_EQ(size, PAGE_SIZE_2M);

    // An execute-only leaf has neither R nor bit 0 (P in paging), and is still
    // present.
    CHECK_EQ(pagetable_map(&pt, 0x3000, MAP_PHYS + 0x3000, PAGE_SIZE, EPTE_EXEC), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, 0x3000, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS + 0x3000);
    CHECK_EQ(pagetable_map(&pt, 0x2000, MAP_PHYS, 2 * PAGE_SIZE, EPTE_RWX), KSTATUS_ALREADY_EXISTS);
    CHECK_EQ(pagetable_translate(&pt, 0x2000, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_unmap(&pt, 0x3000, PAGE_SIZE), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, 0x3000, &phys, &size), KSTATUS_NOT_FOUND);

    CHECK_EQ(pagetable_unmap(&pt, 0x1000, PAGE_SIZE), KSTATUS_SUCCESS);
    CHECK_EQ(*pte, 0);
    CHECK_EQ(pagetable_translate(&pt, 0x1000, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_unmap(&pt, PAGE_SIZE_1G, PAGE_SIZE_1G), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_1G, &phys, &size), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_unmap(&pt, PAGE_SIZE_1G, PAGE_SIZE_1G), KSTATUS_NOT_FOUND);
    CHECK_EQ(pagetable_translate(&pt, PAGE_SIZE_2M, &phys, &size), KSTATUS_SUCCESS); // untouched

    arena_finish();
}

static void test_ept_map_refuses(void) {
    arena_reset();
    pagetable_t pt = new_tree(&pt_format_ept, PAGE_SIZE_1G);
    uint64_t phys, size;

    // A leaf with none of R, W and X would read as unmapped.
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, EPT_WB), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, EPT_WB | EPTE_IGNORE_PAT), KSTATUS_INVALID_ARGUMENT);

    // PS, which the tree sets itself, and G and XD, which only paging has.
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, EPTE_RWX | PTE_HUGE), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, EPTE_RWX | PTE_GLOBAL), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, EPTE_RWX | PTE_NOEXEC), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(arena.handed_out, 1); // refused before any table was built
    CHECK_EQ(pagetable_translate(&pt, 0x1000, &phys, &size), KSTATUS_NOT_FOUND);

    // The paging format takes none of the EPT-only bits. IPAT is bit 6, D in
    // a paging entry.
    arena_finish();
    arena_reset();
    pt = new_table();
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, EPTE_IGNORE_PAT), KSTATUS_INVALID_ARGUMENT);
    // Every paging leaf carries P, so flags 0 is a read-only page, not a refusal.
    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, 0), KSTATUS_SUCCESS);

    arena_finish();
}

// Second-stage entries: R and W in tables and leaves, PS in a large page, and no
// other bit.
static void test_vtd_map(void) {
    arena_reset();
    pagetable_t pt = new_tree(&pt_format_vtd, PAGE_SIZE_1G);
    uint64_t phys, size;

    CHECK_EQ(pagetable_map(&pt, 0x1000, MAP_PHYS, PAGE_SIZE, SSPTE_RW), KSTATUS_SUCCESS);
    uint64_t *pte = &level_table(&pt, PT_LEVEL_PT, 0x1000)[pt_index(0x1000, PT_LEVEL_PT)];
    CHECK_EQ(*pte, MAP_PHYS | 0x3);
    for (int level = PT_LEVEL_PML4; level < PT_LEVEL_PT; level++) {
        uint64_t entry = level_table(&pt, level, 0x1000)[pt_index(0x1000, level)];
        CHECK_EQ(entry & ~PTE_ADDR_MASK, 0x3);
    }

    CHECK_EQ(pagetable_map(&pt, PAGE_SIZE_1G, MAP_PHYS, PAGE_SIZE_1G, SSPTE_RW), KSTATUS_SUCCESS);
    CHECK_EQ(level_table(&pt, PT_LEVEL_PDPT, PAGE_SIZE_1G)[pt_index(PAGE_SIZE_1G, PT_LEVEL_PDPT)], MAP_PHYS | 0x83);
    CHECK_EQ(pagetable_map(&pt, PAGE_SIZE_2M, MAP_PHYS, PAGE_SIZE_2M, SSPTE_RW), KSTATUS_SUCCESS);
    CHECK_EQ(level_table(&pt, PT_LEVEL_PD, PAGE_SIZE_2M)[pt_index(PAGE_SIZE_2M, PT_LEVEL_PD)], MAP_PHYS | 0x83);

    // Write-only has no bit 0, which is P in paging, and is still present.
    CHECK_EQ(pagetable_map(&pt, 0x3000, MAP_PHYS, PAGE_SIZE, SSPTE_WRITE), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, 0x3000, &phys, &size), KSTATUS_SUCCESS);
    CHECK_EQ(phys, MAP_PHYS);
    CHECK_EQ(pagetable_unmap(&pt, 0x3000, PAGE_SIZE), KSTATUS_SUCCESS);
    CHECK_EQ(pagetable_translate(&pt, 0x3000, &phys, &size), KSTATUS_NOT_FOUND);

    // Neither right, and the bits EPT has but legacy-mode VT-d has no use for.
    uint64_t before = arena.handed_out;
    CHECK_EQ(pagetable_map(&pt, 0x5000, MAP_PHYS, PAGE_SIZE, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x5000, MAP_PHYS, PAGE_SIZE, SSPTE_RW | EPTE_EXEC), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x5000, MAP_PHYS, PAGE_SIZE, SSPTE_RW | EPT_WB), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(pagetable_map(&pt, 0x5000, MAP_PHYS, PAGE_SIZE, SSPTE_RW | PTE_HUGE), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(arena.handed_out, before);

    arena_finish();
}

int main(void) {
    test_new();
    test_map_4k();
    test_map_large_pages();
    test_map_mixed_sizes();
    test_max_page_size();
    test_map_high_half();
    test_map_refuses();
    test_range_stays_in_one_half();
    test_map_all_or_nothing();
    test_map_over_left_tables();
    test_unmap();
    test_translate_refuses();
    test_ept_map_translate_unmap();
    test_ept_map_refuses();
    test_vtd_map();
    return test_result();
}
