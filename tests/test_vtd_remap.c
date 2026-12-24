#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "mm/holes.h"
#include "mm/page.h"
#include "mm/pagetable.h"
#include "test.h"
#include "vtd/remap.h"

#define MiB (1ull << 20)
#define GiB (1ull << 30)

#define REG_WINDOW 0x1000ull

// CAP and ECAP as Linux printed them on the target, and as hvqemu's units have them.
#define GFX_VER 0x40u // the unit at 0xFED90000, for the iGPU
#define GFX_CAP  0x01C0000C40660462ull
#define GFX_ECAP 0x029A00F0505Eull
#define PCH_VER 0x50u // the unit at 0xFED91000, for everything else
#define PCH_CAP  0x00D2008C40660462ull
#define PCH_ECAP 0x00F050DAull
#define QEMU_VER 0x10u
#define QEMU_CAP  0x80D2008C222F0606ull
#define QEMU_ECAP 0x00F00F5Aull

static void test_caps_of_real_units(void) {
    vtd_caps_t caps;

    CHECK_EQ(vtd_caps_decode(GFX_VER, GFX_CAP, GFX_ECAP, REG_WINDOW, &caps), KSTATUS_SUCCESS);
    CHECK_EQ(caps.addr_bits, 39);
    CHECK_EQ(caps.max_page_size, PAGE_SIZE_1G);
    CHECK_EQ(caps.fault_offset, 0x400);
    CHECK_EQ(caps.fault_count, 1);
    CHECK_EQ(caps.iotlb_offset, 0x508);
    CHECK(caps.has_pmen);

    CHECK_EQ(vtd_caps_decode(PCH_VER, PCH_CAP, PCH_ECAP, REG_WINDOW, &caps), KSTATUS_SUCCESS);
    CHECK_EQ(caps.addr_bits, 39);
    CHECK_EQ(caps.max_page_size, PAGE_SIZE_1G);
    CHECK_EQ(caps.fault_offset, 0x400);
    CHECK_EQ(caps.fault_count, 1);
    CHECK_EQ(caps.iotlb_offset, 0x508);
    CHECK(caps.has_pmen);

    CHECK_EQ(vtd_caps_decode(QEMU_VER, QEMU_CAP, QEMU_ECAP, REG_WINDOW, &caps), KSTATUS_SUCCESS);
    CHECK_EQ(caps.addr_bits, 48);
    CHECK_EQ(caps.max_page_size, PAGE_SIZE_1G);
    CHECK_EQ(caps.fault_offset, 0x220);
    CHECK_EQ(caps.fault_count, 1);
    CHECK_EQ(caps.iotlb_offset, 0xF8);
    CHECK(!caps.has_pmen);
}

static void test_caps_variants(void) {
    vtd_caps_t caps;
    const uint64_t page_1g = 1ull << 35, page_2m = 1ull << 34;

    CHECK_EQ(vtd_caps_decode(PCH_VER, PCH_CAP & ~page_1g, PCH_ECAP, REG_WINDOW, &caps), KSTATUS_SUCCESS);
    CHECK_EQ(caps.max_page_size, PAGE_SIZE_2M);
    CHECK_EQ(vtd_caps_decode(PCH_VER, PCH_CAP & ~(page_1g | page_2m), PCH_ECAP, REG_WINDOW, &caps), KSTATUS_SUCCESS);
    CHECK_EQ(caps.max_page_size, PAGE_SIZE);

    // Either protected region brings the enable register.
    const uint64_t low = 1ull << 5, high = 1ull << 6;
    CHECK_EQ(vtd_caps_decode(PCH_VER, PCH_CAP & ~low, PCH_ECAP, REG_WINDOW, &caps), KSTATUS_SUCCESS);
    CHECK(caps.has_pmen);
    CHECK_EQ(vtd_caps_decode(PCH_VER, PCH_CAP & ~high, PCH_ECAP, REG_WINDOW, &caps), KSTATUS_SUCCESS);
    CHECK(caps.has_pmen);

    // 192 records from 0x400 end exactly at the window's end, and 193 don't fit.
    const uint64_t records_192 = PCH_CAP | 191ull << 40;
    CHECK_EQ(vtd_caps_decode(PCH_VER, records_192, PCH_ECAP, REG_WINDOW, &caps), KSTATUS_SUCCESS);
    CHECK_EQ(caps.fault_count, 192);
    const uint64_t records_193 = PCH_CAP | 192ull << 40;
    CHECK_EQ(vtd_caps_decode(PCH_VER, records_193, PCH_ECAP, REG_WINDOW, &caps), KSTATUS_NOT_SUPPORTED);
}

