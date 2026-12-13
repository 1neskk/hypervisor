#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "mm/frame_alloc.h"
#include "test.h"

// Fake physical bases. Neither is 2 MiB aligned, so aligned requests have to
// align the physical address, not the frame index.
#define BASE      0x100003000ull
#define BASE_HIGH 0x7FFF5000ull

// A pool under test. Only the bitmap is backed by real memory, and exactly
// as much of it as the bitmap frames: the allocator must never touch the
// frames it hands out, and ASan flags any write past the bitmap.
typedef struct {
    frame_alloc_t fa;
    void *mem;
} pool_t;

static uint64_t bitmap_frames_for(uint64_t frames) {
    uint64_t bytes = (frames + 63) / 64 * sizeof(uint64_t);
    return (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
}

static void *bitmap_mem(uint64_t frames) {
    size_t size = bitmap_frames_for(frames) * PAGE_SIZE;
    void *mem = aligned_alloc(PAGE_SIZE, size);
    memset(mem, 0xA5, size); // init must not rely on zeroed memory
    return mem;
}

static pool_t pool_create(uint64_t base, uint64_t frames) {
    pool_t pool = {.mem = bitmap_mem(frames)};
    CHECK_EQ(frame_alloc_init(&pool.fa, base, frames * PAGE_SIZE, pool.mem), KSTATUS_SUCCESS);
    return pool;
}

static void pool_destroy(pool_t *pool) {
    free(pool->mem);
}

static bool is_set(const frame_alloc_t *fa, uint64_t frame) {
    return fa->bitmap[frame / 64] >> (frame % 64) & 1;
}

static uint64_t frame_phys(const frame_alloc_t *fa, uint64_t frame) {
    return fa->base_phys + frame * PAGE_SIZE;
}

static uint64_t alloc_one(frame_alloc_t *fa) {
    uint64_t phys = 0;
    CHECK_EQ(frame_alloc(fa, 1, PAGE_SIZE, &phys), KSTATUS_SUCCESS);
    return phys;
}

static void test_init_rejects_bad_pools(void) {
    frame_alloc_t fa;
    void *mem = bitmap_mem(16);

    CHECK_EQ(frame_alloc_init(nullptr, BASE, 16 * PAGE_SIZE, mem), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_alloc_init(&fa, BASE, 16 * PAGE_SIZE, nullptr), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_alloc_init(&fa, BASE + 1, 16 * PAGE_SIZE, mem), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_alloc_init(&fa, BASE, 16 * PAGE_SIZE + 1, mem), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_alloc_init(&fa, BASE, 16 * PAGE_SIZE, (char *)mem + 8), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_alloc_init(&fa, 0xFFFFFFFFFFFFE000, 4 * PAGE_SIZE, mem), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_alloc_init(&fa, BASE, 0, mem), KSTATUS_INVALID_ARGUMENT);
    // One frame is all bitmap, with nothing left to hand out.
    CHECK_EQ(frame_alloc_init(&fa, BASE, PAGE_SIZE, mem), KSTATUS_INVALID_ARGUMENT);

    CHECK_EQ(frame_alloc_init(&fa, BASE, 2 * PAGE_SIZE, mem), KSTATUS_SUCCESS);
    CHECK_EQ(fa.free_frames, 1);

    free(mem);
}

static void test_init_reserves_bitmap_and_tail(void) {
    pool_t pool = pool_create(BASE, 100);
    frame_alloc_t *fa = &pool.fa;

    CHECK_EQ(fa->frame_count, 100);
    CHECK_EQ(fa->bitmap_frames, 1);
    CHECK_EQ(fa->free_frames, 99);
    CHECK(is_set(fa, 0));
    for (uint64_t frame = 1; frame < 100; frame++) {
        CHECK(!is_set(fa, frame));
    }
    // Bits 100..127 exist in the last word but name no frame.
    for (uint64_t bit = 100; bit < 128; bit++) {
        CHECK(is_set(fa, bit));
    }
    CHECK_EQ(alloc_one(fa), BASE + PAGE_SIZE);

    pool_destroy(&pool);
}

static void test_init_multi_frame_bitmap(void) {
    // 32769 frames need 513 bitmap words, 4104 bytes: two frames.
    pool_t pool = pool_create(BASE, 32769);
    CHECK_EQ(pool.fa.bitmap_frames, 2);
    CHECK_EQ(pool.fa.free_frames, 32767);
    CHECK_EQ(alloc_one(&pool.fa), BASE + 2 * PAGE_SIZE);
    pool_destroy(&pool);
}

static void test_alloc_rejects_bad_requests(void) {
    pool_t pool = pool_create(BASE, 100);
    frame_alloc_t *fa = &pool.fa;
    uint64_t phys;

    CHECK_EQ(frame_alloc(nullptr, 1, PAGE_SIZE, &phys), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_alloc(fa, 1, PAGE_SIZE, nullptr), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_alloc(fa, 0, PAGE_SIZE, &phys), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_alloc(fa, 1, 0, &phys), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_alloc(fa, 1, PAGE_SIZE / 2, &phys), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_alloc(fa, 1, 3 * PAGE_SIZE, &phys), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_alloc(fa, 100, PAGE_SIZE, &phys), KSTATUS_OUT_OF_MEMORY);
    CHECK_EQ(frame_alloc(fa, 1, 1ull << 63, &phys), KSTATUS_OUT_OF_MEMORY);
    CHECK_EQ(fa->free_frames, 99);

    pool_destroy(&pool);
}

static void test_single_frames_until_empty(void) {
    pool_t pool = pool_create(BASE, 100);
    frame_alloc_t *fa = &pool.fa;

    for (uint64_t frame = 1; frame < 100; frame++) {
        CHECK_EQ(alloc_one(fa), frame_phys(fa, frame));
    }
    CHECK_EQ(fa->free_frames, 0);

    uint64_t phys;
    CHECK_EQ(frame_alloc(fa, 1, PAGE_SIZE, &phys), KSTATUS_OUT_OF_MEMORY);

    pool_destroy(&pool);
}

static void test_first_fit_reuses_lowest_hole(void) {
    pool_t pool = pool_create(BASE, 100);
    frame_alloc_t *fa = &pool.fa;

    for (int i = 0; i < 10; i++) {
        alloc_one(fa);
    }
    CHECK_EQ(frame_free(fa, frame_phys(fa, 7), 1), KSTATUS_SUCCESS);
    CHECK_EQ(frame_free(fa, frame_phys(fa, 3), 1), KSTATUS_SUCCESS);

    CHECK_EQ(alloc_one(fa), frame_phys(fa, 3));
    CHECK_EQ(alloc_one(fa), frame_phys(fa, 7));
    CHECK_EQ(alloc_one(fa), frame_phys(fa, 11));

    pool_destroy(&pool);
}

static void test_aligned_runs(void) {
    pool_t pool = pool_create(BASE, 2048); // 8 MiB from 0x100003000
    frame_alloc_t *fa = &pool.fa;
    uint64_t phys;

    CHECK_EQ(frame_alloc(fa, 512, PAGE_SIZE_2M, &phys), KSTATUS_SUCCESS);
    CHECK_EQ(phys, 0x100200000); // the first 2 MiB boundary in the pool

    // Lower frames are still free for unaligned requests.
    CHECK_EQ(alloc_one(fa), BASE + PAGE_SIZE);

    // 16 KiB aligned: frame 2 (0x100005000) is free but misaligned.
    CHECK_EQ(frame_alloc(fa, 3, 0x4000, &phys), KSTATUS_SUCCESS);
    CHECK_EQ(phys, 0x100008000);

    // The next 2 MiB boundary, past the first block.
    CHECK_EQ(frame_alloc(fa, 1, PAGE_SIZE_2M, &phys), KSTATUS_SUCCESS);
    CHECK_EQ(phys, 0x100400000);

    pool_destroy(&pool);
}

static void test_runs_need_contiguous_frames(void) {
    pool_t pool = pool_create(BASE, 100);
    frame_alloc_t *fa = &pool.fa;
    uint64_t phys;

    for (uint64_t frame = 1; frame < 100; frame++) {
        alloc_one(fa);
    }
    // Free every other frame: 50 free frames, no two adjacent.
    for (uint64_t frame = 1; frame < 100; frame += 2) {
        CHECK_EQ(frame_free(fa, frame_phys(fa, frame), 1), KSTATUS_SUCCESS);
    }
    CHECK_EQ(fa->free_frames, 50);
    CHECK_EQ(frame_alloc(fa, 2, PAGE_SIZE, &phys), KSTATUS_OUT_OF_MEMORY);

    // Freeing frame 40 joins 39, 40 and 41.
    CHECK_EQ(frame_free(fa, frame_phys(fa, 40), 1), KSTATUS_SUCCESS);
    CHECK_EQ(frame_alloc(fa, 3, PAGE_SIZE, &phys), KSTATUS_SUCCESS);
    CHECK_EQ(phys, frame_phys(fa, 39));

    pool_destroy(&pool);
}

static void test_free_rejects_bad_ranges(void) {
    pool_t pool = pool_create(BASE, 100);
    frame_alloc_t *fa = &pool.fa;
    uint64_t run;
    CHECK_EQ(frame_alloc(fa, 99, PAGE_SIZE, &run), KSTATUS_SUCCESS);

    CHECK_EQ(frame_free(nullptr, run, 1), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_free(fa, run, 0), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_free(fa, run + 1, 1), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(frame_free(fa, BASE, 1), KSTATUS_INVALID_ARGUMENT);              // the bitmap
    CHECK_EQ(frame_free(fa, BASE - PAGE_SIZE, 1), KSTATUS_INVALID_ARGUMENT);  // below the pool
    CHECK_EQ(frame_free(fa, frame_phys(fa, 100), 1), KSTATUS_INVALID_ARGUMENT); // past the end
    CHECK_EQ(frame_free(fa, frame_phys(fa, 99), 2), KSTATUS_INVALID_ARGUMENT);  // runs past the end
    CHECK_EQ(frame_free(fa, frame_phys(fa, 99), UINT64_MAX), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(fa->free_frames, 0);

    pool_destroy(&pool);
}

static void test_double_free_changes_nothing(void) {
    pool_t pool = pool_create(BASE, 100);
    frame_alloc_t *fa = &pool.fa;

    uint64_t phys = alloc_one(fa);
    CHECK_EQ(frame_free(fa, phys, 1), KSTATUS_SUCCESS);
    CHECK_EQ(frame_free(fa, phys, 1), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(fa->free_frames, 99);

    // A range that is only partly allocated is rejected as a whole.
    uint64_t run;
    CHECK_EQ(frame_alloc(fa, 4, PAGE_SIZE, &run), KSTATUS_SUCCESS);
    CHECK_EQ(frame_free(fa, run, 2), KSTATUS_SUCCESS);
    uint64_t snapshot[2];
    memcpy(snapshot, fa->bitmap, sizeof(snapshot));
    CHECK_EQ(frame_free(fa, run, 4), KSTATUS_INVALID_ARGUMENT);
    CHECK(memcmp(snapshot, fa->bitmap, sizeof(snapshot)) == 0);
    CHECK_EQ(fa->free_frames, 97);
    CHECK_EQ(frame_free(fa, run + 2 * PAGE_SIZE, 2), KSTATUS_SUCCESS);
    CHECK_EQ(fa->free_frames, 99);

    pool_destroy(&pool);
}

// Randomized stress test against a model: one owner slot per frame. Checks
// that allocations never overlap, respect alignment, and are exactly the
// lowest fitting run (first fit); that bad frees change nothing; and that
// the bitmap matches the model throughout.

#define STRESS_FRAMES 1000 // not a multiple of 64, so the tail bits matter
#define STRESS_STEPS  100000

typedef struct {
    uint64_t first;
    uint64_t count;
} live_t;

static uint64_t rng_state = 0x9E3779B97F4A7C15;

static uint64_t rng(void) {
    // xorshift64*: deterministic, so a failure reproduces.
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 0x2545F4914F6CDD1D;
}

static uint64_t random_count(void) {
    uint64_t roll = rng() % 100;
    if (roll < 60) {
        return 1;
    }
    if (roll < 95) {
        return 1 + rng() % 16;
    }
    return 64 + rng() % 512;
}

static uint64_t random_align(void) {
    static const uint64_t aligns[] = {PAGE_SIZE, PAGE_SIZE, PAGE_SIZE, 2 * PAGE_SIZE, 0x10000, PAGE_SIZE_2M};
    return aligns[rng() % (sizeof(aligns) / sizeof(aligns[0]))];
}

// The lowest frame a correct first-fit allocator returns, or frame_count.
static uint64_t model_first_fit(const frame_alloc_t *fa, const bool *used, uint64_t count, uint64_t align) {
    uint64_t run = 0; // free frames ending at `frame`
    for (uint64_t frame = 0; frame < fa->frame_count; frame++) {
        run = used[frame] ? 0 : run + 1;
        if (run >= count) {
            uint64_t start = frame + 1 - count;
            if (frame_phys(fa, start) % align == 0) {
                return start;
            }
        }
    }
    return fa->frame_count;
}

static void check_matches_model(const frame_alloc_t *fa, const bool *used) {
    uint64_t free_frames = 0;
    for (uint64_t frame = 0; frame < fa->frame_count; frame++) {
        CHECK_EQ(is_set(fa, frame), used[frame]);
        free_frames += !used[frame];
    }
    for (uint64_t bit = fa->frame_count; bit % 64; bit++) {
        CHECK(is_set(fa, bit));
    }
    CHECK_EQ(fa->free_frames, free_frames);
}

static void test_stress(void) {
    pool_t pool = pool_create(BASE_HIGH, STRESS_FRAMES);
    frame_alloc_t *fa = &pool.fa;
    const uint64_t initial_free = fa->free_frames;

    static bool used[STRESS_FRAMES];
    static live_t live[STRESS_FRAMES];
    size_t live_count = 0;
    for (uint64_t frame = 0; frame < STRESS_FRAMES; frame++) {
        used[frame] = frame < fa->bitmap_frames;
    }

    uint64_t allocs = 0, out_of_memory = 0;
    for (int step = 0; step < STRESS_STEPS; step++) {
        if (live_count == 0 || rng() % 100 < 55) {
            uint64_t count = random_count();
            uint64_t align = random_align();
            uint64_t expected = model_first_fit(fa, used, count, align);
            uint64_t phys = 0;
            kstatus_t status = frame_alloc(fa, count, align, &phys);

            if (expected == fa->frame_count) {
                CHECK_EQ(status, KSTATUS_OUT_OF_MEMORY);
                out_of_memory++;
            } else {
                CHECK_EQ(status, KSTATUS_SUCCESS);
                CHECK_EQ(phys, frame_phys(fa, expected));
                CHECK_EQ(phys % align, 0);
                if (status != KSTATUS_SUCCESS || phys != frame_phys(fa, expected)) {
                    break; // the model and the allocator disagree; stop before the noise
                }
                for (uint64_t frame = expected; frame < expected + count; frame++) {
                    used[frame] = true;
                }
                live[live_count++] = (live_t){expected, count};
                allocs++;
            }
        } else {
            size_t pick = rng() % live_count;
            live_t victim = live[pick];

            // Now and then, a bad free first: it must fail and change nothing.
            if (rng() % 8 == 0) {
                uint64_t snapshot[(STRESS_FRAMES + 63) / 64];
                memcpy(snapshot, fa->bitmap, sizeof(snapshot));
                uint64_t before = fa->free_frames;
                // One frame past the run: either free already, or another
                // allocation's, or past the pool. Only the first two are bad
                // frees the model can tell apart, so skip the in-use case.
                uint64_t end = victim.first + victim.count;
                if (end == STRESS_FRAMES || !used[end]) {
                    CHECK_EQ(frame_free(fa, frame_phys(fa, victim.first), victim.count + 1),
                             KSTATUS_INVALID_ARGUMENT);
                    CHECK(memcmp(snapshot, fa->bitmap, sizeof(snapshot)) == 0);
                    CHECK_EQ(fa->free_frames, before);
                }
            }

            // Sometimes free only the front of a run, keeping the rest live.
            uint64_t count = victim.count;
            if (count > 1 && rng() % 4 == 0) {
                count = 1 + rng() % (victim.count - 1);
            }
            CHECK_EQ(frame_free(fa, frame_phys(fa, victim.first), count), KSTATUS_SUCCESS);
            for (uint64_t frame = victim.first; frame < victim.first + count; frame++) {
                used[frame] = false;
            }
            if (count < victim.count) {
                live[pick] = (live_t){victim.first + count, victim.count - count};
            } else {
                live[pick] = live[--live_count];
            }
        }

        if (step % 997 == 0) {
            check_matches_model(fa, used);
        }
    }

    // Both paths must have run many times for the test to mean anything.
    CHECK(allocs > STRESS_STEPS / 4);
    CHECK(out_of_memory > 100);

    while (live_count) {
        live_t victim = live[--live_count];
        CHECK_EQ(frame_free(fa, frame_phys(fa, victim.first), victim.count), KSTATUS_SUCCESS);
        for (uint64_t frame = victim.first; frame < victim.first + victim.count; frame++) {
            used[frame] = false;
        }
    }
    check_matches_model(fa, used);
    CHECK_EQ(fa->free_frames, initial_free);

    pool_destroy(&pool);
}

int main(void) {
    test_init_rejects_bad_pools();
    test_init_reserves_bitmap_and_tail();
    test_init_multi_frame_bitmap();
    test_alloc_rejects_bad_requests();
    test_single_frames_until_empty();
    test_first_fit_reuses_lowest_hole();
    test_aligned_runs();
    test_runs_need_contiguous_frames();
    test_free_rejects_bad_ranges();
    test_double_free_changes_nothing();
    test_stress();
    return test_result();
}
