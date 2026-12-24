#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "HvBoot.h"

// Every block hvboot hands to the kernel. They all have one UEFI type, so only
// this list tells them apart. Blocks never overlap.
STATIC HVBOOT_BLOCK  mBlocks[HVBOOT_MAX_BLOCKS];
STATIC UINTN         mBlockCount;

// Allocates HVBOOT_MEM_TYPE pages that outlive hvboot, and records them so that
// BOOT_INFO's memory map lists them as Type.
EFI_STATUS BlockAllocate(
    IN     BOOT_MEMORY_TYPE      Type,
    IN     EFI_ALLOCATE_TYPE     AllocateType,
    IN     UINTN                 Pages,
    IN OUT EFI_PHYSICAL_ADDRESS  *Address
)
{
    EFI_STATUS    Status;
    HVBOOT_BLOCK  *Block;
    UINT64        Length;
    UINTN         Index;

    Status = gBS->AllocatePages (AllocateType, HVBOOT_MEM_TYPE, Pages, Address);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Length = EFI_PAGES_TO_SIZE (Pages);

    // Grow a touching block of the same type, so runs of allocations take one
    // entry.
    for (Index = 0; Index < mBlockCount; Index++) {
        Block = &mBlocks[Index];
        if (Block->Type != Type) {
            continue;
        }

        if (Block->Base + Block->Length == *Address) {
            Block->Length += Length;
            return EFI_SUCCESS;
        }

        if (*Address + Length == Block->Base) {
            Block->Base = *Address;
            Block->Length += Length;
            return EFI_SUCCESS;
        }
    }

    if (mBlockCount == HVBOOT_MAX_BLOCKS) {
        gBS->FreePages (*Address, Pages);
        LogPrint (DEBUG_ERROR, "More than %u separate blocks to hand over.\n", (UINT32)HVBOOT_MAX_BLOCKS);
        return EFI_OUT_OF_RESOURCES;
    }

    mBlocks[mBlockCount].Base = *Address;
    mBlocks[mBlockCount].Length = Length;
    mBlocks[mBlockCount].Type = Type;
    mBlockCount++;
    return EFI_SUCCESS;
}

// The size of the largest free block in [Low, High), or 0.
UINT64 LargestFreeBlock(
    IN  UINT64                Low,
    IN  UINT64                High,
    OUT EFI_PHYSICAL_ADDRESS  *Base
)
{
    EFI_MEMORY_DESCRIPTOR  *Map;
    EFI_MEMORY_DESCRIPTOR  *Descriptor;
    UINTN                  MapSize;
    UINTN                  DescriptorSize;
    UINTN                  Offset;
    UINT64                 Start;
    UINT64                 End;
    UINT64                 Largest;

    if (EFI_ERROR (GetMemoryMapCopy (&Map, &MapSize, &DescriptorSize))) {
        return 0;
    }

    Largest = 0;
    for (Offset = 0; Offset < MapSize; Offset += DescriptorSize) {
        Descriptor = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
        if (Descriptor->Type != EfiConventionalMemory) {
            continue;
        }

        Start = MAX (Low, Descriptor->PhysicalStart);
        End = MIN (High, Descriptor->PhysicalStart + EFI_PAGES_TO_SIZE ((UINTN)Descriptor->NumberOfPages));
        if (Start < End && End - Start > Largest) {
            Largest = End - Start;
            *Base = Start;
        }
    }

    FreePool (Map);
    return Largest;
}

// Allocates above 4 GiB if there is room. UEFI prefers the memory below, and that
// is all that boot loaders such as GRUB can use.
EFI_STATUS BlockAllocateHigh(
    IN  BOOT_MEMORY_TYPE      Type,
    IN  UINTN                 Pages,
    OUT EFI_PHYSICAL_ADDRESS  *Address
)
{
    EFI_PHYSICAL_ADDRESS  Base;
    UINT64                Free;

    Free = LargestFreeBlock (SIZE_4GB, MAX_UINT64, &Base);
    if (Free >= EFI_PAGES_TO_SIZE (Pages)) {
        *Address = Base + Free - EFI_PAGES_TO_SIZE (Pages);
        if (!EFI_ERROR (BlockAllocate (Type, AllocateAddress, Pages, Address))) {
            return EFI_SUCCESS;
        }
    }

    return BlockAllocate (Type, AllocateAnyPages, Pages, Address);
}

// Gives back every block of that type.
VOID BlockFreeAll(
    IN BOOT_MEMORY_TYPE  Type
)
{
    UINTN  Index;
    UINTN  Kept;

    Kept = 0;
    for (Index = 0; Index < mBlockCount; Index++) {
        if (mBlocks[Index].Type == Type) {
            gBS->FreePages (mBlocks[Index].Base, EFI_SIZE_TO_PAGES (mBlocks[Index].Length));
        } else {
            mBlocks[Kept++] = mBlocks[Index];
        }
    }

    mBlockCount = Kept;
}

// Calls no boot service.
CONST HVBOOT_BLOCK *BlockList(
    OUT UINTN  *Count
)
{
    *Count = mBlockCount;
    return mBlocks;
}