static void test_caps_refuses(void) {
    const vtd_caps_t untouched = {.addr_bits = 77};
    const struct {
        uint32_t ver;
        uint64_t cap;
        uint64_t ecap;
        uint64_t reg_size;
    } bad[] = {
        {0x60, PCH_CAP, PCH_ECAP, REG_WINDOW},                         // ignores register-based invalidation
        {PCH_VER, PCH_CAP & ~(1ull << 10), PCH_ECAP, REG_WINDOW},      // no 4-level tables
        {PCH_VER, PCH_CAP | 1ull << 4, PCH_ECAP, REG_WINDOW},          // RWBF
        {PCH_VER, PCH_CAP | 1ull << 7, PCH_ECAP, REG_WINDOW},          // CM
        {PCH_VER, PCH_CAP, PCH_ECAP, 0x50F},                           // the IOTLB register ends at 0x510
        {PCH_VER, PCH_CAP, 0x3FFull << 8, REG_WINDOW},                 // and at 0x4000
        {PCH_VER, PCH_CAP | 0x3FFull << 24, PCH_ECAP, REG_WINDOW},     // fault records at 0x3FF0
        {PCH_VER, PCH_CAP, PCH_ECAP, 0},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        vtd_caps_t caps = untouched;
        CHECK_EQ(vtd_caps_decode(bad[i].ver, bad[i].cap, bad[i].ecap, bad[i].reg_size, &caps), KSTATUS_NOT_SUPPORTED);
        CHECK_EQ(caps.addr_bits, untouched.addr_bits);
    }
    CHECK_EQ(vtd_caps_decode(PCH_VER, PCH_CAP, PCH_ECAP, REG_WINDOW, nullptr), KSTATUS_INVALID_ARGUMENT);

    vtd_caps_t caps;
    CHECK_EQ(vtd_caps_decode(PCH_VER, PCH_CAP, PCH_ECAP, 0x510, &caps), KSTATUS_SUCCESS);
}

// A domain is a few dozen tables at most: 1 GiB pages, plus tables at the edges.
#define ARENA_PAGES 64
#define ARENA_PHYS  0x40000000ull

static _Alignas(PAGE_SIZE) uint8_t arena[ARENA_PAGES][PAGE_SIZE];
static uint32_t arena_used;
static uint32_t arena_limit;

static kstatus_t arena_alloc(uint64_t *phys) {
    if (arena_used == arena_limit) {
        return KSTATUS_OUT_OF_MEMORY;
    }
    *phys = ARENA_PHYS + arena_used * PAGE_SIZE;
    memset(arena[arena_used++], 0, PAGE_SIZE);
    return KSTATUS_SUCCESS;
}

static void *arena_virt(uint64_t phys) {
    return arena[(phys - ARENA_PHYS) / PAGE_SIZE];
}

static pagetable_t new_tree(const pt_format_t *format, uint64_t max_page_size) {
    arena_used = 0;
    arena_limit = ARENA_PAGES;
    pagetable_t pt;
    CHECK_EQ(pagetable_new(&pt, format, arena_alloc, arena_virt, max_page_size), KSTATUS_SUCCESS);
    return pt;
}

// Sums the leaves of a table that maps [base, base + 512 << shift). Every leaf is
// an identity map with R and no other bit, plus W outside read_only.
static uint64_t sum_leaves(const uint64_t *table, int shift, uint64_t base, phys_hole_t read_only) {
    uint64_t mapped = 0;
    for (uint64_t i = 0; i < 512; i++) {
        uint64_t entry = table[i];
        uint64_t start = base + (i << shift);
        if (entry == 0) {
            continue;
        }
        if (shift == 12 || (entry & PTE_HUGE)) {
            uint64_t rights = start - read_only.base < read_only.size ? 0x1 : 0x3;
            CHECK_EQ(entry, start | rights | (shift == 12 ? 0 : PTE_HUGE));
            mapped += 1ull << shift;
        } else {
            CHECK_EQ(entry & ~PTE_ADDR_MASK, 0x3);
            mapped += sum_leaves(arena_virt(entry & PTE_ADDR_MASK), shift - 9, start, read_only);
        }
    }
    return mapped;
}

