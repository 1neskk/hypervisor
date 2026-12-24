#include "guest/linux_boot.h"
#include "mem.h"
#include "mm/page.h"
#include "mm/pagetable.h"

// The setup header, at the same offsets in the image and in struct boot_params.
// boot.rst, "The Real-Mode Kernel Header"
#define HDR_SETUP_SECTS      0x1F1u
#define HDR_BOOT_FLAG        0x1FEu
#define HDR_JUMP_LENGTH      0x201u // the header ends this many bytes after 0x202
#define HDR_MAGIC            0x202u
#define HDR_VERSION          0x206u
#define HDR_TYPE_OF_LOADER   0x210u
#define HDR_RAMDISK_IMAGE    0x218u
#define HDR_RAMDISK_SIZE     0x21Cu
#define HDR_CMD_LINE_PTR     0x228u
#define HDR_KERNEL_ALIGNMENT 0x230u
#define HDR_XLOADFLAGS       0x236u
#define HDR_CMDLINE_SIZE     0x238u
#define HDR_INIT_SIZE        0x260u
#define HDR_MIN_IMAGE        0x268u

#define BOOT_FLAG           0xAA55u
#define HEADER_MAGIC        0x53726448u // "HdrS"
#define VERSION_XLOADFLAGS  0x020Cu
#define XLF_KERNEL_64       (1u << 0)
#define XLF_ABOVE_4G        (1u << 1)
#define LOADER_UNDEFINED    0xFFu
#define SETUP_SECTS_DEFAULT 4u
#define SECTOR_SIZE         512u
#define ENTRY_64_OFFSET     0x200u

// Linux, Documentation/arch/x86/zero-page.rst
#define PARAMS_ACPI_RSDP     0x070u
#define PARAMS_EXT_IMAGE     0x0C0u
#define PARAMS_EXT_SIZE      0x0C4u
#define PARAMS_E820_ENTRIES  0x1E8u
#define PARAMS_HEADER_END    0x290u // the most room there is for the setup header
#define PARAMS_E820_TABLE    0x2D0u

// ACPI 6.5, "Address Range Types"
#define E820_USABLE   1u
#define E820_RESERVED 2u
#define E820_ACPI     3u

typedef struct __attribute__((packed)) {
    uint64_t base;
    uint64_t size;
    uint32_t type;
} e820_entry_t;
_Static_assert(sizeof(e820_entry_t) == 20, "e820_entry_t size");

// Flat 4 GiB segments, the code one 64-bit. boot.rst, "64-bit Boot Protocol"
#define GDT_CODE_64 0x00AF9B000000FFFFull
#define GDT_DATA    0x00CF93000000FFFFull

#define IDENTITY_GIB 4u // as many page directories

static uint64_t get(const uint8_t *at, size_t size) {
    uint64_t value = 0;
    memcpy(&value, at, size);
    return value;
}

static void put(uint8_t *at, size_t size, uint64_t value) {
    memcpy(at, &value, size);
}

static uint64_t align_up(uint64_t value, uint64_t align) {
    return (value + align - 1) & ~(align - 1);
}

// The top of the range, or false if it doesn't fit above floor.
static bool place_at_end(const linux_range_t *ram, uint64_t floor, uint64_t size, uint64_t *phys_out) {
    uint64_t end = ram->base + ram->size;
    if (size > ram->size) {
        return false;
    }
    *phys_out = (end - size) & ~PAGE_MASK;
    return *phys_out >= floor && *phys_out >= ram->base;
}

