/** @file
  HvBoot internal definitions.

**/

#ifndef HVBOOT_H_
#define HVBOOT_H_

#include <Uefi.h>

#include <BootInfo.h>

//
// Kernel image location, on the volume the bootloader was started from.
//
#define KERNEL_PATH  L"\\kernel.elf"

//
// OS-defined memory types (0x80000000..0xFFFFFFFF), so the final memory map
// tells the kernel which pages the bootloader handed over.
//
#define HVBOOT_MEM_KERNEL       ((EFI_MEMORY_TYPE)0x80000001)
#define HVBOOT_MEM_PAGE_TABLES  ((EFI_MEMORY_TYPE)0x80000002)
#define HVBOOT_MEM_BOOT_DATA    ((EFI_MEMORY_TYPE)0x80000003)
#define HVBOOT_MEM_VMM_POOL     ((EFI_MEMORY_TYPE)0x80000004)

//
// Memory the kernel allocates everything from (BOOT_INFO.VmmPoolPhys). Today
// the loader exits boot services, so the type only labels the pool in the
// map. Once the firmware keeps running and boots Windows (milestone M3), the
// pool must be EfiReservedMemoryType so that no OS ever uses it, and
// BOOT_INFO stays the only place that says where it is.
//
#define VMM_POOL_SIZE       SIZE_64MB

//
// Virtual layout.
//
#define HHDM_BASE           0xFFFF800000000000ULL   // PML4[256]
#define KERNEL_VIRT_MIN     0xFFFFFFFF80000000ULL   // -mcmodel=kernel range
#define MAX_PHYS_LIMIT      SIZE_64TB               // keeps the HHDM clear of the kernel

#define KERNEL_STACK_SIZE   SIZE_64KB

typedef struct {
    UINT64                  Entry;          // virtual
    EFI_PHYSICAL_ADDRESS    PhysBase;
    UINT64                  VirtBase;
    UINT64                  Size;           // bytes, page aligned
} LOADED_KERNEL;

typedef struct {
    BOOT_INFO               *BootInfo;      // BootInfo, then Regions, in one allocation
    BOOT_MEMORY_REGION      *Regions;
    UINTN                   RegionCapacity;
    EFI_MEMORY_DESCRIPTOR   *EfiMap;
    UINTN                   EfiMapCapacity; // bytes
    EFI_PHYSICAL_ADDRESS    StackTop;       // physical
} HANDOFF;

//
// File.c
//
EFI_STATUS LoadKernelFile(
    IN  EFI_HANDLE  ImageHandle,
    IN  CHAR16      *Path,
    OUT VOID        **Buffer,
    OUT UINTN       *Size
);

//
// Elf.c
//
EFI_STATUS ElfValidate(
    IN CONST VOID  *Image,
    IN UINTN       Size
);

EFI_STATUS ElfLoad(
    IN  CONST VOID     *Image,
    IN  UINTN          Size,
    OUT LOADED_KERNEL  *Kernel
);

//
// Paging.c
//
EFI_STATUS PageTableCreate(
    OUT UINT64  **Pml4
);

EFI_STATUS PageMap(
    IN UINT64   *Pml4,
    IN UINT64   Virt,
    IN UINT64   Phys,
    IN UINT64   Size,
    IN BOOLEAN  Large
);

EFI_STATUS BuildKernelPageTables(
    IN  CONST LOADED_KERNEL  *Kernel,
    IN  UINT64               MaxPhys,
    OUT UINT64               **Pml4
);

//
// SystemInfo.c
//
EFI_STATUS CollectFramebuffer(
    OUT BOOT_FRAMEBUFFER  *Framebuffer
);

UINT64 FindRsdp(
    VOID
);

//
// Handoff.c
//
EFI_STATUS GetMaxPhysicalAddress(
    IN  CONST BOOT_FRAMEBUFFER  *Framebuffer,
    OUT UINT64                  *MaxPhys
);

EFI_STATUS VmmPoolAllocate(
    OUT EFI_PHYSICAL_ADDRESS  *VmmPool
);

EFI_STATUS HandoffAllocate(
    OUT HANDOFF  *Handoff
);

EFI_STATUS ExitAndJump(
    IN EFI_HANDLE              ImageHandle,
    IN HANDOFF                 *Handoff,
    IN CONST LOADED_KERNEL     *Kernel,
    IN UINT64                  *Pml4,
    IN CONST BOOT_FRAMEBUFFER  *Framebuffer,
    IN UINT64                  AcpiRsdp,
    IN EFI_PHYSICAL_ADDRESS    VmmPool
);

//
// X64/Trampoline.nasm
//
VOID EFIAPI JumpToKernel(
    IN UINT64  Cr3,
    IN UINT64  Entry,
    IN UINT64  StackTop,
    IN UINT64  BootInfo
);

#endif // HVBOOT_H_
