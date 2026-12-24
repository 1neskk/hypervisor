#include <stdbool.h>
#include <string.h>
#include "arch/mtrr.h"
#include "mm/pagetable.h"
#include "test.h"
#include "vmx/ept.h"

#define GiB (1ull << 30)
#define MiB (1ull << 20)

// Table pages come from a static pool, described as fake physical addresses that
// only to_virt() reads.
#define POOL_BASE  0x7000000000ull
#define POOL_PAGES 512

static uint8_t pool[POOL_PAGES][PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static uint64_t pool_used;

static kstatus_t pool_alloc(uint64_t *phys_out) {
    if (pool_used >= POOL_PAGES) {
        return KSTATUS_OUT_OF_MEMORY;
    }
    memset(pool[pool_used], 0xA5, PAGE_SIZE); // the tree must clear what it gets
    *phys_out = POOL_BASE + pool_used * PAGE_SIZE;
    pool_used++;
    return KSTATUS_SUCCESS;
}

static void *pool_virt(uint64_t phys) {
    if (phys < POOL_BASE || (phys - POOL_BASE) / PAGE_SIZE >= pool_used) {
        return nullptr;
    }
    return pool[(phys - POOL_BASE) / PAGE_SIZE];
}

static pagetable_t new_ept(uint64_t max_page_size) {
    pool_used = 0;
    pagetable_t ept;
    CHECK_EQ(pagetable_new(&ept, &pt_format_ept, pool_alloc, pool_virt, max_page_size), KSTATUS_SUCCESS);
    return ept;
}

// A synthetic desktop, default WB. First 1 MiB: RAM WB, VGA window UC, ROMs WP.
// UC: 8 MiB of stolen graphics memory below 2 GiB, and the 3-4 GiB PCI hole.

static mtrr_state_t desktop_mtrrs(void) {
    mtrr_state_t m = {
        .enabled = true,
        .fixed_enabled = true,
        .default_type = MTRR_TYPE_WB,
        .variable_count = 2,
        .variable = {{0x7F800000, 8 * MiB, MTRR_TYPE_UC, true}, {3 * GiB, GiB, MTRR_TYPE_UC, true}},
        .phys_bits = 46,
    };
    for (unsigned i = 0; i < MTRR_FIXED_COUNT; i++) {
        // 8 x 64 KiB and 8 x 16 KiB of RAM, 8 x 16 KiB of VGA window, 64 x 4 KiB of ROM.
        m.fixed[i] = i < 16 ? MTRR_TYPE_WB : i < 24 ? MTRR_TYPE_UC : MTRR_TYPE_WP;
    }
    return m;
}

// The same layout, written out by hand as the type each address must get.
typedef struct {
    uint64_t start, end;
    uint8_t type;
} region_t;

static const region_t DESKTOP_REGIONS[] = {
    {0, 0xA0000, MTRR_TYPE_WB},
    {0xA0000, 0xC0000, MTRR_TYPE_UC},
    {0xC0000, 0x100000, MTRR_TYPE_WP},
    {0x100000, 0x7F800000, MTRR_TYPE_WB},
    {0x7F800000, 0x80000000, MTRR_TYPE_UC},
    {0x80000000, 3 * GiB, MTRR_TYPE_WB},
    {3 * GiB, 4 * GiB, MTRR_TYPE_UC},
    {4 * GiB, UINT64_MAX, MTRR_TYPE_WB},
};
#define REGION_COUNT (sizeof(DESKTOP_REGIONS) / sizeof(DESKTOP_REGIONS[0]))

static const region_t *region_of(uint64_t addr) {
    for (size_t i = 0; i < REGION_COUNT; i++) {
        if (addr >= DESKTOP_REGIONS[i].start && addr < DESKTOP_REGIONS[i].end) {
            return &DESKTOP_REGIONS[i];
        }
    }
    return nullptr;
}

// Reads the tree back the way the CPU does. In a leaf, bits 5:3 are the memory
// type, bit 6 is IPAT, and bit 7 marks a large page.
// SDM Vol. 3C, "EPT Translation Mechanism"

typedef struct {
    uint64_t leaves[4]; // by level: 1 GiB at 1, 2 MiB at 2, 4 KiB at 3
    uint64_t mapped;    // bytes
    uint64_t tables;
    bool ok;
} tree_report_t;

static bool overlaps_hole(uint64_t start, uint64_t size, const phys_holes_t *holes) {
    for (uint32_t i = 0; i < holes->count; i++) {
        if (start < holes->hole[i].base + holes->hole[i].size && holes->hole[i].base < start + size) {
            return true;
        }
    }
    return false;
}

static void check_leaf(uint64_t entry, int level, uint64_t start, uint64_t limit, const phys_holes_t *holes,
                       tree_report_t *r) {
    uint64_t size = pt_page_size(level);
    const region_t *region = region_of(start);
    bool large = level != PT_LEVEL_PT;
    uint64_t want_bits = 0x7 | (region ? (uint64_t)region->type << 3 : 0) | (large ? 1ull << 7 : 0);

    bool ok = (entry & PTE_ADDR_MASK) == start                  // identity, and nothing below a large page's address
              && (entry & ~PTE_ADDR_MASK) == want_bits          // R, W, X, the region's type, IPAT clear, PS if large
              && region && start + size <= region->end          // one type over the whole page
              && start + size <= limit && !overlaps_hole(start, size, holes);
    if (!ok) {
        fprintf(stderr, "bad leaf at %#llx: entry %#llx, level %d\n", (unsigned long long)start,
                (unsigned long long)entry, level);
        r->ok = false;
    }
    r->leaves[level]++;
    r->mapped += size;
}

static void walk_table(const uint64_t *table, int level, uint64_t base, uint64_t limit, const phys_holes_t *holes,
                       tree_report_t *r) {
    r->tables++;
    for (uint64_t i = 0; i < PT_ENTRIES; i++) {
        uint64_t entry = table[i];
        if (!(entry & 0x7)) {
            CHECK_EQ(entry, 0); // not present: the tree leaves nothing behind
            continue;
        }
        uint64_t start = base + i * pt_page_size(level);
        if (level == PT_LEVEL_PT || (level != PT_LEVEL_PML4 && (entry & (1ull << 7)))) {
            check_leaf(entry, level, start, limit, holes, r);
            continue;
        }
        // R, W and X, so the leaf alone decides, and nothing else.
        CHECK_EQ(entry & ~PTE_ADDR_MASK, 0x7);
        const uint64_t *next = pool_virt(entry & PTE_ADDR_MASK);
        CHECK(next);
        if (next) {
            walk_table(next, level + 1, start, limit, holes, r);
        }
    }
}

// Every leaf must map its own address, with one region's type and outside the
// holes. Leaves never overlap, so when they add up to limit minus the holes,
// every other address is mapped.
static tree_report_t check_identity(const pagetable_t *ept, uint64_t limit, const phys_holes_t *holes) {
    tree_report_t r = {.ok = true};
    walk_table(ept->root, PT_LEVEL_PML4, 0, limit, holes, &r);
    uint64_t hole_bytes = 0;
    for (uint32_t i = 0; i < holes->count; i++) {
        hole_bytes += holes->hole[i].size;
    }
    CHECK(r.ok);
    CHECK_EQ(r.mapped, limit - hole_bytes);
    CHECK_EQ(r.tables, pool_used); // every page the tree took is reachable
    return r;
}

// The leaf that maps addr, its page size, and its memory type.
static uint64_t page_at(const pagetable_t *ept, uint64_t addr, uint8_t *type) {
    uint64_t phys, size;
    if (pagetable_translate(ept, addr, &phys, &size) != KSTATUS_SUCCESS) {
        return 0;
    }
    CHECK_EQ(phys, addr);
    const uint64_t *table = ept->root;
    for (int level = PT_LEVEL_PML4;; level++) {
        uint64_t entry = table[pt_index(addr, level)];
        if (pt_page_size(level) == size) {
            *type = (uint8_t)((entry >> 3) & 7);
            return size;
        }
        table = pool_virt(entry & PTE_ADDR_MASK);
    }
}

#define CHECK_PAGE(ept, addr, want_size, want_type)            \
    do {                                                        \
        uint8_t type_ = 0xFF;                                   \
        CHECK_EQ(page_at((ept), (addr), &type_), (want_size)); \
        CHECK_EQ(type_, (want_type));                           \
    } while (0)

static void check_unmapped(const pagetable_t *ept, uint64_t addr) {
    uint64_t phys, size;
    CHECK_EQ(pagetable_translate(ept, addr, &phys, &size), KSTATUS_NOT_FOUND);
}

// One hole starts and ends one page past a 2 MiB boundary, and the other is a
// whole aligned GiB.
static const phys_holes_t DESKTOP_HOLES = {2, {{0x20001000, 64 * MiB}, {5 * GiB, GiB}}};
static const phys_holes_t NO_HOLES;

static void test_identity_map(void) {
    mtrr_state_t mtrr = desktop_mtrrs();
    pagetable_t ept = new_ept(PAGE_SIZE_1G);
    uint64_t limit = 8 * GiB;

    CHECK_EQ(ept_map_identity(&ept, &mtrr, limit, &DESKTOP_HOLES), KSTATUS_SUCCESS);
    tree_report_t r = check_identity(&ept, limit, &DESKTOP_HOLES);

    // 1 GiB leaves wherever a GiB is one type and holds no hole edge: 2-3 GiB
    // WB, 3-4 GiB UC, 4-5, 6-7 and 7-8 GiB WB. The first two GiB are split.
    CHECK_EQ(r.leaves[PT_LEVEL_PDPT], 5);
    CHECK_PAGE(&ept, 2 * GiB, GiB, MTRR_TYPE_WB);
    CHECK_PAGE(&ept, 3 * GiB + 0x1234, GiB, MTRR_TYPE_UC);
    CHECK_PAGE(&ept, 4 * GiB, GiB, MTRR_TYPE_WB);
    CHECK_PAGE(&ept, 8 * GiB - 1, GiB, MTRR_TYPE_WB);
    check_unmapped(&ept, 5 * GiB);
    check_unmapped(&ept, 6 * GiB - 1);
    check_unmapped(&ept, 8 * GiB);

    // MTRR edges below 1 MiB split into 4 KiB pages exactly at the edge.
    CHECK_PAGE(&ept, 0x9F000, PAGE_SIZE, MTRR_TYPE_WB);
    CHECK_PAGE(&ept, 0xA0000, PAGE_SIZE, MTRR_TYPE_UC);
    CHECK_PAGE(&ept, 0xBF000, PAGE_SIZE, MTRR_TYPE_UC);
    CHECK_PAGE(&ept, 0xC0000, PAGE_SIZE, MTRR_TYPE_WP);
    CHECK_PAGE(&ept, 0xFF000, PAGE_SIZE, MTRR_TYPE_WP);
    CHECK_PAGE(&ept, 0x100000, PAGE_SIZE, MTRR_TYPE_WB);
    CHECK_PAGE(&ept, 0x200000, PAGE_SIZE_2M, MTRR_TYPE_WB);

    // A 2 MiB-aligned MTRR edge splits into 2 MiB pages on both sides.
    CHECK_PAGE(&ept, 0x7F7FFFFF, PAGE_SIZE_2M, MTRR_TYPE_WB);
    CHECK_PAGE(&ept, 0x7F800000, PAGE_SIZE_2M, MTRR_TYPE_UC);
    CHECK_PAGE(&ept, 0x7FFFFFFF, PAGE_SIZE_2M, MTRR_TYPE_UC);

    // A hole edge one page past a 2 MiB boundary: 4 KiB pages up to it and
    // from its end, 2 MiB pages further out.
    CHECK_PAGE(&ept, 0x1FE00000, PAGE_SIZE_2M, MTRR_TYPE_WB);
    CHECK_PAGE(&ept, 0x20000000, PAGE_SIZE, MTRR_TYPE_WB);
    check_unmapped(&ept, 0x20001000);
    check_unmapped(&ept, 0x24000FFF);
    CHECK_PAGE(&ept, 0x24001000, PAGE_SIZE, MTRR_TYPE_WB);
    CHECK_PAGE(&ept, 0x241FF000, PAGE_SIZE, MTRR_TYPE_WB);
    CHECK_PAGE(&ept, 0x24200000, PAGE_SIZE_2M, MTRR_TYPE_WB);

    // PML4, one PDPT, two page directories for the split GiBs, and three page
    // tables (below 1 MiB, and one at each hole edge).
    CHECK_EQ(pool_used, 1 + 1 + 2 + 3);
}

// The same layout lands in 2 MiB pages where it would have used 1 GiB ones.
static void test_identity_map_2m(void) {
    mtrr_state_t mtrr = desktop_mtrrs();
    pagetable_t ept = new_ept(PAGE_SIZE_2M);
    uint64_t limit = 8 * GiB;

    CHECK_EQ(ept_map_identity(&ept, &mtrr, limit, &DESKTOP_HOLES), KSTATUS_SUCCESS);
    tree_report_t r = check_identity(&ept, limit, &DESKTOP_HOLES);
    CHECK_EQ(r.leaves[PT_LEVEL_PDPT], 0);
    CHECK_PAGE(&ept, 2 * GiB, PAGE_SIZE_2M, MTRR_TYPE_WB);
    CHECK_PAGE(&ept, 3 * GiB, PAGE_SIZE_2M, MTRR_TYPE_UC);
}

// The target's MAXPHYADDR, 64 TiB of guest-physical space. Almost all of it is
// 1 GiB pages, 512 to a PDPT, so the tree stays near 130 pages.
static void test_identity_map_46_bits(void) {
    mtrr_state_t mtrr = desktop_mtrrs();
    pagetable_t ept = new_ept(PAGE_SIZE_1G);
    uint64_t limit = 1ull << 46;
    const phys_holes_t holes = {2, {
        {0x6A000000, 64 * MiB},      // the VMM pool, 2 MiB aligned
        {0x6E001000, 3 * PAGE_SIZE}, // a few pages that are not
    }};

    CHECK_EQ(ept_map_identity(&ept, &mtrr, limit, &holes), KSTATUS_SUCCESS);
    tree_report_t r = check_identity(&ept, limit, &holes);

    // PML4, 128 PDPTs, page directories for the first two GiBs, page tables
    // below 1 MiB and around the unaligned hole.
    CHECK_EQ(pool_used, 1 + 128 + 2 + 2);
    CHECK_EQ(r.leaves[PT_LEVEL_PDPT], (limit / GiB) - 2);
    CHECK_PAGE(&ept, limit - 1, GiB, MTRR_TYPE_WB);
    check_unmapped(&ept, limit);
    check_unmapped(&ept, 0x6A000000);
    check_unmapped(&ept, 0x6E003000);
    CHECK_PAGE(&ept, 0x6E004000, PAGE_SIZE, MTRR_TYPE_WB);
}

// Edges between ranges of one type don't split pages: fixed ranges under a WB
// variable range, and two WB ranges that meet at 1.5 GiB, still make 1 GiB pages.
static void test_merges_runs(void) {
    mtrr_state_t mtrr = {
        .enabled = true,
        .fixed_enabled = true,
        .default_type = MTRR_TYPE_UC,
        .variable_count = 3,
        .variable = {{0, GiB, MTRR_TYPE_WB, true},
                     {GiB, 512 * MiB, MTRR_TYPE_WB, true},
                     {GiB + 512 * MiB, 512 * MiB, MTRR_TYPE_WB, true}},
        .phys_bits = 39,
    };
    memset(mtrr.fixed, MTRR_TYPE_WB, sizeof(mtrr.fixed));
    pagetable_t ept = new_ept(PAGE_SIZE_1G);

    CHECK_EQ(ept_map_identity(&ept, &mtrr, 4 * GiB, &NO_HOLES), KSTATUS_SUCCESS);
    CHECK_PAGE(&ept, 0, GiB, MTRR_TYPE_WB);
    CHECK_PAGE(&ept, GiB, GiB, MTRR_TYPE_WB);
    CHECK_PAGE(&ept, 2 * GiB, GiB, MTRR_TYPE_UC);
    CHECK_PAGE(&ept, 3 * GiB, GiB, MTRR_TYPE_UC);
    CHECK_EQ(pool_used, 2);
}

// MTRRs off: all of memory is UC, one run.
static void test_mtrrs_disabled(void) {
    mtrr_state_t mtrr = {.phys_bits = 39};
    pagetable_t ept = new_ept(PAGE_SIZE_1G);

    CHECK_EQ(ept_map_identity(&ept, &mtrr, 4 * GiB, &NO_HOLES), KSTATUS_SUCCESS);
    for (uint64_t gib = 0; gib < 4; gib++) {
        CHECK_PAGE(&ept, gib * GiB, GiB, MTRR_TYPE_UC);
    }
    CHECK_EQ(pool_used, 2);
}

// Two holes that touch leave nothing between them, and one across the limit ends
// the map early.
static void test_holes_at_the_edges(void) {
    mtrr_state_t mtrr = desktop_mtrrs();
    uint64_t limit = 8 * GiB;

    pagetable_t ept = new_ept(PAGE_SIZE_1G);
    const phys_holes_t adjacent = {2, {{GiB, 2 * MiB}, {GiB + 2 * MiB, PAGE_SIZE}}};
    CHECK_EQ(ept_map_identity(&ept, &mtrr, limit, &adjacent), KSTATUS_SUCCESS);
    check_identity(&ept, limit, &adjacent);

    ept = new_ept(PAGE_SIZE_1G);
    const phys_holes_t across = {1, {{limit - PAGE_SIZE, 2 * PAGE_SIZE}}};
    CHECK_EQ(ept_map_identity(&ept, &mtrr, limit, &across), KSTATUS_SUCCESS);
    CHECK_PAGE(&ept, limit - PAGE_SIZE - 1, PAGE_SIZE, MTRR_TYPE_WB);
    check_unmapped(&ept, limit - PAGE_SIZE);
    check_unmapped(&ept, limit);
}

static bool tree_empty(const pagetable_t *ept) {
    const uint64_t *root = ept->root;
    for (unsigned i = 0; i < PT_ENTRIES; i++) {
        if (root[i]) {
            return false;
        }
    }
    return true;
}

static void test_refuses(void) {
    mtrr_state_t mtrr = desktop_mtrrs();
    uint64_t limit = 8 * GiB;
    pagetable_t ept = new_ept(PAGE_SIZE_1G);

    // Bad limits, a paging tree, missing arguments.
    CHECK_EQ(ept_map_identity(&ept, &mtrr, 0, &NO_HOLES), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(ept_map_identity(&ept, &mtrr, limit + 0x800, &NO_HOLES), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(ept_map_identity(&ept, &mtrr, (1ull << 47) + PAGE_SIZE_1G, &NO_HOLES), KSTATUS_INVALID_ARGUMENT);
    mtrr_state_t narrow = mtrr;
    narrow.phys_bits = 32;
    CHECK_EQ(ept_map_identity(&ept, &narrow, 8 * GiB, &NO_HOLES), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(ept_map_identity(&ept, &mtrr, limit, nullptr), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(ept_map_identity(&ept, nullptr, limit, &NO_HOLES), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(ept_map_identity(nullptr, &mtrr, limit, &NO_HOLES), KSTATUS_INVALID_ARGUMENT);

    // Nothing was mapped and no table was taken.
    CHECK(tree_empty(&ept));
    CHECK_EQ(pool_used, 1);

    pagetable_t paging;
    CHECK_EQ(pagetable_new(&paging, &pt_format_paging, pool_alloc, pool_virt, PAGE_SIZE_1G), KSTATUS_SUCCESS);
    CHECK_EQ(ept_map_identity(&paging, &mtrr, limit, &NO_HOLES), KSTATUS_INVALID_ARGUMENT);
    CHECK(tree_empty(&paging));

    // The top of the lower half is the largest limit.
    mtrr.phys_bits = 47;
    ept = new_ept(PAGE_SIZE_1G);
    CHECK_EQ(ept_map_identity(&ept, &mtrr, 1ull << 47, &NO_HOLES), KSTATUS_SUCCESS);
    CHECK_PAGE(&ept, (1ull << 47) - 1, GiB, MTRR_TYPE_WB);
}

static void test_set_trapped(void) {
    const mtrr_state_t mtrr = desktop_mtrrs();
    const uint64_t limit = 8 * GiB;
    pagetable_t ept = new_ept(PAGE_SIZE_1G);
    CHECK_EQ(ept_map_identity(&ept, &mtrr, limit, &NO_HOLES), KSTATUS_SUCCESS);
    const uint64_t page = 6 * GiB + 0x345000; // inside a 1 GiB page
    uint8_t type, before;
    CHECK_EQ(page_at(&ept, page, &before), PAGE_SIZE_1G);
    uint64_t used = pool_used;

    // Letting go of what was never trapped changes nothing.
    CHECK_EQ(ept_set_trapped(&ept, page, false), KSTATUS_SUCCESS);
    CHECK_EQ(pool_used, used);

    CHECK_EQ(ept_set_trapped(&ept, page, true), KSTATUS_SUCCESS);
    CHECK_EQ(pool_used, used + 2);
    check_unmapped(&ept, page);
    CHECK_EQ(page_at(&ept, page - PAGE_SIZE, &type), PAGE_SIZE);
    CHECK_EQ(type, before);
    CHECK_EQ(page_at(&ept, page + PAGE_SIZE, &type), PAGE_SIZE);
    CHECK_EQ(page_at(&ept, 6 * GiB + 0x600000, &type), PAGE_SIZE_2M);
    CHECK_EQ(type, before);

    CHECK_EQ(ept_set_trapped(&ept, page, true), KSTATUS_SUCCESS);
    CHECK_EQ(ept_set_trapped(&ept, page, false), KSTATUS_SUCCESS);
    CHECK_EQ(pool_used, used + 2);
    CHECK_EQ(page_at(&ept, page, &type), PAGE_SIZE);
    CHECK_EQ(type, before);
    // Every address still maps to itself.
    check_identity(&ept, limit, &NO_HOLES);

    // A hole stays one.
    const phys_holes_t hole = {1, {{page, PAGE_SIZE}}};
    ept = new_ept(PAGE_SIZE_1G);
    CHECK_EQ(ept_map_identity(&ept, &mtrr, limit, &hole), KSTATUS_SUCCESS);
    CHECK_EQ(ept_set_trapped(&ept, page, false), KSTATUS_NOT_FOUND);
    CHECK_EQ(ept_set_trapped(&ept, page, true), KSTATUS_NOT_FOUND);
    check_unmapped(&ept, page);
    CHECK_EQ(ept_set_trapped(&ept, limit, true), KSTATUS_NOT_FOUND);
}

static void test_is_ram(void) {
    const mtrr_state_t mtrr = desktop_mtrrs();
    const uint64_t limit = 8 * GiB;
    const uint64_t hole = 5 * GiB + 0x2000;
    const phys_holes_t holes = {1, {{hole, PAGE_SIZE}}};
    static const uint64_t page_sizes[] = {PAGE_SIZE_1G, PAGE_SIZE_2M};
    for (size_t i = 0; i < sizeof page_sizes / sizeof *page_sizes; i++) {
        pagetable_t ept = new_ept(page_sizes[i]);
        CHECK_EQ(ept_map_identity(&ept, &mtrr, limit, &holes), KSTATUS_SUCCESS);
        // Low RAM, and RAM in small and large pages.
        CHECK(ept_is_ram(&ept, 0));
        CHECK(ept_is_ram(&ept, 0x9F000));
        CHECK(ept_is_ram(&ept, 0x7F7FF000));
        CHECK(ept_is_ram(&ept, 0x80000000));
        CHECK(ept_is_ram(&ept, 3 * GiB - PAGE_SIZE));
        CHECK(ept_is_ram(&ept, 6 * GiB + 0x345000));
        // The VGA window, a ROM, stolen memory, and the local APIC in the PCI hole.
        CHECK(!ept_is_ram(&ept, 0xA0000));
        CHECK(!ept_is_ram(&ept, 0xF0000));
        CHECK(!ept_is_ram(&ept, 0x7F800000));
        CHECK(!ept_is_ram(&ept, 3 * GiB));
        CHECK(!ept_is_ram(&ept, 0xFEE00000));
        // What the guest can't reach.
        CHECK(!ept_is_ram(&ept, hole));
        CHECK(ept_is_ram(&ept, hole + PAGE_SIZE));
        CHECK(!ept_is_ram(&ept, limit));
        CHECK_EQ(ept_set_trapped(&ept, 6 * GiB, true), KSTATUS_SUCCESS);
        CHECK(!ept_is_ram(&ept, 6 * GiB));
        CHECK(ept_is_ram(&ept, 6 * GiB + PAGE_SIZE));
    }
}

// Bits 2:0 are the memory type (6, WB), 5:3 the walk length minus one, and 6 the
// accessed and dirty flags (off). SDM Vol. 3C, "Extended-Page-Table Pointer (EPTP)"
static void test_ept_pointer(void) {
    pagetable_t ept = new_ept(PAGE_SIZE_1G);
    CHECK_EQ(ept_pointer(&ept), POOL_BASE | 6 | (3 << 3));
}

int main(void) {
    test_identity_map();
    test_identity_map_2m();
    test_identity_map_46_bits();
    test_merges_runs();
    test_mtrrs_disabled();
    test_holes_at_the_edges();
    test_refuses();
    test_set_trapped();
    test_is_ram();
    test_ept_pointer();
    return test_result();
}
