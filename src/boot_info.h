#ifndef BOOT_INFO_H
#define BOOT_INFO_H
#include <stddef.h>
#include <stdint.h>

#define BOOT_INFO_MAGIC 0x4F464E49544F4F42ULL // BOOTINFO
#define BOOT_INFO_VERSION 4 // 4: entered on every CPU with boot services running, and returns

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
    boot_mem_type_runtime_services,
    boot_mem_type_vmm_pool,
    boot_mem_type_log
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

    uint64_t vmm_pool_phys;
    uint64_t vmm_pool_size;

    uint64_t log_phys;      // Physical address of the log ring, 0 if none
    uint64_t log_size;      // bytes, header page included
} boot_info_t;

// The loader builds these structures from its own copy of the layout
// (loader/HvBootPkg/Include/BootInfo.h, which asserts the same sizes), so
// any drift between the two breaks the build instead of the boot.
_Static_assert(sizeof(boot_mem_region_t)            == 24, "boot_mem_region_t size");
_Static_assert(sizeof(boot_framebuffer_t)           == 48, "boot_framebuffer_t size");
_Static_assert(sizeof(boot_info_t)                  == 152, "boot_info_t size");
_Static_assert(offsetof(boot_mem_region_t, type)    == 16, "boot_mem_region_t type offset");
_Static_assert(boot_mem_type_vmm_pool               == 10, "boot_mem_type_t values match BOOT_MEMORY_TYPE");
_Static_assert(boot_mem_type_log                    == 11, "boot_mem_type_t values match BOOT_MEMORY_TYPE");
_Static_assert(offsetof(boot_info_t, hhdm_offset)   == 16, "boot_info_t hhdm_offset offset");
_Static_assert(offsetof(boot_info_t, mem_map)       == 48, "boot_info_t mem_map offset");
_Static_assert(offsetof(boot_info_t, framebuffer)   == 64, "boot_info_t framebuffer offset");
_Static_assert(offsetof(boot_info_t, rsdp)          == 112, "boot_info_t rsdp offset");
_Static_assert(offsetof(boot_info_t, vmm_pool_phys) == 120, "boot_info_t vmm_pool_phys offset");
_Static_assert(offsetof(boot_info_t, log_phys)      == 136, "boot_info_t log_phys offset");

#endif // BOOT_INFO_H
