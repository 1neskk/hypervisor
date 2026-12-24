#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "HvBoot.h"

// Extra descriptors on top of the current map size. Allocations before
// HandoffFill() takes the map split a few more regions.
#define MEMORY_MAP_SLACK  32

// Labeling a handed-over block can split its descriptor into three.
#define BLOCK_REGION_SLACK  (2 * HVBOOT_MAX_BLOCKS)

// The caller frees *Map with FreePool().
EFI_STATUS GetMemoryMapCopy(
    OUT EFI_MEMORY_DESCRIPTOR  **Map,
    OUT UINTN                  *MapSize,
    OUT UINTN                  *DescriptorSize
)
{
    EFI_STATUS  Status;
    UINTN       Size;
    UINTN       MapKey;
    UINT32      DescriptorVersion;

    *Map = NULL;
    Size = 0;

    for ( ; ; ) {
        Status = gBS->GetMemoryMap (&Size, *Map, &MapKey, DescriptorSize, &DescriptorVersion);
        if (Status != EFI_BUFFER_TOO_SMALL) {
            break;
        }

        if (*Map != NULL) {
            FreePool (*Map);
        }

        // The pool allocation itself may split a region.
        Size += 4 * sizeof (EFI_MEMORY_DESCRIPTOR);
        *Map = AllocatePool (Size);
        if (*Map == NULL) {
            return EFI_OUT_OF_RESOURCES;
        }
    }

    if (EFI_ERROR (Status)) {
        if (*Map != NULL) {
            FreePool (*Map);
            *Map = NULL;
        }

        return Status;
    }

    *MapSize = Size;
    return EFI_SUCCESS;
}

// The end of what the identity and HHDM maps cover: the highest memory map
// address or framebuffer end, rounded up to 1 GiB.
EFI_STATUS GetMaxPhysicalAddress(
    IN  CONST BOOT_FRAMEBUFFER  *Framebuffer,
    OUT UINT64                  *MaxPhys
)
{
    EFI_STATUS             Status;
    EFI_MEMORY_DESCRIPTOR  *Map;
    EFI_MEMORY_DESCRIPTOR  *Descriptor;
    UINTN                  MapSize;
    UINTN                  DescriptorSize;
    UINTN                  Offset;
    UINT64                 Max;

    Status = GetMemoryMapCopy (&Map, &MapSize, &DescriptorSize);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Max = 0;
    for (Offset = 0; Offset < MapSize; Offset += DescriptorSize) {
        Descriptor = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
        Max = MAX (Max, Descriptor->PhysicalStart + EFI_PAGES_TO_SIZE ((UINTN)Descriptor->NumberOfPages));
    }

    FreePool (Map);

    if (Framebuffer->Base != 0) {
        Max = MAX (Max, Framebuffer->Base + Framebuffer->Size);
    }

    Max = ALIGN_VALUE (Max, SIZE_1GB);
    if (Max > MAX_PHYS_LIMIT) {
        LogPrint (DEBUG_ERROR, "Physical address space ends at %Lx, above the HHDM limit.\n", Max);
        return EFI_UNSUPPORTED;
    }

    *MaxPhys = Max;
    return EFI_SUCCESS;
}

// VMM_POOL_SIZE contiguous bytes, which the kernel's frame allocator manages.
EFI_STATUS VmmPoolAllocate(
    OUT EFI_PHYSICAL_ADDRESS  *VmmPool
)
{
    EFI_STATUS  Status;

    Status = BlockAllocate (BootMemVmmPool, AllocateAnyPages, EFI_SIZE_TO_PAGES (VMM_POOL_SIZE), VmmPool);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    LogPrint (DEBUG_INFO, "VMM pool at %Lx, %Lu MiB.\n", *VmmPool, (UINT64)VMM_POOL_SIZE / SIZE_1MB);
    return EFI_SUCCESS;
}