kstatus_t linux_plan(const linux_config_t *config, linux_layout_t *layout) {
    const uint8_t *image = config->image;
    if (config->image_size < HDR_MIN_IMAGE || get(image + HDR_BOOT_FLAG, 2) != BOOT_FLAG
        || get(image + HDR_MAGIC, 4) != HEADER_MAGIC) {
        return KSTATUS_MALFORMED;
    }
    uint64_t flags = get(image + HDR_XLOADFLAGS, 2);
    if (get(image + HDR_VERSION, 2) < VERSION_XLOADFLAGS || !(flags & XLF_KERNEL_64) || !(flags & XLF_ABOVE_4G)) {
        return KSTATUS_NOT_SUPPORTED;
    }
    uint64_t sectors = image[HDR_SETUP_SECTS] ? image[HDR_SETUP_SECTS] : SETUP_SECTS_DEFAULT;
    uint64_t align = get(image + HDR_KERNEL_ALIGNMENT, 4);
    uint64_t init_size = get(image + HDR_INIT_SIZE, 4);
    layout->payload_offset = (sectors + 1) * SECTOR_SIZE;
    if (layout->payload_offset + ENTRY_64_OFFSET >= config->image_size || align == 0 || (align & (align - 1))) {
        return KSTATUS_MALFORMED;
    }
    layout->payload_size = config->image_size - layout->payload_offset;
    if (config->cmdline_size >= LINUX_CMDLINE_MAX || config->cmdline_size > get(image + HDR_CMDLINE_SIZE, 4)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    // The kernel unpacks itself in the init_size bytes from where it is loaded.
    uint64_t needed = init_size > layout->payload_size ? init_size : layout->payload_size;
    const linux_range_t *low = &config->low_ram;
    layout->load_phys = align_up(low->base, align);
    layout->entry_phys = layout->load_phys + ENTRY_64_OFFSET;
    uint64_t kernel_end = layout->load_phys + needed;
    if (kernel_end > low->base + low->size) {
        return KSTATUS_OUT_OF_MEMORY;
    }
    layout->initramfs_phys = 0;
    if (config->initramfs_size && !place_at_end(low, kernel_end, config->initramfs_size, &layout->initramfs_phys)
        && !place_at_end(&config->high_ram, 0, config->initramfs_size, &layout->initramfs_phys)) {
        return KSTATUS_OUT_OF_MEMORY;
    }
    return KSTATUS_SUCCESS;
}

static void add_e820(uint8_t *params, uint64_t base, uint64_t size, uint32_t type) {
    if (size) {
        const e820_entry_t entry = {base, size, type};
        memcpy(params + PARAMS_E820_TABLE + params[PARAMS_E820_ENTRIES]++ * sizeof entry, &entry, sizeof entry);
    }
}

static void fill_params(const linux_config_t *config, const linux_layout_t *layout, uint64_t rsdp_phys,
                        uint8_t *params) {
    // The loader copies only the header, and leaves the rest of the page 0.
    size_t header_end = HDR_MAGIC + config->image[HDR_JUMP_LENGTH];
    if (header_end > PARAMS_HEADER_END) {
        header_end = PARAMS_HEADER_END;
    }
    memcpy(params + HDR_SETUP_SECTS, config->image + HDR_SETUP_SECTS, header_end - HDR_SETUP_SECTS);
    params[HDR_TYPE_OF_LOADER] = LOADER_UNDEFINED;
    put(params + HDR_CMD_LINE_PTR, 4, LINUX_LOW_CMDLINE);
    put(params + HDR_RAMDISK_IMAGE, 4, layout->initramfs_phys & UINT32_MAX);
    put(params + PARAMS_EXT_IMAGE, 4, layout->initramfs_phys >> 32);
    put(params + HDR_RAMDISK_SIZE, 4, config->initramfs_size & UINT32_MAX);
    put(params + PARAMS_EXT_SIZE, 4, config->initramfs_size >> 32);
    put(params + PARAMS_ACPI_RSDP, 8, rsdp_phys);

    add_e820(params, 0, LINUX_LOW_USABLE_END, E820_USABLE);
    add_e820(params, LINUX_LOW_ACPI, LINUX_LOW_ACPI_SIZE, E820_ACPI);
    add_e820(params, config->low_ram.base, config->low_ram.size, E820_USABLE);
    add_e820(params, config->ecam.base, config->ecam.size, E820_RESERVED);
    add_e820(params, config->high_ram.base, config->high_ram.size, E820_USABLE);
}

static void fill_page_tables(uint8_t *low) {
    uint8_t *pml4 = low + LINUX_LOW_PAGETABLES, *pdpt = pml4 + PAGE_SIZE, *pds = pdpt + PAGE_SIZE;
    const uint64_t table = PTE_PRESENT | PTE_WRITE;
    put(pml4, 8, (LINUX_LOW_PAGETABLES + PAGE_SIZE) | table);
    for (uint64_t gib = 0; gib < IDENTITY_GIB; gib++) {
        put(pdpt + gib * 8, 8, (LINUX_LOW_PAGETABLES + (2 + gib) * PAGE_SIZE) | table);
    }
    for (uint64_t i = 0; i < IDENTITY_GIB * PT_ENTRIES; i++) {
        put(pds + i * 8, 8, i * PAGE_SIZE_2M | PTE_HUGE | table);
    }
}

void linux_fill_low(const linux_config_t *config, const linux_layout_t *layout, uint64_t rsdp_phys, uint8_t *low) {
    put(low + LINUX_LOW_GDT + LINUX_CODE_SELECTOR, 8, GDT_CODE_64);
    put(low + LINUX_LOW_GDT + LINUX_DATA_SELECTOR, 8, GDT_DATA);
    fill_params(config, layout, rsdp_phys, low + LINUX_LOW_PARAMS);
    fill_page_tables(low);
    memcpy(low + LINUX_LOW_CMDLINE, config->cmdline, config->cmdline_size); // the 0 is there
}
