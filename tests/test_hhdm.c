#include "mm/hhdm.h"
#include "test.h"

// A memory map shaped like a desktop's: RAM below 1 MiB, RAM up to the PCI hole
// at 2 GiB, the flash window at the top of the 32-bit space, and RAM remapped
// above 4 GiB, ending at 34 GiB + 1 MiB (not on a 2 MiB boundary).
static const boot_mem_region_t map[] = {
    {.base = 0x0,         .size = 0x9F000,     .type = boot_mem_type_usable},
    {.base = 0x100000,    .size = 0x7FF00000,  .type = boot_mem_type_usable},
    {.base = 0xFFC00000,  .size = 0x400000,    .type = boot_mem_type_mmio},
    {.base = 0x100000000, .size = 0x780100000, .type = boot_mem_type_usable},
};
#define MAP_COUNT (sizeof map / sizeof map[0])
#define MAP_TOP_ROUNDED 0x880200000ull // 0x880100000 rounded up to 2 MiB

static void test_covers_the_map(void) {
    boot_framebuffer_t framebuffer = {0};
    uint64_t span = 0;

    CHECK_EQ(hhdm_span(map, MAP_COUNT, &framebuffer, &span), KSTATUS_SUCCESS);
    CHECK_EQ(span, MAP_TOP_ROUNDED);

    // A framebuffer below the top of the map changes nothing.
    framebuffer.base = 0x80000000;
    framebuffer.size = 0x800000;
    CHECK_EQ(hhdm_span(map, MAP_COUNT, &framebuffer, &span), KSTATUS_SUCCESS);
    CHECK_EQ(span, MAP_TOP_ROUNDED);

    // Neither does a size without a base: no framebuffer at all.
    framebuffer.base = 0;
    framebuffer.size = 0x10000000000ull;
    CHECK_EQ(hhdm_span(map, MAP_COUNT, &framebuffer, &span), KSTATUS_SUCCESS);
    CHECK_EQ(span, MAP_TOP_ROUNDED);
}

// A GOP framebuffer in a 64-bit BAR sits above every region of the map, and the
// map does not list it. The HHDM has to reach it anyway, as the loader's did.
static void test_covers_a_framebuffer_above_the_map(void) {
    boot_framebuffer_t framebuffer = {
        .base = 0x4000000000ull,  // 256 GiB
        .size = 3840 * 2160 * 4,  // 0x1FA4000, so the end needs rounding
        .width = 3840,
        .height = 2160,
        .pitch = 3840 * 4,
        .bpp = 32,
    };
    uint64_t span = 0;

    CHECK_EQ(hhdm_span(map, MAP_COUNT, &framebuffer, &span), KSTATUS_SUCCESS);
    CHECK_EQ(span, 0x4002000000ull);

    // And with no memory map at all, the framebuffer alone sets the span.
    CHECK_EQ(hhdm_span(nullptr, 0, &framebuffer, &span), KSTATUS_SUCCESS);
    CHECK_EQ(span, 0x4002000000ull);
}

static void test_refuses(void) {
    boot_framebuffer_t framebuffer = {0};
    uint64_t span = 0x1234;

    CHECK_EQ(hhdm_span(nullptr, MAP_COUNT, &framebuffer, &span), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(hhdm_span(map, MAP_COUNT, nullptr, &span), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(hhdm_span(map, MAP_COUNT, &framebuffer, nullptr), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(hhdm_span(nullptr, 0, &framebuffer, &span), KSTATUS_INVALID_ARGUMENT); // nothing described

    // An end that does not fit in 64 bits, in the map or in the framebuffer.
    const boot_mem_region_t wraps[] = {
        {.base = 0xFFFFFFFFFFFFF000ull, .size = 0x2000, .type = boot_mem_type_reserved},
    };
    CHECK_EQ(hhdm_span(wraps, 1, &framebuffer, &span), KSTATUS_INVALID_ARGUMENT);
    framebuffer.base = 0xFFFFFFFFFFFFF000ull;
    framebuffer.size = 0x2000;
    CHECK_EQ(hhdm_span(map, MAP_COUNT, &framebuffer, &span), KSTATUS_INVALID_ARGUMENT);

    // An end that fits, but not once rounded up to 2 MiB.
    const boot_mem_region_t rounds_over[] = {
        {.base = 0xFFFFFFFFFFE00000ull, .size = 0x100000, .type = boot_mem_type_reserved},
    };
    framebuffer.base = 0;
    CHECK_EQ(hhdm_span(rounds_over, 1, &framebuffer, &span), KSTATUS_INVALID_ARGUMENT);

    CHECK_EQ(span, 0x1234); // left alone on every refusal
}

static void test_covers(void) {
    // Before the VMM's tables are in, nothing is covered.
    hhdm_set_end(0);
    CHECK(!hhdm_covers(0, 1));
    CHECK(!hhdm_covers(0x1000, 0x1000));

    hhdm_set_end(MAP_TOP_ROUNDED);
    CHECK(hhdm_covers(0, 0x1000));
    CHECK(hhdm_covers(0, MAP_TOP_ROUNDED)); // all of it
    CHECK(hhdm_covers(MAP_TOP_ROUNDED - 0x1000, 0x1000));
    CHECK(hhdm_covers(MAP_TOP_ROUNDED, 0)); // empty, at the very end
    CHECK(!hhdm_covers(0, MAP_TOP_ROUNDED + 1));
    CHECK(!hhdm_covers(MAP_TOP_ROUNDED - 0xFFF, 0x1000)); // straddles the end
    CHECK(!hhdm_covers(MAP_TOP_ROUNDED, 1));

    // phys + len wraps past 2^64 and would land inside if it were computed.
    CHECK(!hhdm_covers(0xFFFFFFFFFFFFF000ull, 0x2000));
    CHECK(!hhdm_covers(0x1000, UINT64_MAX));
}

int main(void) {
    test_covers_the_map();
    test_covers_a_framebuffer_above_the_map();
    test_refuses();
    test_covers();
    return test_result();
}