// Allocates BOOT_INFO with its map, the kernel stack and a UEFI map buffer.
// Allocate nothing between this and HandoffFill(). MEMORY_MAP_SLACK covers what
// LogPrint() may allocate while it draws.
EFI_STATUS HandoffAllocate(
    OUT HANDOFF  *Handoff
)
{
    EFI_STATUS             Status;
    EFI_MEMORY_DESCRIPTOR  *Map;
    UINTN                  MapSize;
    UINTN                  DescriptorSize;
    UINTN                  BootDataSize;
    EFI_PHYSICAL_ADDRESS   BootData;
    EFI_PHYSICAL_ADDRESS   Stack;

    ZeroMem (Handoff, sizeof (*Handoff));

    Status = GetMemoryMapCopy (&Map, &MapSize, &DescriptorSize);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    FreePool (Map);

    Handoff->EfiMapCapacity = MapSize + MEMORY_MAP_SLACK * DescriptorSize;
    Handoff->RegionCapacity = Handoff->EfiMapCapacity / DescriptorSize + BLOCK_REGION_SLACK;

    Handoff->EfiMap = AllocatePool (Handoff->EfiMapCapacity);
    if (Handoff->EfiMap == NULL) {
        return EFI_OUT_OF_RESOURCES;
    }

    BootDataSize = sizeof (BOOT_INFO) + Handoff->RegionCapacity * sizeof (BOOT_MEMORY_REGION);
    Status = BlockAllocate (BootMemBootData, AllocateAnyPages, EFI_SIZE_TO_PAGES (BootDataSize), &BootData);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Status = BlockAllocate (BootMemBootData, AllocateAnyPages, EFI_SIZE_TO_PAGES (KERNEL_STACK_SIZE), &Stack);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Handoff->BootInfo = (BOOT_INFO *)(UINTN)BootData;
    Handoff->Regions = (BOOT_MEMORY_REGION *)(Handoff->BootInfo + 1);
    Handoff->StackTop = Stack + KERNEL_STACK_SIZE;

    ZeroMem (Handoff->BootInfo, BootDataSize);

    LogPrint (
        DEBUG_INFO,
        "BootInfo at %p, stack top %Lx, room for %u map entries.\n",
        Handoff->BootInfo,
        Handoff->StackTop,
        (UINT32)Handoff->RegionCapacity
    );

    return EFI_SUCCESS;
}

STATIC UINT32 TranslateMemoryType(
    IN UINT32  Type
)
{
    switch (Type) {
        case EfiConventionalMemory:
        case EfiBootServicesCode:
        case EfiBootServicesData:
            return BootMemUsable;

        case EfiLoaderCode:
        case EfiLoaderData:
            return BootMemBootloaderReclaimable;

        case EfiACPIReclaimMemory:
            return BootMemAcpiReclaim;

        case EfiACPIMemoryNVS:
            return BootMemAcpiNvs;

        case EfiMemoryMappedIO:
        case EfiMemoryMappedIOPortSpace:
            return BootMemMmio;

        case EfiRuntimeServicesCode:
        case EfiRuntimeServicesData:
            return BootMemRuntimeServices;

        // TranslateMemoryMap() labels hvboot's own blocks by address. The rest
        // of the reserved memory is the firmware's.
        default:
            return BootMemReserved;
    }
}

// UEFI promises no order, and OVMF with over 3 GiB lists the RAM above 4 GiB
// first, but the kernel needs an ascending map. Insertion sort, because the map
// is short and nearly sorted.
STATIC VOID SortMemoryMap(
    IN OUT EFI_MEMORY_DESCRIPTOR  *Map,
    IN     UINTN                  MapSize,
    IN     UINTN                  DescriptorSize
)
{
    UINT64                 Temp[16];   // one descriptor; UINT64 keeps it aligned
    EFI_MEMORY_DESCRIPTOR  *Held;
    EFI_MEMORY_DESCRIPTOR  *Before;
    UINTN                  Count;
    UINTN                  Index;
    UINTN                  Slot;

    // Firmware descriptors are 40 or 48 bytes. Anything this large stays
    // unsorted, and the kernel's ordering check reports it.
    if (DescriptorSize > sizeof (Temp)) {
        return;
    }

    Held = (EFI_MEMORY_DESCRIPTOR *)Temp;
    Count = MapSize / DescriptorSize;

    for (Index = 1; Index < Count; Index++) {
        CopyMem (Held, (UINT8 *)Map + Index * DescriptorSize, DescriptorSize);

        for (Slot = Index; Slot > 0; Slot--) {
            Before = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + (Slot - 1) * DescriptorSize);
            if (Before->PhysicalStart <= Held->PhysicalStart) {
                break;
            }

            CopyMem ((UINT8 *)Map + Slot * DescriptorSize, Before, DescriptorSize);
        }

        CopyMem ((UINT8 *)Map + Slot * DescriptorSize, Held, DescriptorSize);
    }
}

// Merges with the last region if it has the same type and ends at Base. Returns
// FALSE if Regions is full.
STATIC BOOLEAN AppendRegion(
    IN OUT BOOT_MEMORY_REGION  *Regions,
    IN OUT UINTN               *Count,
    IN     UINTN               Capacity,
    IN     UINT64              Base,
    IN     UINT64              Length,
    IN     UINT32              Type
)
{
    BOOT_MEMORY_REGION  *Last;

    if (*Count > 0) {
        Last = &Regions[*Count - 1];
        if (Last->Type == Type && Last->Base + Last->Length == Base) {
            Last->Length += Length;
            return TRUE;
        }
    }

    if (*Count == Capacity) {
        return FALSE;
    }

    Regions[*Count].Base = Base;
    Regions[*Count].Length = Length;
    Regions[*Count].Type = Type;
    Regions[*Count].Reserved = 0;
    (*Count)++;
    return TRUE;
}