// What a device may do at addr: R in bit 0 and W in bit 1, which every entry on the
// walk has to allow. 0 if nothing is mapped.
static uint64_t rights_at(const pagetable_t *domain, uint64_t addr) {
    const uint64_t *table = domain->root;
    uint64_t rights = 0x3;
    for (int shift = 39;; shift -= 9) {
        uint64_t entry = table[(addr >> shift) & 511];
        rights &= entry;
        if (rights == 0 || shift == 12 || (entry & PTE_HUGE)) {
            return rights;
        }
        table = arena_virt(entry & PTE_ADDR_MASK);
    }
}

static bool is_mapped(const pagetable_t *domain, uint64_t addr) {
    uint64_t phys, size;
    kstatus_t status = pagetable_translate(domain, addr, &phys, &size);
    CHECK(status == KSTATUS_SUCCESS || status == KSTATUS_NOT_FOUND);
    if (status != KSTATUS_SUCCESS) {
        return false;
    }
    CHECK_EQ(phys, addr);
    return true;
}

// The target's reach, and holes like its own: the pool, the kernel image, and the
// two units' windows.
static void test_domain(void) {
    const phys_holes_t holes = {4, {
        {0x200000000, 64 * MiB},
        {0x6A001000, 3 * PAGE_SIZE},
        {0xFED90000, PAGE_SIZE},
        {0xFED91000, PAGE_SIZE},
    }};
    const uint64_t limit = 1ull << 39;
    const uint64_t left_out = 64 * MiB + 5 * PAGE_SIZE + MiB; // the last is the interrupt range

    const uint64_t page_sizes[] = {PAGE_SIZE_1G, PAGE_SIZE_2M};
    for (size_t i = 0; i < 2; i++) {
        // With 2 MiB pages, 512 GiB takes one table per GiB, so map less of it.
        uint64_t end = i == 0 ? limit : 16 * GiB;
        pagetable_t domain = new_tree(&pt_format_vtd, page_sizes[i]);
        CHECK_EQ(vtd_map_domain(&domain, end, &holes), KSTATUS_SUCCESS);
        CHECK_EQ(sum_leaves(domain.root, 39, 0, (phys_hole_t){0}), end - left_out);

        CHECK(is_mapped(&domain, 0));
        CHECK(is_mapped(&domain, end - 1));
        CHECK(is_mapped(&domain, 0x200000000 - 1));
        CHECK(!is_mapped(&domain, 0x200000000));
        CHECK(!is_mapped(&domain, 0x200001000));
        CHECK(!is_mapped(&domain, 0x203FFFFFF));
        CHECK(is_mapped(&domain, 0x204000000));
        CHECK(is_mapped(&domain, 0x6A000FFF));
        CHECK(!is_mapped(&domain, 0x6A001000));
        CHECK(!is_mapped(&domain, 0x6A003FFF));
        CHECK(is_mapped(&domain, 0x6A004000));
        CHECK(is_mapped(&domain, 0xFED8FFFF));
        CHECK(!is_mapped(&domain, 0xFED90000));
        CHECK(!is_mapped(&domain, 0xFED91FFF));
        CHECK(is_mapped(&domain, 0xFED92000));
        CHECK(is_mapped(&domain, 0xFEDFFFFF));
        CHECK(!is_mapped(&domain, 0xFEE00000));
        CHECK(!is_mapped(&domain, 0xFEEFFFFF));
        CHECK(is_mapped(&domain, 0xFEF00000));
    }
    CHECK_EQ(holes.count, 4); // the interrupt range went into a copy
}

