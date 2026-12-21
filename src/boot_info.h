#ifndef BOOT_INFO_H
#define BOOT_INFO_H
#include <stddef.h>
#include <stdint.h>

#define BOOT_INFO_MAGIC 0x4F464E49544F4F42ULL // BOOTINFO
#define BOOT_INFO_VERSION 5 // 5: entered on every CPU with boot services running; resumes the caller as guest 0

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

// The VMM answers CPUID leaf VMM_CPUID_LEAF with the maximum hypervisor leaf
// in EAX and "ElfKernelVMM" in EBX, ECX and EDX, so hvboot, run a second
// time, can tell it is already guest 0. The loader's BootInfo.h has the same
// values.
#define VMM_CPUID_LEAF          0x40000000u
#define VMM_CPUID_SIGNATURE_EBX 0x4B666C45u // "ElfK"
#define VMM_CPUID_SIGNATURE_ECX 0x656E7265u // "erne"
#define VMM_CPUID_SIGNATURE_EDX 0x4D4D566Cu // "lVMM"

// What hvboot's EnterKernel() saved of its caller, the firmware context hvboot
// runs in, before it switched to the kernel's page tables and stack. kmain
// gets its physical address (identity-mapped by the firmware) and never
// returns: the kernel resumes the caller as guest 0, with VM entry loading this
// state and the guest starting at resume_rip with RSP = resume_rsp, where
// EnterKernel() pops the registers it pushed and returns to its caller.
// The loader writes it from X64/Trampoline.nasm (SAVE_*), and its
// Include/BootInfo.h copies it as BOOT_CALLER_STATE.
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