// Merges adjacent regions of one type, and gives each of hvboot's own blocks the
// type it was allocated for. Returns the number of regions written.
STATIC UINTN TranslateMemoryMap(
    IN  CONST EFI_MEMORY_DESCRIPTOR  *Map,
    IN  UINTN                        MapSize,
    IN  UINTN                        DescriptorSize,
    OUT BOOT_MEMORY_REGION           *Regions,
    IN  UINTN                        Capacity
)
{
    CONST EFI_MEMORY_DESCRIPTOR  *Descriptor;
    CONST HVBOOT_BLOCK           *Blocks;
    UINTN                        BlockCount;
    UINTN                        Index;
    UINTN                        Offset;
    UINTN                        Count;
    UINT64                       Base;
    UINT64                       End;
    UINT64                       PieceEnd;
    UINT32                       PieceType;
    UINT32                       Type;
    UINT64                       Labeled;
    UINT64                       BlockBytes;

    Blocks = BlockList (&BlockCount);
    Count = 0;
    Labeled = 0;

    // Step by DescriptorSize: it may be larger than sizeof (EFI_MEMORY_DESCRIPTOR).
    for (Offset = 0; Offset + DescriptorSize <= MapSize; Offset += DescriptorSize) {
        Descriptor = (CONST EFI_MEMORY_DESCRIPTOR *)((CONST UINT8 *)Map + Offset);
        Base = Descriptor->PhysicalStart;
        End = Base + EFI_PAGES_TO_SIZE ((UINTN)Descriptor->NumberOfPages);
        Type = TranslateMemoryType (Descriptor->Type);

        // One piece per stretch that is all one block, or all outside them.
        while (Base < End) {
            PieceEnd = End;
            PieceType = Type;

            for (Index = 0; Descriptor->Type == HVBOOT_MEM_TYPE && Index < BlockCount; Index++) {
                if (Blocks[Index].Base <= Base && Base < Blocks[Index].Base + Blocks[Index].Length) {
                    PieceEnd = MIN (End, Blocks[Index].Base + Blocks[Index].Length);
                    PieceType = Blocks[Index].Type;
                    Labeled += PieceEnd - Base;
                    break;
                }

                // Firmware memory ends where the next block starts.
                if (Base < Blocks[Index].Base && Blocks[Index].Base < PieceEnd) {
                    PieceEnd = Blocks[Index].Base;
                }
            }

            if (!AppendRegion (Regions, &Count, Capacity, Base, PieceEnd - Base, PieceType)) {
                LogPrint (DEBUG_ERROR, "Memory map cut short at %Lu regions.\n", (UINT64)Count);
                return Count;
            }

            Base = PieceEnd;
        }
    }

    // A block outside HVBOOT_MEM_TYPE descriptors is missing from the map, and
    // the kernel may stop on it.
    BlockBytes = 0;
    for (Index = 0; Index < BlockCount; Index++) {
        BlockBytes += Blocks[Index].Length;
    }

    if (Labeled != BlockBytes) {
        LogPrint (DEBUG_ERROR, "Memory map holds %Lx of the %Lx bytes hvboot hands over.\n", Labeled, BlockBytes);
    }

    return Count;
}

