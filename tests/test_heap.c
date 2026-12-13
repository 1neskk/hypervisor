#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "mm/heap.h"
#include "test.h"

#define REGION_PAGES 16

// The region under test is real memory, page aligned like the VMM pool the
// kernel hands the heap, and filled with a pattern so a heap that assumed
// zeroed memory, or wrote past what it was given, shows up.
static uint8_t *region;
static heap_t heap;
static uint64_t region_bytes;

// aligned_alloc() needs the size to be a multiple of the alignment.
static void heap_setup(uint64_t pages) {
    region_bytes = pages * PAGE_SIZE;
    free(region);
    region = aligned_alloc(PAGE_SIZE, region_bytes);
    memset(region, 0xA5, region_bytes);
    CHECK_EQ(heap_init(&heap, region, region_bytes), KSTATUS_SUCCESS);
}

static void heap_teardown(void) {
    free(region);
    region = nullptr;
}

// Walks the block list and checks that it still describes the region: every
// block inside it, sizes consistent, links symmetric, no block overlapping the
// next one. Returns the number of blocks. A lost link or a bad merge fails here.
static int check_blocks(const char *what) {
    const uint8_t *end = region + region_bytes;
    int blocks = 0;
    uint64_t free_bytes = 0;
    heap_block_t *block = heap.head;
    heap_block_t *prev = nullptr;

    CHECK(block);
    while (block) {
        const uint8_t *address = (const uint8_t *)block;
        CHECK(address >= region && address + HEAP_HEADER_SIZE <= end);
        CHECK_EQ((uintptr_t)block % HEAP_ALIGN, 0);
        CHECK_EQ(block->size % HEAP_ALIGN, 0);
        CHECK(address + HEAP_HEADER_SIZE + block->size <= end);
        CHECK_EQ(block->prev, prev);
        if (block->next) {
            CHECK((const uint8_t *)block->next >= address + HEAP_HEADER_SIZE + block->size);
            CHECK_EQ(block->next->prev, block);
        }
        // A free block in front of a free block would be one hole the allocator
        // should already have merged, so two free blocks may never be neighbours.
        // A free block behind a used one is normal: that is what a split leaves.
        CHECK(prev == nullptr || (prev->flags & HEAP_BLOCK_FREE) == 0
              || (block->flags & HEAP_BLOCK_FREE) == 0);

        if (block->flags & HEAP_BLOCK_FREE) {
            free_bytes += block->size;
        }
        prev = block;
        block = block->next;
        blocks++;
    }
    CHECK(blocks > 0);
    CHECK_EQ(free_bytes, heap_free_bytes(&heap));
    (void)what;
    return blocks;
}

static void *xalloc(uint64_t size) {
    void *ptr = nullptr;
    CHECK_EQ(heap_alloc(&heap, size, &ptr), KSTATUS_SUCCESS);
    CHECK(ptr);
    CHECK_EQ((uintptr_t)ptr % HEAP_ALIGN, 0);
    return ptr;
}

