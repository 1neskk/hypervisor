#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "HvBoot.h"

//
// Extra descriptors reserved on top of the current map size: the boot data
// allocations below, and whatever runs before HandoffFill() takes the map,
// split a few more regions.
//
#define MEMORY_MAP_SLACK  32

//
// Extra BOOT_INFO regions on top of one per descriptor: labeling a
// handed-over block can split the descriptor it sits in into three.
//
#define BLOCK_REGION_SLACK  (2 * HVBOOT_MAX_BLOCKS)

/**
  Returns a pool copy of the current memory map.
**/
STATIC EFI_STATUS GetMemoryMapCopy(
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

        // Room for the pool allocation itself splitting a region.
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

/**
  Computes the end of the physical range the identity and HHDM maps cover:
  the highest memory map address or framebuffer end, rounded up to 1 GiB.
**/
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

/**
  Reserves the VMM's memory pool: VMM_POOL_SIZE bytes, physically
  contiguous, anywhere in RAM.  The kernel's frame allocator manages it.
**/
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

/**
  Allocates everything the handoff needs: the BOOT_INFO and its memory-map
  array (one block), the kernel stack, and a buffer for the UEFI memory map
  that HandoffFill() translates. The kernel's map lists the first two as
  BootMemBootData.

  BOOT_INFO's map has room for the map as it is now plus MEMORY_MAP_SLACK
  descriptors, which covers the console pool LogPrint() can use while it
  draws on screen. Allocate nothing else between this call and
  HandoffFill().
**/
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

        // hvboot's own blocks (HVBOOT_MEM_TYPE) are labeled by address in
        // TranslateMemoryMap(); the rest of the reserved memory is the
        // firmware's.
        default:
            return BootMemReserved;
    }
}

/**
  Sorts the UEFI memory map by PhysicalStart, in place. The UEFI spec does
  not promise any order, and firmware does not always keep one: OVMF with
  more than about 3 GiB lists the RAM above 4 GiB before the PCIe ECAM and
  flash windows below it. The kernel requires an ascending map.

  Insertion sort: the map is short and nearly sorted.
**/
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

    // Firmware descriptors are 40 or 48 bytes; anything this large is left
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

/**
  Appends [Base, Base + Length) to Regions as Type, merged into the last
  region if that one has the same type and ends at Base.

  @return FALSE if Regions is full.
**/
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

/**
  Converts the UEFI memory map into BOOT_MEMORY_REGIONs, merging adjacent
  regions of the same type. hvboot's own blocks (BlockList()) sit inside
  HVBOOT_MEM_TYPE descriptors; each gets the type it was allocated for.

  @return The number of regions written.
**/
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

        // One piece per stretch of the descriptor that is all one block, or
        // all outside the blocks. Blocks never overlap.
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

    // A block outside HVBOOT_MEM_TYPE descriptors is missing from the map,
    // and if it is the kernel, its page tables or BOOT_INFO, the kernel stops.
    BlockBytes = 0;
    for (Index = 0; Index < BlockCount; Index++) {
        BlockBytes += Blocks[Index].Length;
    }

    if (Labeled != BlockBytes) {
        LogPrint (DEBUG_ERROR, "Memory map holds %Lx of the %Lx bytes hvboot hands over.\n", Labeled, BlockBytes);
    }

    return Count;
}

/**
  Fills in BOOT_INFO from a snapshot of the UEFI memory map. Boot services
  keep running: the kernel returns to hvboot on every processor (BootInfo.h,
  "Kernel entry contract").
**/
EFI_STATUS HandoffFill(
    IN HANDOFF                 *Handoff,
    IN CONST LOADED_KERNEL     *Kernel,
    IN CONST BOOT_FRAMEBUFFER  *Framebuffer,
    IN UINT64                  AcpiRsdp,
    IN EFI_PHYSICAL_ADDRESS    VmmPool,
    IN EFI_PHYSICAL_ADDRESS    Log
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

    LogPrint (
        DEBUG_INFO,
        "BootInfo filled from a %Lu-byte memory map, %Lu regions.\n",
        (UINT64)MapSize,
        BootInfo->MemoryMapCount
    );

    return EFI_SUCCESS;
}

/**
  Checks, in a fresh UEFI memory map, that every block hvboot handed to the
  kernel (BlockList()) is still wholly EfiReservedMemoryType. That map is the
  one the OS the firmware boots next gets, and reserved memory is the type
  no OS uses (UEFI 2.10, "Memory Type Usage after ExitBootServices()").

  A block may span several reserved descriptors, so each block counts the
  reserved bytes it overlaps; descriptors never overlap each other.

  @retval EFI_SUCCESS        Every block is reserved.
  @retval EFI_NOT_FOUND      Some block is not; the log names each one.
**/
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
