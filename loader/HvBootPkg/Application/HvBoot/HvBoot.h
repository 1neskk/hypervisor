/** @file HvBoot internal definitions. **/

#ifndef HVBOOT_H_
#define HVBOOT_H_

#include <Uefi.h>

#include <BootInfo.h>
#include <HvLog.h>

// On the volume the bootloader was started from.
#define KERNEL_PATH  L"\\kernel.elf"
#define CONFIG_PATH  L"\\hv.cfg"

// Reserved memory is the one type no OS uses, and BOOT_INFO's map tells the
// blocks apart. The types from 0x80000000 up make some firmware fault in
// ExitBootServices(): docs/architecture.md, "Boot and bring-up".
#define HVBOOT_MEM_TYPE  EfiReservedMemoryType

// Blocks of one type that touch are joined, so only a handful are used.
#define HVBOOT_MAX_BLOCKS  64

// All the memory the kernel allocates from (BOOT_INFO.VmmPoolPhys).
#define VMM_POOL_SIZE       SIZE_64MB

// The log ring's fixed address, so a reader on another machine finds it without
// being told. If it is taken, the ring goes anywhere and hvboot prints where.
#define HVLOG_PREFERRED_PHYS  SIZE_8GB
#define HVLOG_DATA_SIZE       SIZE_1MB
#define HVLOG_TOTAL_SIZE      (HVLOG_DATA_OFFSET + HVLOG_DATA_SIZE)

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

// EnterKernel()'s arguments, the same on every processor.
typedef struct {
    UINT64                  Cr3;            // the page tables Paging.c built
    UINT64                  Entry;          // virtual
    UINT64                  StackTop;       // HHDM address of the one kernel stack
    UINT64                  BootInfo;       // HHDM address of BOOT_INFO
} KERNEL_ENTRY;

// File.c
EFI_STATUS LoadFile(
    IN  EFI_HANDLE  ImageHandle,
    IN  CHAR16      *Path,
    OUT VOID        **Buffer,
    OUT UINTN       *Size
);

EFI_STATUS LoadFileToBlock(
    IN  EFI_HANDLE        ImageHandle,
    IN  CHAR16            *Path,
    IN  BOOT_MEMORY_TYPE  Type,
    OUT BOOT_RANGE        *Range
);

// Config.c
VOID Guest1Load(
    IN  EFI_HANDLE   ImageHandle,
    OUT BOOT_GUEST1  *Guest1
);

// Devices.c
VOID DeviceDetach(
    IN UINT32  Source
);

// Elf.c
EFI_STATUS ElfValidate(
    IN CONST VOID  *Image,
    IN UINTN       Size
);

EFI_STATUS ElfLoad(
    IN  CONST VOID     *Image,
    IN  UINTN          Size,
    OUT LOADED_KERNEL  *Kernel
);

UINT32 ElfLogReader(
    IN CONST VOID  *Image,
    IN UINTN       Size
);

// Memory.c
EFI_STATUS BlockAllocate(
    IN     BOOT_MEMORY_TYPE      Type,
    IN     EFI_ALLOCATE_TYPE     AllocateType,
    IN     UINTN                 Pages,
    IN OUT EFI_PHYSICAL_ADDRESS  *Address
);

EFI_STATUS BlockAllocateHigh(
    IN  BOOT_MEMORY_TYPE      Type,
    IN  UINTN                 Pages,
    OUT EFI_PHYSICAL_ADDRESS  *Address
);

UINT64 LargestFreeBlock(
    IN  UINT64                Low,
    IN  UINT64                High,
    OUT EFI_PHYSICAL_ADDRESS  *Base
);

VOID BlockFreeAll(
    IN BOOT_MEMORY_TYPE  Type
);

CONST HVBOOT_BLOCK *BlockList(
    OUT UINTN  *Count
);

// Paging.c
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

// SystemInfo.c
EFI_STATUS CollectFramebuffer(
    OUT BOOT_FRAMEBUFFER  *Framebuffer
);

UINT64 FindRsdp(
    VOID
);

// Handoff.c
EFI_STATUS GetMemoryMapCopy(
    OUT EFI_MEMORY_DESCRIPTOR  **Map,
    OUT UINTN                  *MapSize,
    OUT UINTN                  *DescriptorSize
);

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
    IN EFI_PHYSICAL_ADDRESS    Log,
    IN EFI_PHYSICAL_ADDRESS    ApicAccess,
    IN CONST BOOT_GUEST1       *Guest1
);

EFI_STATUS CheckBlocksReserved(
    VOID
);

// Mp.c
EFI_STATUS MpEnterKernel(
    IN KERNEL_ENTRY  *Entry
);

// Log.c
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

// X64/Trampoline.nasm
VOID EFIAPI EnterKernel(
    IN UINT64  Cr3,
    IN UINT64  Entry,
    IN UINT64  StackTop,
    IN UINT64  BootInfo
);

#endif // HVBOOT_H_
