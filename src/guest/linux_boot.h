#ifndef GUEST_LINUX_BOOT_H
#define GUEST_LINUX_BOOT_H

#include <stddef.h>
#include <stdint.h>
#include "status.h"

// What a Linux bzImage needs from its boot loader to start at its 64-bit entry
// point. Touches no hardware, and leaves the copying of the big images to its
// caller. Linux, Documentation/arch/x86/boot.rst, "64-bit Boot Protocol"

// Guest 1's first 1 MiB. Its physical memory is private, see guest/guest1.h.
#define LINUX_LOW_SIZE       0x100000u
#define LINUX_LOW_GDT        0x1000u
#define LINUX_LOW_PARAMS     0x2000u // the zero page, struct boot_params
#define LINUX_LOW_PAGETABLES 0x3000u // a PML4, a PDPT and four page directories
#define LINUX_LOW_CMDLINE    0x9000u
#define LINUX_LOW_USABLE_END 0xA0000u
#define LINUX_LOW_ACPI       0xE0000u
#define LINUX_LOW_ACPI_SIZE  (LINUX_LOW_SIZE - LINUX_LOW_ACPI)
#define LINUX_CMDLINE_MAX    4096u // with its terminating 0

#define LINUX_CODE_SELECTOR 0x10u
#define LINUX_DATA_SELECTOR 0x18u
#define LINUX_GDT_ENTRIES   4u

typedef struct {
    uint64_t base;
    uint64_t size;
} linux_range_t;

typedef struct {
    const uint8_t *image; // the bzImage
    uint64_t       image_size;
    uint64_t       initramfs_size;
    const char    *cmdline;
    uint64_t       cmdline_size;
    linux_range_t  low_ram;  // below 4 GiB, without the memory behind the first 1 MiB
    linux_range_t  high_ram; // size 0 if there is none
    linux_range_t  ecam;     // reserved in the e820 map
} linux_config_t;

typedef struct {
    uint64_t payload_offset; // of the protected-mode kernel in the image
    uint64_t payload_size;
    uint64_t load_phys;      // where it goes
    uint64_t entry_phys;     // its 64-bit entry point
    uint64_t initramfs_phys;
} linux_layout_t;

// Checks the image and finds room for everything.
kstatus_t linux_plan(const linux_config_t *config, linux_layout_t *layout);

// Fills the first 1 MiB, which starts zeroed, except for the ACPI tables.
void linux_fill_low(const linux_config_t *config, const linux_layout_t *layout, uint64_t rsdp_phys, uint8_t *low);

#endif // GUEST_LINUX_BOOT_H
