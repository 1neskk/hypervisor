#ifndef BOOT_INFO_H
#define BOOT_INFO_H
#include <stdint.h>

#define BOOT_INFO_MAGIC 0x4F464E49544F4F42ULL // BOOTINFO
#define BOOT_INFO_VERSION 1

typedef enum {
    boot_mem_type_usable,
    boot_mem_type_reserved,
    boot_mem_type_acpi_reclaimable,
    boot_mem_type_acpi_nvs,
    boot_mem_type_mmio,
    boot_mem_type_bootloader_reclaimable,
    boot_mem_type_kernel,
    boot_mem_type_page_table,
    boot_mem_type_boot_data,
    boot_mem_type_runtime_services
} boot_mem_type_t;

typedef struct {
    uint64_t base;
    uint64_t size;
    uint32_t type;
    uint32_t reserved;
} boot_mem_region_t;

typedef struct {
    uint64_t base;
    uint64_t size;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t bpp;
    uint32_t red_mask;
    uint32_t green_mask;
    uint32_t blue_mask;
    uint32_t reserved_mask;
} boot_framebuffer_t;

typedef struct {
    uint64_t magic;
    uint32_t version;
    uint32_t size;

    uint64_t hhdm_offset;

    uint64_t kernel_phys_base;
    uint64_t kernel_virt_base;
    uint64_t kernel_size;

    uint64_t mem_map;       // Physical address of `boot_mem_region_t`
    uint64_t mem_map_cnt;

    boot_framebuffer_t framebuffer;

    uint64_t rsdp;
} boot_info_t;

#endif // BOOT_INFO_H
