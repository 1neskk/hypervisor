#ifndef BOOT_INFO_H
#define BOOT_INFO_H
#include <stddef.h>
#include <stdint.h>

#define BOOT_INFO_MAGIC 0x4F464E49544F4F42ULL // BOOTINFO
#define BOOT_INFO_VERSION 6 // 6: the APIC-access page and guest 1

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
    boot_mem_type_log,
    boot_mem_type_apic_access,
    boot_mem_type_guest1_ram,
    boot_mem_type_guest1_image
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
    uint64_t phys;
    uint64_t size;          // bytes, 0 if there is none
} boot_range_t;

// What hv.cfg asked for. All sizes are 0 without a valid hv.cfg.
typedef struct {
    boot_range_t low_ram;   // below 4 GiB
    boot_range_t high_ram;  // anywhere
    boot_range_t kernel;    // the bzImage as read from the disk, like the two below
    boot_range_t initramfs;
    boot_range_t cmdline;   // no terminating 0
} boot_guest1_t;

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

    uint64_t apic_access_phys; // one page, which the VMCSs' APIC-access address names
    boot_guest1_t guest1;
} boot_info_t;

// The one ELF note in kernel.elf. hvboot reads it before the kernel runs, and has the
// firmware's drivers let go of the function that the VMM keeps.
// System V ABI, "Note Section"
#define BOOT_NOTE_NAME "hvboot"
#define BOOT_NOTE_TYPE 1u
typedef struct {
    uint32_t name_size;  // with the terminating 0
    uint32_t desc_size;  // of log_reader
    uint32_t type;
    char     name[8];    // padded to 4 bytes
    uint32_t log_reader; // PCI requester ID, 0 if there is none
} boot_note_t;

// CPUID leaf VMM_CPUID_LEAF returns "ElfKernelVMM" in EBX, ECX and EDX, so a
// second hvboot can tell it is already guest 0. BootInfo.h has the same values.
#define VMM_CPUID_LEAF          0x40000000u
#define VMM_CPUID_SIGNATURE_EBX 0x4B666C45u // "ElfK"
#define VMM_CPUID_SIGNATURE_ECX 0x656E7265u // "erne"
#define VMM_CPUID_SIGNATURE_EDX 0x4D4D566Cu // "lVMM"

// The firmware context EnterKernel() saved (SAVE_* in X64/Trampoline.nasm). VM
// entry loads it and starts guest 0 at resume_rip with RSP = resume_rsp. The
// loader's BootInfo.h copies the layout as BOOT_CALLER_STATE.
typedef struct __attribute__((packed)) {
    uint64_t cr0;          // as the firmware had them, before the kernel set the VMX-fixed bits
    uint64_t cr3;
    uint64_t cr4;
    uint16_t gdtr_limit;   // SGDT layout: limit, then base
    uint64_t gdtr_base;
    uint8_t  reserved0[6];
    uint16_t idtr_limit;   // SIDT layout
    uint64_t idtr_base;
    uint8_t  reserved1[6];
    uint64_t fs_base;      // IA32_FS_BASE
    uint64_t gs_base;      // IA32_GS_BASE
    uint16_t cs, ss, ds, es, fs, gs;
    uint16_t tr;           // 0 when the firmware runs with no TSS loaded, as OVMF's boot CPU does
    uint16_t ldtr;
    uint64_t resume_rip;   // where the guest starts
    uint64_t resume_rsp;
} boot_caller_state_t;

// The loader asserts the same sizes on its own copy of these structures, so
// drift breaks the build instead of the boot.
_Static_assert(sizeof(boot_mem_region_t)            == 24, "boot_mem_region_t size");
_Static_assert(sizeof(boot_framebuffer_t)           == 48, "boot_framebuffer_t size");
_Static_assert(sizeof(boot_info_t)                  == 240, "boot_info_t size");
_Static_assert(sizeof(boot_note_t)                  == 24, "boot_note_t size");
_Static_assert(offsetof(boot_mem_region_t, type)    == 16, "boot_mem_region_t type offset");
_Static_assert(boot_mem_type_vmm_pool               == 10, "boot_mem_type_t values match BOOT_MEMORY_TYPE");
_Static_assert(boot_mem_type_log                    == 11, "boot_mem_type_t values match BOOT_MEMORY_TYPE");
_Static_assert(boot_mem_type_guest1_image           == 14, "boot_mem_type_t values match BOOT_MEMORY_TYPE");
_Static_assert(offsetof(boot_info_t, hhdm_offset)   == 16, "boot_info_t hhdm_offset offset");
_Static_assert(offsetof(boot_info_t, mem_map)       == 48, "boot_info_t mem_map offset");
_Static_assert(offsetof(boot_info_t, framebuffer)   == 64, "boot_info_t framebuffer offset");
_Static_assert(offsetof(boot_info_t, rsdp)          == 112, "boot_info_t rsdp offset");
_Static_assert(offsetof(boot_info_t, vmm_pool_phys) == 120, "boot_info_t vmm_pool_phys offset");
_Static_assert(offsetof(boot_info_t, log_phys)      == 136, "boot_info_t log_phys offset");
_Static_assert(offsetof(boot_info_t, guest1)        == 160, "boot_info_t guest1 offset");
_Static_assert(sizeof(boot_caller_state_t)                  == 104, "boot_caller_state_t size");
_Static_assert(offsetof(boot_caller_state_t, gdtr_limit)    == 24, "SAVE_GDTR in Trampoline.nasm");
_Static_assert(offsetof(boot_caller_state_t, idtr_limit)    == 40, "SAVE_IDTR in Trampoline.nasm");
_Static_assert(offsetof(boot_caller_state_t, fs_base)       == 56, "SAVE_FS_BASE in Trampoline.nasm");
_Static_assert(offsetof(boot_caller_state_t, cs)            == 72, "SAVE_CS in Trampoline.nasm");
_Static_assert(offsetof(boot_caller_state_t, tr)            == 84, "SAVE_TR in Trampoline.nasm");
_Static_assert(offsetof(boot_caller_state_t, ldtr)          == 86, "SAVE_LDTR in Trampoline.nasm");
_Static_assert(offsetof(boot_caller_state_t, resume_rip)    == 88, "SAVE_RESUME_RIP in Trampoline.nasm");
_Static_assert(offsetof(boot_caller_state_t, resume_rsp)    == 96, "SAVE_RESUME_RSP in Trampoline.nasm");

#endif // BOOT_INFO_H
