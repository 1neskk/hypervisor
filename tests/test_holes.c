#include <stdbool.h>
#include <stdint.h>
#include "mm/holes.h"
#include "mm/page.h"
#include "test.h"

#define MiB (1ull << 20)
#define TOP (UINT64_MAX & ~PAGE_MASK) // the last page of the address space

static void check_same(const phys_holes_t *a, const phys_holes_t *b) {
    CHECK_EQ(a->count, b->count);
    for (uint32_t i = 0; i < a->count; i++) {
        CHECK_EQ(a->hole[i].base, b->hole[i].base);
        CHECK_EQ(a->hole[i].size, b->hole[i].size);
    }
}

static void test_contain_and_edges(void) {
    phys_holes_t holes = {0};
    CHECK(!phys_holes_contain(&holes, 0));
    CHECK_EQ(phys_holes_next_edge(&holes, 0), UINT64_MAX);

    // Added out of order. The last two touch.
    CHECK_EQ(phys_holes_add(&holes, 8 * MiB, 2 * MiB), KSTATUS_SUCCESS);
    CHECK_EQ(phys_holes_add(&holes, 0x3000, PAGE_SIZE), KSTATUS_SUCCESS);
    CHECK_EQ(phys_holes_add(&holes, 10 * MiB, PAGE_SIZE), KSTATUS_SUCCESS);
    CHECK_EQ(holes.count, 3);

    CHECK(!phys_holes_contain(&holes, 0x2FFF));
    CHECK(phys_holes_contain(&holes, 0x3000));
    CHECK(phys_holes_contain(&holes, 0x3FFF));
    CHECK(!phys_holes_contain(&holes, 0x4000));
    CHECK(phys_holes_contain(&holes, 10 * MiB - 1));
    CHECK(phys_holes_contain(&holes, 10 * MiB));
    CHECK(!phys_holes_contain(&holes, 10 * MiB + PAGE_SIZE));
    CHECK(!phys_holes_contain(&holes, UINT64_MAX));

    // Always strictly above addr, so a walk from edge to edge ends.
    const uint64_t edges[] = {0x3000, 0x4000, 8 * MiB, 10 * MiB, 10 * MiB + PAGE_SIZE, UINT64_MAX};
    uint64_t at = 0;
    for (size_t i = 0; i < sizeof(edges) / sizeof(edges[0]); i++) {
        at = phys_holes_next_edge(&holes, at);
        CHECK_EQ(at, edges[i]);
    }
    CHECK_EQ(phys_holes_next_edge(&holes, 0x3800), 0x4000);
}

static void test_refuses(void) {
    phys_holes_t holes = {0};
    CHECK_EQ(phys_holes_add(&holes, 16 * MiB, 2 * MiB), KSTATUS_SUCCESS);
    const phys_holes_t before = holes;

    CHECK_EQ(phys_holes_add(nullptr, 0, PAGE_SIZE), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(phys_holes_add(&holes, 0x1800, PAGE_SIZE), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(phys_holes_add(&holes, 0x2000, PAGE_SIZE + 1), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(phys_holes_add(&holes, 0x2000, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(phys_holes_add(&holes, TOP, PAGE_SIZE), KSTATUS_INVALID_ARGUMENT); // ends at 2^64
    CHECK_EQ(phys_holes_add(&holes, PAGE_SIZE, TOP), KSTATUS_INVALID_ARGUMENT);

    // Overlaps from below, from above, inside, around, and the same range again.
    CHECK_EQ(phys_holes_add(&holes, 15 * MiB, MiB + PAGE_SIZE), KSTATUS_ALREADY_EXISTS);
    CHECK_EQ(phys_holes_add(&holes, 18 * MiB - PAGE_SIZE, MiB), KSTATUS_ALREADY_EXISTS);
    CHECK_EQ(phys_holes_add(&holes, 17 * MiB, PAGE_SIZE), KSTATUS_ALREADY_EXISTS);
    CHECK_EQ(phys_holes_add(&holes, 0, 64 * MiB), KSTATUS_ALREADY_EXISTS);
    CHECK_EQ(phys_holes_add(&holes, 16 * MiB, 2 * MiB), KSTATUS_ALREADY_EXISTS);
    check_same(&holes, &before);

    // Neighbors on both sides are fine.
    CHECK_EQ(phys_holes_add(&holes, 15 * MiB, MiB), KSTATUS_SUCCESS);
    CHECK_EQ(phys_holes_add(&holes, 18 * MiB, MiB), KSTATUS_SUCCESS);
}

static void test_full(void) {
    phys_holes_t holes = {0};
    for (uint64_t i = 0; i < PHYS_HOLES_MAX; i++) {
        CHECK_EQ(phys_holes_add(&holes, 2 * i * PAGE_SIZE, PAGE_SIZE), KSTATUS_SUCCESS);
    }
    const phys_holes_t before = holes;
    CHECK_EQ(phys_holes_add(&holes, 2 * PHYS_HOLES_MAX * PAGE_SIZE, PAGE_SIZE), KSTATUS_OUT_OF_MEMORY);
    check_same(&holes, &before);
}

int main(void) {
    test_contain_and_edges();
    test_refuses();
    test_full();
    return test_result();
}
