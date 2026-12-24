#include <string.h>
#include "guest/linux_boot.h"
#include "test.h"

// Offsets from Linux, Documentation/arch/x86/boot.rst and zero-page.rst. The values
// are linux-lts 6.18's, apart from the smaller payload.
#define MIB          0x100000ull
#define SETUP_SECTS  4u
#define PAYLOAD_AT   ((SETUP_SECTS + 1) * 512u)
#define IMAGE_SIZE   (PAYLOAD_AT + 0x1000u)

static uint8_t image[IMAGE_SIZE];
static uint8_t low[LINUX_LOW_SIZE] __attribute__((aligned(4096)));

static void put(uint32_t offset, uint64_t value, size_t size) {
    memcpy(image + offset, &value, size);
}

static uint64_t get(const uint8_t *at, size_t size) {
    uint64_t value = 0;
    memcpy(&value, at, size);
    return value;
}

static linux_config_t config(void) {
    memset(image, 0x5A, sizeof image);
    put(0x1F1, SETUP_SECTS, 1);
    put(0x1FE, 0xAA55, 2);
    put(0x201, 0x6A, 1); // the header ends at 0x26C
    put(0x202, 0x53726448, 4);
    put(0x206, 0x020F, 2);
    put(0x230, 2 * MIB, 4); // alignment
    put(0x236, 0x7F, 2);    // 64-bit entry point, above 4 GiB
    put(0x238, 2047, 4);    // longest command line
    put(0x260, 64 * MIB, 4); // init_size
    return (linux_config_t){
        .image = image,
        .image_size = sizeof image,
        .initramfs_size = 5000,
        .cmdline = "console=ttyS0",
        .cmdline_size = 13,
        .low_ram = {0x57FBE000, 511 * MIB},
        .high_ram = {0x140000000, 1024 * MIB},
        .ecam = {0xE0000000, 256 * MIB},
    };
}

static void test_plan(void) {
    linux_config_t c = config();
    linux_layout_t layout;
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_SUCCESS);
    CHECK_EQ(layout.payload_offset, PAYLOAD_AT);
    CHECK_EQ(layout.payload_size, 0x1000);
    CHECK_EQ(layout.load_phys, 0x58000000);
    CHECK_EQ(layout.entry_phys, 0x58000200);
    CHECK_EQ(layout.initramfs_phys, 0x57FBE000 + 511 * MIB - 0x2000);

    // Without room next to the kernel, the initramfs goes above 4 GiB.
    c.low_ram.size = layout.load_phys + 64 * MIB - c.low_ram.base;
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_SUCCESS);
    CHECK_EQ(layout.initramfs_phys, 0x140000000 + 1024 * MIB - 0x2000);
    c.high_ram.size = 0;
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_OUT_OF_MEMORY);
    c.initramfs_size = 0;
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_SUCCESS);
    CHECK_EQ(layout.initramfs_phys, 0);
    c.low_ram.size--; // the kernel unpacks itself over init_size bytes
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_OUT_OF_MEMORY);
}

static void test_bad_images(void) {
    linux_layout_t layout;
    linux_config_t c = config();
    c.image_size = 0x200;
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_MALFORMED);
    c = config();
    put(0x202, 0, 4);
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_MALFORMED);
    c = config();
    put(0x236, 0x02, 2); // no 64-bit entry point
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_NOT_SUPPORTED);
    c = config();
    put(0x206, 0x020B, 2); // too old to say so
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_NOT_SUPPORTED);
    c = config();
    put(0x1F1, 0xFF, 1); // the setup code runs past the end
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_MALFORMED);
    c = config();
    put(0x230, 3 * MIB, 4);
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_MALFORMED);
    c = config();
    put(0x230, 0, 4);
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_MALFORMED);
    c = config();
    c.cmdline_size = 2048;
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_INVALID_ARGUMENT);
}

static uint64_t walk(uint64_t address) {
    uint64_t entry = get(low + LINUX_LOW_PAGETABLES + (address >> 39 & 511) * 8, 8);
    CHECK(entry & 1);
    entry = get(low + (entry & ~0xFFFull) + (address >> 30 & 511) * 8, 8);
    CHECK(entry & 1);
    entry = get(low + (entry & ~0xFFFull) + (address >> 21 & 511) * 8, 8);
    CHECK_EQ(entry & 0x83, 0x83); // present, writable, 2 MiB
    return (entry & ~0x1FFFFFull) | (address & 0x1FFFFF);
}

static void test_low_memory(void) {
    linux_config_t c = config();
    linux_layout_t layout;
    c.initramfs_size = 5000;
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_SUCCESS);
    layout.initramfs_phys = 0x17FFFE000; // splits over two fields
    memset(low, 0, sizeof low);
    linux_fill_low(&c, &layout, 0xE0000, low);

    const uint8_t *params = low + LINUX_LOW_PARAMS;
    CHECK_EQ(get(params + 0x202, 4), 0x53726448);
    CHECK_EQ(params[0x210], 0xFF);
    CHECK_EQ(get(params + 0x070, 8), 0xE0000);
    CHECK_EQ(get(params + 0x218, 4), 0x7FFFE000);
    CHECK_EQ(get(params + 0x0C0, 4), 1);
    CHECK_EQ(get(params + 0x21C, 4), 5000);
    CHECK_EQ(get(params + 0x228, 4), LINUX_LOW_CMDLINE);
    CHECK(strcmp((const char *)low + LINUX_LOW_CMDLINE, "console=ttyS0") == 0);
    // Outside the header, the image's bytes must not get in.
    CHECK_EQ(params[0x1F0], 0);
    CHECK_EQ(params[0x26B], 0x5A);
    CHECK_EQ(params[0x26C], 0);

    const uint64_t want[][3] = {
        {0, 0xA0000, 1},           {0xE0000, 0x20000, 3},           {0x57FBE000, 511 * MIB, 1},
        {0xE0000000, 256 * MIB, 2}, {0x140000000, 1024 * MIB, 1},
    };
    CHECK_EQ(params[0x1E8], 5);
    for (uint32_t i = 0; i < 5; i++) {
        const uint8_t *entry = params + 0x2D0 + i * 20;
        CHECK_EQ(get(entry, 8), want[i][0]);
        CHECK_EQ(get(entry + 8, 8), want[i][1]);
        CHECK_EQ(get(entry + 16, 4), want[i][2]);
    }

    CHECK_EQ(walk(0), 0);
    CHECK_EQ(walk(layout.entry_phys), layout.entry_phys);
    CHECK_EQ(walk(0xFFFFFFFF), 0xFFFFFFFF);
    CHECK_EQ(get(low + LINUX_LOW_GDT + LINUX_CODE_SELECTOR, 8), 0x00AF9B000000FFFF);
    CHECK_EQ(get(low + LINUX_LOW_GDT + LINUX_DATA_SELECTOR, 8), 0x00CF93000000FFFF);
}

// A header that claims to be longer than the zero page has room for.
static void test_long_header(void) {
    linux_config_t c = config();
    linux_layout_t layout;
    put(0x201, 0xFF, 1);
    CHECK_EQ(linux_plan(&c, &layout), KSTATUS_SUCCESS);
    memset(low, 0, sizeof low);
    linux_fill_low(&c, &layout, 0xE0000, low);
    CHECK_EQ(low[LINUX_LOW_PARAMS + 0x28F], 0x5A);
    CHECK_EQ(low[LINUX_LOW_PARAMS + 0x290], 0);
}

int main(void) {
    test_plan();
    test_bad_images();
    test_low_memory();
    test_long_header();
    return test_result();
}
