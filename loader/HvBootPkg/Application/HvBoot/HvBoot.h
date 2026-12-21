/** @file
  HvBoot internal definitions.

**/

#ifndef HVBOOT_H_
#define HVBOOT_H_

#include <Uefi.h>

#include <BootInfo.h>
#include <HvLog.h>

//
// Kernel image location, on the volume the bootloader was started from.
//
#define KERNEL_PATH  L"\\kernel.elf"

//
// The UEFI memory type of every block hvboot hands to the kernel. Memory.c
// records each block, and BOOT_INFO's memory map gives each one its own
// type by address (BlockAllocate(), TranslateMemoryMap()).
//
// UEFI reserves 0x80000000..0xFFFFFFFF for OS loaders' own types (UEFI 2.10,
// "EFI_BOOT_SERVICES.AllocatePages()"), but firmware can't be trusted with
// them. In ExitBootServices(), EDK2's DXE core reads a per-type table with
// each map entry's type as the index, behind `Type < EfiMaxMemoryType`
// (MdeModulePkg/Core/Dxe/Mem/Page.c, CoreTerminateMemoryMap()). Under the
// Microsoft ABI an enum is a signed int, so built that way the check lets
// 0x80000000 and up through as negative numbers, and the read faults far
// below the table.
//
// Reserved memory is also the type no OS ever uses (UEFI 2.10, "Memory Type
// Usage after ExitBootServices()"), which the VMM's memory needs once the
// firmware keeps running and boots Windows (milestone M3).
//
#define HVBOOT_MEM_TYPE  EfiReservedMemoryType

//
// Most separate blocks hvboot can hand over. A block that touches one of the
// same type joins it, and page tables come in chunks (Paging.c), so only a
// handful are used: the ring, the kernel, the VMM pool, BOOT_INFO, the stack
// and the page-table chunks.
//
#define HVBOOT_MAX_BLOCKS  64

//
// Memory the kernel allocates everything from (BOOT_INFO.VmmPoolPhys). It is
// HVBOOT_MEM_TYPE like every block, so once the firmware boots Windows (M3)
// no OS uses it, and BOOT_INFO stays the only place that says where it is.
//
#define VMM_POOL_SIZE       SIZE_64MB

//
// Debug log ring (HvLog.h, BOOT_INFO.LogPhys). A fixed physical address lets
// a reader on another machine find it without being told; 8 GiB is RAM on
// the target and the firmware leaves it alone. If it is taken, the ring goes
// anywhere and the address is printed on screen.
//
#define HVLOG_PREFERRED_PHYS  SIZE_8GB
#define HVLOG_DATA_SIZE       SIZE_1MB
#define HVLOG_TOTAL_SIZE      (HVLOG_DATA_OFFSET + HVLOG_DATA_SIZE)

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
    EFI_PHYSICAL_ADDRESS    Base;
    UINT64                  Length;         // bytes, page aligned
    BOOT_MEMORY_TYPE        Type;           // what BOOT_INFO's memory map calls it
} HVBOOT_BLOCK;

typedef struct {
    BOOT_INFO               *BootInfo;      // BootInfo, then Regions, in one allocation
    BOOT_MEMORY_REGION      *Regions;
    UINTN                   RegionCapacity;
    EFI_MEMORY_DESCRIPTOR   *EfiMap;
    UINTN                   EfiMapCapacity; // bytes
    EFI_PHYSICAL_ADDRESS    StackTop;       // physical
} HANDOFF;

//
// EnterKernel()'s arguments, the same on every processor (BootInfo.h,
// "Kernel entry contract").
//
typedef struct {
    UINT64                  Cr3;            // the page tables Paging.c built
    UINT64                  Entry;          // virtual
    UINT64                  StackTop;       // HHDM address of the one kernel stack
    UINT64                  BootInfo;       // HHDM address of BOOT_INFO
} KERNEL_ENTRY;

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
// Memory.c
//
EFI_STATUS BlockAllocate(
    IN     BOOT_MEMORY_TYPE      Type,
    IN     EFI_ALLOCATE_TYPE     AllocateType,
    IN     UINTN                 Pages,
    IN OUT EFI_PHYSICAL_ADDRESS  *Address
);

CONST HVBOOT_BLOCK *BlockList(
    OUT UINTN  *Count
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

EFI_STATUS HandoffFill(
    IN HANDOFF                 *Handoff,
    IN CONST LOADED_KERNEL     *Kernel,
    IN CONST BOOT_FRAMEBUFFER  *Framebuffer,
    IN UINT64                  AcpiRsdp,
    IN EFI_PHYSICAL_ADDRESS    VmmPool,
    IN EFI_PHYSICAL_ADDRESS    Log
);

EFI_STATUS CheckBlocksReserved(
    VOID
);

//
// Mp.c
//
EFI_STATUS MpEnterKernel(
    IN KERNEL_ENTRY  *Entry
);

//
// Log.c
//
EFI_STATUS LogAllocate(
    OUT EFI_PHYSICAL_ADDRESS  *Log,
    OUT BOOLEAN               *Kept
);

VOID LogRingDetach(
    VOID
);

VOID EFIAPI LogPrint(
    IN UINTN        Level,
    IN CONST CHAR8  *Format,
    ...
);

//
// X64/Trampoline.nasm
//
VOID EFIAPI EnterKernel(
    IN UINT64  Cr3,
    IN UINT64  Entry,
    IN UINT64  StackTop,
    IN UINT64  BootInfo
);

#endif // HVBOOT_H_