// Fills BOOT_INFO from a snapshot of the UEFI map. Boot services keep running.
EFI_STATUS HandoffFill(
    IN HANDOFF                 *Handoff,
    IN CONST LOADED_KERNEL     *Kernel,
    IN CONST BOOT_FRAMEBUFFER  *Framebuffer,
    IN UINT64                  AcpiRsdp,
    IN EFI_PHYSICAL_ADDRESS    VmmPool,
    IN EFI_PHYSICAL_ADDRESS    Log,
    IN EFI_PHYSICAL_ADDRESS    ApicAccess,
    IN CONST BOOT_GUEST1       *Guest1
)
{
    EFI_STATUS  Status;
    UINTN       MapSize;
    UINTN       MapKey;
    UINTN       DescriptorSize;
    UINT32      DescriptorVersion;
    BOOT_INFO   *BootInfo;

    MapSize = Handoff->EfiMapCapacity;
    Status = gBS->GetMemoryMap (&MapSize, Handoff->EfiMap, &MapKey, &DescriptorSize, &DescriptorVersion);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    BootInfo = Handoff->BootInfo;

    BootInfo->Magic = BOOT_INFO_MAGIC;
    BootInfo->Version = BOOT_INFO_VERSION;
    BootInfo->Size = sizeof (BOOT_INFO);
    BootInfo->HhdmOffset = HHDM_BASE;
    BootInfo->KernelPhysBase = Kernel->PhysBase;
    BootInfo->KernelVirtBase = Kernel->VirtBase;
    BootInfo->KernelSize = Kernel->Size;
    BootInfo->MemoryMap = (UINT64)(UINTN)Handoff->Regions;
    SortMemoryMap (Handoff->EfiMap, MapSize, DescriptorSize);
    BootInfo->MemoryMapCount = TranslateMemoryMap (
                                   Handoff->EfiMap,
                                   MapSize,
                                   DescriptorSize,
                                   Handoff->Regions,
                                   Handoff->RegionCapacity
                               );
    CopyMem (&BootInfo->Framebuffer, Framebuffer, sizeof (BOOT_FRAMEBUFFER));
    BootInfo->AcpiRsdp = AcpiRsdp;
    BootInfo->VmmPoolPhys = VmmPool;
    BootInfo->VmmPoolSize = VMM_POOL_SIZE;
    BootInfo->LogPhys = Log;
    BootInfo->LogSize = (Log != 0) ? HVLOG_TOTAL_SIZE : 0;
    BootInfo->ApicAccessPhys = ApicAccess;
    CopyMem (&BootInfo->Guest1, Guest1, sizeof (BOOT_GUEST1));

    LogPrint (
        DEBUG_INFO,
        "BootInfo filled from a %Lu-byte memory map, %Lu regions.\n",
        (UINT64)MapSize,
        BootInfo->MemoryMapCount
    );

    return EFI_SUCCESS;
}

// Checks that a fresh UEFI map, the one the OS gets, still lists every block as
// reserved. A block may span several descriptors, so count the bytes they cover.
// UEFI 2.10, "Memory Type Usage after ExitBootServices()"
EFI_STATUS CheckBlocksReserved(
    VOID
)
{
    EFI_STATUS             Status;
    EFI_MEMORY_DESCRIPTOR  *Map;
    EFI_MEMORY_DESCRIPTOR  *Descriptor;
    UINTN                  MapSize;
    UINTN                  DescriptorSize;
    UINTN                  Offset;
    CONST HVBOOT_BLOCK     *Blocks;
    UINTN                  BlockCount;
    UINTN                  Index;
    UINT64                 BlockEnd;
    UINT64                 Start;
    UINT64                 End;
    UINT64                 Reserved;
    UINT64                 Total;
    BOOLEAN                AllReserved;

    Status = GetMemoryMapCopy (&Map, &MapSize, &DescriptorSize);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Could not read the memory map to check reserved memory: %r\n", Status);
        return Status;
    }

    Blocks = BlockList (&BlockCount);
    Total = 0;
    AllReserved = TRUE;

    for (Index = 0; Index < BlockCount; Index++) {
        BlockEnd = Blocks[Index].Base + Blocks[Index].Length;
        Reserved = 0;

        for (Offset = 0; Offset + DescriptorSize <= MapSize; Offset += DescriptorSize) {
            Descriptor = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
            if (Descriptor->Type != EfiReservedMemoryType) {
                continue;
            }

            Start = MAX (Blocks[Index].Base, Descriptor->PhysicalStart);
            End = MIN (BlockEnd, Descriptor->PhysicalStart + EFI_PAGES_TO_SIZE ((UINTN)Descriptor->NumberOfPages));
            if (Start < End) {
                Reserved += End - Start;
            }
        }

        if (Reserved != Blocks[Index].Length) {
            LogPrint (
                DEBUG_ERROR,
                "Block %Lx-%Lx (type %u) is only %Lu of %Lu KiB reserved in the firmware memory map.\n",
                Blocks[Index].Base,
                BlockEnd,
                (UINT32)Blocks[Index].Type,
                Reserved / SIZE_1KB,
                Blocks[Index].Length / SIZE_1KB
            );
            AllReserved = FALSE;
        }

        Total += Blocks[Index].Length;
    }

    FreePool (Map);

    if (!AllReserved) {
        return EFI_NOT_FOUND;
    }

    LogPrint (
        DEBUG_INFO,
        "Firmware memory map still reserves all %Lu blocks (%Lu KiB) handed to the VMM.\n",
        (UINT64)BlockCount,
        Total / SIZE_1KB
    );
    return EFI_SUCCESS;
}
