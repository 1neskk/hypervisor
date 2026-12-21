#include <Uefi.h>
#include <Library/DebugLib.h>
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

// Calls no boot service.
CONST HVBOOT_BLOCK *BlockList(
    OUT UINTN  *Count
)
{
    *Count = mBlockCount;
    return mBlocks;
}