static void test_init(void) {
    heap_t h;
    uint8_t buffer[PAGE_SIZE * 2] __attribute__((aligned(PAGE_SIZE)));

    CHECK_EQ(heap_init(nullptr, buffer, PAGE_SIZE), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(heap_init(&h, nullptr, PAGE_SIZE), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(heap_init(&h, buffer + 16, PAGE_SIZE), KSTATUS_INVALID_ARGUMENT);   // unaligned base
    CHECK_EQ(heap_init(&h, buffer, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(heap_init(&h, buffer, PAGE_SIZE + 16), KSTATUS_INVALID_ARGUMENT);   // unaligned size
    CHECK_EQ(heap_init(&h, buffer, HEAP_HEADER_SIZE - 16), KSTATUS_INVALID_ARGUMENT); // too small

    CHECK_EQ(heap_init(&h, buffer, PAGE_SIZE), KSTATUS_SUCCESS);
    CHECK_EQ(h.head, (heap_block_t *)buffer);
    CHECK_EQ(h.head->size, PAGE_SIZE - HEAP_HEADER_SIZE);
    CHECK_EQ(h.head->flags, (uint64_t)HEAP_BLOCK_FREE);
    CHECK_EQ(h.head->next, NULL);
    CHECK_EQ(h.head->prev, NULL);
    CHECK_EQ(heap_free_bytes(&h), PAGE_SIZE - HEAP_HEADER_SIZE);
    CHECK_EQ(heap_free_bytes(nullptr), 0);
}

static void test_alloc_free(void) {
    heap_setup(REGION_PAGES);
    check_blocks("empty");

    void *a = xalloc(1);
    void *b = xalloc(HEAP_ALIGN);
    void *c = xalloc(1000);
    CHECK((uintptr_t)b - (uintptr_t)a >= HEAP_HEADER_SIZE + HEAP_ALIGN);

    // The payloads are all ours to write, and writing them leaves the others
    // and the headers alone.
    memset(a, 0x11, HEAP_ALIGN);
    memset(b, 0x22, HEAP_ALIGN);
    memset(c, 0x33, 1000);
    CHECK_EQ(((uint8_t *)a)[0], 0x11);
    CHECK_EQ(((uint8_t *)a)[15], 0x11);
    CHECK_EQ(((uint8_t *)b)[0], 0x22);
    CHECK_EQ(((uint8_t *)c)[999], 0x33);

    uint64_t before = heap_free_bytes(&heap);
    CHECK_EQ(heap_free(&heap, a), KSTATUS_SUCCESS);
    CHECK(heap_free_bytes(&heap) > before);
    CHECK_EQ(heap_free(&heap, b), KSTATUS_SUCCESS);
    CHECK_EQ(heap_free(&heap, c), KSTATUS_SUCCESS);

    // All three merged back into the block that was free before.
    CHECK_EQ(heap_free_bytes(&heap), region_bytes - HEAP_HEADER_SIZE);
    CHECK_EQ(check_blocks("freed"), 1);
    CHECK_EQ(heap.head->size, region_bytes - HEAP_HEADER_SIZE);

    heap_teardown();
}

static void test_refuses(void) {
    heap_setup(REGION_PAGES);
    void *a = xalloc(64);
    void *unused = nullptr;

    CHECK_EQ(heap_alloc(nullptr, 16, &unused), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(heap_alloc(&heap, 0, &unused), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(heap_alloc(&heap, 16, nullptr), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(heap_alloc(&heap, UINT64_MAX, &unused), KSTATUS_INVALID_ARGUMENT); // size + header wraps

    // Not pointers this heap handed out.
    CHECK_EQ(heap_free(&heap, nullptr), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(heap_free(&heap, region), KSTATUS_INVALID_ARGUMENT);                    // the header itself
    CHECK_EQ(heap_free(&heap, region + 8), KSTATUS_INVALID_ARGUMENT);                // unaligned
    CHECK_EQ(heap_free(&heap, region + region_bytes - 8), KSTATUS_INVALID_ARGUMENT); // outside
    CHECK_EQ(heap_free(&heap, (void *)(uintptr_t)0x1000), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(heap_free(&heap, a), KSTATUS_SUCCESS);
    CHECK_EQ(heap_free(&heap, a), KSTATUS_INVALID_ARGUMENT); // double free
    CHECK_EQ(heap_free_bytes(&heap), region_bytes - HEAP_HEADER_SIZE);

    heap_teardown();
}

// A pointer into the middle of a payload is not a payload, however much the
// 32 bytes in front of it look like a header. Freeing one has to be refused
// and leave everything as it was.
static void test_refuses_interior_pointers(void) {
    heap_setup(REGION_PAGES);
    uint8_t *a = xalloc(128);
    uint8_t *b = xalloc(64);
    CHECK_EQ(check_blocks("two blocks"), 3); // a, b and the free tail

    // A payload of zeros reads as a header with no links, size 0 and flags 0.
    memset(a, 0, 128);
    uint64_t free_before = heap_free_bytes(&heap);
    CHECK_EQ(heap_free(&heap, a + HEAP_HEADER_SIZE), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(heap_free(&heap, a + 64), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(heap_free(&heap, a + 112), KSTATUS_INVALID_ARGUMENT);

    // A payload that holds a convincing header, with links to real blocks.
    heap_block_t fake = {
        .next = (heap_block_t *)(b - HEAP_HEADER_SIZE),
        .prev = (heap_block_t *)(a - HEAP_HEADER_SIZE),
        .size = 32,
        .flags = 0,
    };
    memcpy(a + 16, &fake, sizeof fake);
    CHECK_EQ(heap_free(&heap, a + 16 + HEAP_HEADER_SIZE), KSTATUS_INVALID_ARGUMENT);

    // Nothing moved: not the free count, not the list, not a payload byte.
    CHECK_EQ(heap_free_bytes(&heap), free_before);
    CHECK_EQ(check_blocks("refused"), 3);
    CHECK_EQ(memcmp(a + 16, &fake, sizeof fake), 0);
    for (int i = 0; i < 128; i++) {
        if (i < 16 || i >= 16 + (int)sizeof fake) {
            CHECK_EQ(a[i], 0);
        }
    }

    CHECK_EQ(heap_free(&heap, a), KSTATUS_SUCCESS);
    CHECK_EQ(heap_free(&heap, b), KSTATUS_SUCCESS);
    CHECK_EQ(heap_free_bytes(&heap), region_bytes - HEAP_HEADER_SIZE);
    CHECK_EQ(check_blocks("emptied"), 1);

    heap_teardown();
}

static void test_exhaustion(void) {
    heap_setup(2);

    // Take everything there is, one 16-byte payload at a time, until the heap
    // says no; then give it all back.
    uint64_t live = 0;
    void *ptrs[4096];
    for (uint64_t i = 0; i < 4096; i++) {
        if (kstatus_failed(heap_alloc(&heap, HEAP_MIN_SIZE, &ptrs[i]))) {
            CHECK_EQ(heap_alloc(&heap, HEAP_MIN_SIZE, &ptrs[i]), KSTATUS_OUT_OF_MEMORY);
            break;
        }
        live++;
        check_blocks("exhausting");
    }
    CHECK(live > 0);
    CHECK_EQ(heap_free_bytes(&heap), 0);

    for (uint64_t i = 0; i < live; i++) {
        CHECK_EQ(heap_free(&heap, ptrs[i]), KSTATUS_SUCCESS);
    }
    CHECK_EQ(heap_free_bytes(&heap), region_bytes - HEAP_HEADER_SIZE);
    CHECK_EQ(check_blocks("emptied"), 1);

    heap_teardown();
}

static void test_reuses_the_hole(void) {
    heap_setup(REGION_PAGES);

    void *a = xalloc(PAGE_SIZE);
    void *b = xalloc(PAGE_SIZE);
    void *c = xalloc(PAGE_SIZE);
    CHECK_EQ(check_blocks("three pages"), 4); // the three plus the free tail

    // Freeing the middle one leaves it as the only hole big enough for a page.
    CHECK_EQ(heap_free(&heap, b), KSTATUS_SUCCESS);
    uint64_t hole = heap_free_bytes(&heap);

    void *reuse = xalloc(PAGE_SIZE);
    CHECK_EQ(reuse, b);
    CHECK_EQ(heap_free_bytes(&heap), hole - PAGE_SIZE);

    // Freeing all three merges everything back into one block.
    CHECK_EQ(heap_free(&heap, a), KSTATUS_SUCCESS);
    CHECK_EQ(heap_free(&heap, reuse), KSTATUS_SUCCESS);
    CHECK_EQ(heap_free(&heap, c), KSTATUS_SUCCESS);
    CHECK_EQ(heap_free_bytes(&heap), region_bytes - HEAP_HEADER_SIZE);
    CHECK_EQ(check_blocks("merged"), 1);

    heap_teardown();
}

static void test_no_overlaps(void) {
    heap_setup(REGION_PAGES);

    // Sizes in and out at random. Every live payload keeps its own bytes, so a
    // block list that lost a link, or a split that cut into a neighbour, fails
    // here instead of corrupting the test process.
    enum { LIVE = 32 };
    void *live[LIVE];
    uint64_t size[LIVE];
    uint8_t tag[LIVE];
    int count = 0;
    uint64_t seed = 0x12345678;

    for (int round = 0; round < 5000; round++) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        bool want_alloc = count == 0 || (seed >> 63);
        if (want_alloc && count < LIVE) {
            uint64_t want = HEAP_MIN_SIZE + (seed >> 20) % 512;
            void *ptr = nullptr;
            if (kstatus_succeeded(heap_alloc(&heap, want, &ptr))) {
                live[count] = ptr;
                size[count] = want;
                tag[count] = (uint8_t)(round + 1);
                memset(ptr, tag[count], want);
                count++;
            }
        } else {
            int victim = (int)((seed >> 16) % (unsigned)count);
            memset(live[victim], 0, size[victim]); // touch before freeing
            CHECK_EQ(heap_free(&heap, live[victim]), KSTATUS_SUCCESS);
            count--;
            live[victim] = live[count];
            size[victim] = size[count];
            tag[victim] = tag[count]; // the survivor moves down with its pointer
        }
    }

    for (int i = 0; i < count; i++) {
        for (uint64_t off = 0; off < size[i]; off++) {
            CHECK_EQ(((uint8_t *)live[i])[off], tag[i]);
        }
    }
    check_blocks("random");

    for (int i = 0; i < count; i++) {
        CHECK_EQ(heap_free(&heap, live[i]), KSTATUS_SUCCESS);
    }
    CHECK_EQ(heap_free_bytes(&heap), region_bytes - HEAP_HEADER_SIZE);
    CHECK_EQ(check_blocks("random emptied"), 1);

    heap_teardown();
}

int main(void) {
    test_init();
    test_alloc_free();
    test_refuses();
    test_refuses_interior_pointers();
    test_exhaustion();
    test_reuses_the_hole();
    test_no_overlaps();
    return test_result();
}