static void test_domain_refuses(void) {
    const phys_holes_t none = {0};
    pagetable_t domain = new_tree(&pt_format_vtd, PAGE_SIZE_1G);
    CHECK_EQ(vtd_map_domain(nullptr, GiB, &none), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(vtd_map_domain(&domain, GiB, nullptr), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(vtd_map_domain(&domain, 0, &none), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(vtd_map_domain(&domain, GiB + 1, &none), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(arena_used, 1);

    // The VMM's memory can't be in the interrupt range.
    const phys_holes_t in_range = {1, {{0xFEE00000, PAGE_SIZE}}};
    CHECK_EQ(vtd_map_domain(&domain, GiB, &in_range), KSTATUS_ALREADY_EXISTS);

    // Table memory runs out partway.
    arena_limit = 3;
    CHECK_EQ(vtd_map_domain(&domain, 8 * GiB, &none), KSTATUS_OUT_OF_MEMORY);

    pagetable_t ept = new_tree(&pt_format_ept, PAGE_SIZE_1G);
    CHECK_EQ(vtd_map_domain(&ept, GiB, &none), KSTATUS_INVALID_ARGUMENT);
}

// The target's log ring: a header page and 1 MiB of text at 8 GiB.
#define RING_PHYS 0x200000000ull
#define RING_SIZE 0x101000ull
#define RING_END  (RING_PHYS + RING_SIZE)

static void test_log_reader(void) {
    const phys_holes_t holes = {5, {
        {0x204000000, 64 * MiB},
        {RING_PHYS, RING_SIZE},
        {0x6A001000, 3 * PAGE_SIZE},
        {0xFED90000, PAGE_SIZE},
        {0xFED91000, PAGE_SIZE},
    }};
    const phys_hole_t ring = {RING_PHYS, RING_SIZE};
    const uint64_t left_out = 64 * MiB + 5 * PAGE_SIZE + MiB; // the ring is mapped

    const uint64_t page_sizes[] = {PAGE_SIZE_1G, PAGE_SIZE_2M};
    for (size_t i = 0; i < 2; i++) {
        uint64_t end = i == 0 ? 1ull << 39 : 16 * GiB;
        pagetable_t domain = new_tree(&pt_format_vtd, page_sizes[i]);
        CHECK_EQ(vtd_map_log_reader(&domain, end, &holes, RING_PHYS, RING_SIZE), KSTATUS_SUCCESS);
        CHECK_EQ(sum_leaves(domain.root, 39, 0, ring), end - left_out);

        CHECK_EQ(rights_at(&domain, RING_PHYS - 1), 0x3);
        for (uint64_t page = RING_PHYS; page < RING_END; page += PAGE_SIZE) {
            CHECK_EQ(rights_at(&domain, page), 0x1);
        }
        CHECK_EQ(rights_at(&domain, RING_END), 0x3);

        CHECK_EQ(rights_at(&domain, 0), 0x3);
        CHECK_EQ(rights_at(&domain, end - 1), 0x3);
        CHECK_EQ(rights_at(&domain, 0x203FFFFFF), 0x3);
        CHECK_EQ(rights_at(&domain, 0x204000000), 0);
        CHECK_EQ(rights_at(&domain, 0x207FFFFFF), 0);
        CHECK_EQ(rights_at(&domain, 0x208000000), 0x3);
        CHECK_EQ(rights_at(&domain, 0x6A000FFF), 0x3);
        CHECK_EQ(rights_at(&domain, 0x6A001000), 0);
        CHECK_EQ(rights_at(&domain, 0x6A003FFF), 0);
        CHECK_EQ(rights_at(&domain, 0x6A004000), 0x3);
        CHECK_EQ(rights_at(&domain, 0xFED8FFFF), 0x3);
        CHECK_EQ(rights_at(&domain, 0xFED90000), 0);
        CHECK_EQ(rights_at(&domain, 0xFED91FFF), 0);
        CHECK_EQ(rights_at(&domain, 0xFED92000), 0x3);
        CHECK_EQ(rights_at(&domain, 0xFEDFFFFF), 0x3);
        CHECK_EQ(rights_at(&domain, 0xFEE00000), 0);
        CHECK_EQ(rights_at(&domain, 0xFEEFFFFF), 0);
        CHECK_EQ(rights_at(&domain, 0xFEF00000), 0x3);
    }

    // The VMM's other blocks can touch the ring on both sides.
    const phys_holes_t touching = {3, {
        {RING_PHYS - PAGE_SIZE, PAGE_SIZE},
        {RING_PHYS, RING_SIZE},
        {RING_END, PAGE_SIZE},
    }};
    pagetable_t domain = new_tree(&pt_format_vtd, PAGE_SIZE_1G);
    CHECK_EQ(vtd_map_log_reader(&domain, 16 * GiB, &touching, RING_PHYS, RING_SIZE), KSTATUS_SUCCESS);
    CHECK_EQ(sum_leaves(domain.root, 39, 0, ring), 16 * GiB - 2 * PAGE_SIZE - MiB);
    CHECK_EQ(rights_at(&domain, RING_PHYS - 1), 0);
    CHECK_EQ(rights_at(&domain, RING_PHYS), 0x1);
    CHECK_EQ(rights_at(&domain, RING_END - 1), 0x1);
    CHECK_EQ(rights_at(&domain, RING_END), 0);
}

static void test_log_reader_refuses(void) {
    // Guest 0 could reach a ring that isn't a hole, or that sticks out of one.
    const phys_holes_t no_ring = {1, {{0x6A001000, 3 * PAGE_SIZE}}};
    pagetable_t domain = new_tree(&pt_format_vtd, PAGE_SIZE_1G);
    CHECK_EQ(vtd_map_log_reader(&domain, 16 * GiB, &no_ring, RING_PHYS, RING_SIZE), KSTATUS_ALREADY_EXISTS);
    const phys_holes_t short_hole = {1, {{RING_PHYS, RING_SIZE - PAGE_SIZE}}};
    domain = new_tree(&pt_format_vtd, PAGE_SIZE_1G);
    CHECK_EQ(vtd_map_log_reader(&domain, 16 * GiB, &short_hole, RING_PHYS, RING_SIZE), KSTATUS_ALREADY_EXISTS);

    // Table memory runs out in guest 0's part.
    const phys_holes_t whole_gib = {2, {{RING_PHYS, RING_SIZE}, {RING_END, GiB - RING_SIZE}}};
    domain = new_tree(&pt_format_vtd, PAGE_SIZE_1G);
    arena_limit = 1;
    CHECK_EQ(vtd_map_log_reader(&domain, 16 * GiB, &whole_gib, RING_PHYS, RING_SIZE), KSTATUS_OUT_OF_MEMORY);

    // And in the ring's, where nothing else in its GiB is mapped, so it needs two more.
    domain = new_tree(&pt_format_vtd, PAGE_SIZE_1G);
    CHECK_EQ(vtd_map_domain(&domain, 16 * GiB, &whole_gib), KSTATUS_SUCCESS);
    uint32_t without_ring = arena_used;
    for (uint32_t extra = 0; extra <= 2; extra++) {
        domain = new_tree(&pt_format_vtd, PAGE_SIZE_1G);
        arena_limit = without_ring + extra;
        CHECK_EQ(vtd_map_log_reader(&domain, 16 * GiB, &whole_gib, RING_PHYS, RING_SIZE),
                 extra < 2 ? KSTATUS_OUT_OF_MEMORY : KSTATUS_SUCCESS);
    }
}

static void test_fill_tables(void) {
    static vtd_entry_t root[VTD_TABLE_ENTRIES], context[VTD_TABLE_ENTRIES];
    memset(root, 0xFF, sizeof root);
    memset(context, 0xFF, sizeof context);
    vtd_fill_tables(root, context, 0x123456000, 0x7ABCDE000);
    for (uint32_t i = 0; i < VTD_TABLE_ENTRIES; i++) {
        CHECK_EQ(root[i].low, 0x123456001);
        CHECK_EQ(root[i].high, 0);
        CHECK_EQ(context[i].low, 0x7ABCDE001); // P, no FPD, TT = 00
        CHECK_EQ(context[i].high, 0x102);      // AW = 010b, domain 1
    }
}

static void test_move_device(void) {
    static vtd_entry_t root[VTD_TABLE_ENTRIES], shared[VTD_TABLE_ENTRIES], context[VTD_TABLE_ENTRIES];
    const struct {
        uint16_t source;
        uint32_t bus;
        uint32_t entry; // device in bits 7:3, function in 2:0
    } devices[] = {
        {0x0700, 0x07, 0x00}, // 07:00.0
        {0x3AFD, 0x3A, 0xFD}, // 3a:1f.5
    };
    for (size_t d = 0; d < sizeof(devices) / sizeof(devices[0]); d++) {
        // No two entries are alike, so one that ends up elsewhere shows.
        for (uint64_t i = 0; i < VTD_TABLE_ENTRIES; i++) {
            root[i] = (vtd_entry_t){0x100000001 + i * PAGE_SIZE, 0};
            shared[i] = (vtd_entry_t){0x7ABCDE001, 0x1002 + (i << 8)};
        }
        memset(context, 0xFF, sizeof context);

        vtd_move_device(root, shared, context, 0x234567000, devices[d].source, VTD_DOMAIN_LOG_READER, 0x345678000);
        for (uint64_t i = 0; i < VTD_TABLE_ENTRIES; i++) {
            CHECK_EQ(root[i].low, i == devices[d].bus ? 0x234567001 : 0x100000001 + i * PAGE_SIZE);
            CHECK_EQ(root[i].high, 0);
            CHECK_EQ(shared[i].low, 0x7ABCDE001);
            CHECK_EQ(shared[i].high, 0x1002 + (i << 8));
            CHECK_EQ(context[i].low, i == devices[d].entry ? 0x345678001 : 0x7ABCDE001);
            CHECK_EQ(context[i].high, i == devices[d].entry ? 0x202 : 0x1002 + (i << 8)); // AW = 010b, domain 2
        }
    }
}

static void test_decode_fault(void) {
    // A write by 02:1f.3: F and FR = 5 in the top qword, SID in its low word.
    vtd_fault_t fault = vtd_decode_fault(0x200001000, 1ull << 63 | 5ull << 32 | 0x02FB);
    CHECK_EQ(fault.addr, 0x200001000);
    CHECK_EQ(fault.source, 0x02FB);
    CHECK_EQ(fault.reason, 5);
    CHECK(!fault.read);

    // T1, bit 126, is a read. T2, bit 92, with it is an atomic, which also reads.
    CHECK(vtd_decode_fault(0, 1ull << 62).read);
    CHECK(vtd_decode_fault(0, 1ull << 62 | 1ull << 28).read);

    // The PASID and the low 12 bits of FI's qword don't leak in.
    fault = vtd_decode_fault(0xFEDCBA9876543FFF, 1ull << 62 | 0xFFFFFull << 40 | 6ull << 32 | 0x0010);
    CHECK_EQ(fault.addr, 0xFEDCBA9876543000);
    CHECK_EQ(fault.source, 0x0010);
    CHECK_EQ(fault.reason, 6);
    CHECK(fault.read);
}

static void test_fault_text(void) {
    CHECK(strcmp(vtd_fault_text(0x05), "write not permitted") == 0);
    CHECK(strcmp(vtd_fault_text(0x06), "read not permitted") == 0);
    for (uint8_t reason = 0x01; reason <= 0x0E; reason++) {
        CHECK(vtd_fault_text(reason) != nullptr);
    }
    CHECK(vtd_fault_text(0x31) != nullptr);
    CHECK(vtd_fault_text(0x00) == nullptr);
    CHECK(vtd_fault_text(0x0F) == nullptr);
    CHECK(vtd_fault_text(0xFF) == nullptr);
}

// Feeds count equal faults and returns how many were worth a line.
static uint32_t lines(vtd_fault_log_t *log, uint16_t source, uint8_t reason, uint32_t count) {
    uint32_t logged = 0;
    for (uint32_t i = 0; i < count; i++) {
        const vtd_fault_t fault = {.addr = i * PAGE_SIZE, .source = source, .reason = reason};
        logged += vtd_fault_worth_logging(log, &fault);
    }
    return logged;
}

static void test_fault_filter(void) {
    vtd_fault_log_t log = {0};
    CHECK_EQ(lines(&log, 0x10, 5, 1), 1); // new
    CHECK_EQ(log.repeats, 1);
    CHECK_EQ(lines(&log, 0x10, 5, 1), 1); // the 2nd
    CHECK_EQ(lines(&log, 0x10, 5, 1), 0); // the 3rd
    CHECK_EQ(lines(&log, 0x10, 5, 1), 1); // the 4th
    CHECK_EQ(lines(&log, 0x10, 5, 1020), 8); // 8, 16 ... 1024
    CHECK_EQ(log.repeats, 1024);

    CHECK_EQ(lines(&log, 0x10, 6, 1), 1); // another reason
    CHECK_EQ(log.repeats, 1);
    CHECK_EQ(lines(&log, 0x18, 6, 1), 1); // another source
    CHECK_EQ(lines(&log, 0x10, 5, 1), 1); // the first again

    // Source 00:00.0 and reason 0 are what a zeroed log holds, and still new.
    vtd_fault_log_t fresh = {0};
    CHECK_EQ(lines(&fresh, 0, 0, 1), 1);
    CHECK_EQ(fresh.repeats, 1);

    uint32_t logged = 0;
    for (uint32_t i = 0; i < 1024; i++) {
        logged += vtd_overflow_worth_logging(&fresh);
    }
    CHECK_EQ(logged, 11); // 1, 2, 4 ... 1024
    CHECK_EQ(fresh.overflows, 1024);
    CHECK_EQ(fresh.repeats, 1);
}

int main(void) {
    test_caps_of_real_units();
    test_caps_variants();
    test_caps_refuses();
    test_domain();
    test_domain_refuses();
    test_log_reader();
    test_log_reader_refuses();
    test_fill_tables();
    test_move_device();
    test_decode_fault();
    test_fault_text();
    test_fault_filter();
    return test_result();
}
