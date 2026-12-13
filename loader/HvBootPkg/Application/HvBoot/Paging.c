#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>

#include "HvBoot.h"

//
// Page-table entry bits, 4-level paging (SDM Vol. 3A, "Linear-Address
// Translation with 4-Level Paging and 5-Level Paging"). PTE_LARGE is PS:
// a 1 GiB page in a PDPTE, a 2 MiB page in a PDE.
//
#define PTE_PRESENT    BIT0
#define PTE_WRITABLE   BIT1
#define PTE_LARGE      BIT7
#define PTE_ADDR_MASK  0x000FFFFFFFFFF000ULL

#define PAGE_TABLE_CHUNK_PAGES  64

STATIC EFI_PHYSICAL_ADDRESS  mChunkNext;
STATIC UINTN                 mChunkLeft;   // pages

STATIC EFI_STATUS AllocateTable(
    OUT UINT64  **Table
)
{
    EFI_STATUS            Status;
    EFI_PHYSICAL_ADDRESS  Address;

    if (mChunkLeft == 0) {
        Status = BlockAllocate (BootMemPageTables, AllocateAnyPages, PAGE_TABLE_CHUNK_PAGES, &mChunkNext);
        if (EFI_ERROR (Status)) {
            return Status;
        }

        mChunkLeft = PAGE_TABLE_CHUNK_PAGES;
    }

    Address = mChunkNext;
    mChunkNext += EFI_PAGE_SIZE;
    mChunkLeft--;

    ZeroMem ((VOID *)(UINTN)Address, EFI_PAGE_SIZE);
    *Table = (UINT64 *)(UINTN)Address;
    return EFI_SUCCESS;
}

/**
  Returns the table referenced by Table[Index], allocating it if needed.
**/
STATIC EFI_STATUS NextLevel(
    IN  UINT64  *Table,
    IN  UINTN   Index,
    OUT UINT64  **Next
)
{
    EFI_STATUS  Status;

    if ((Table[Index] & PTE_PRESENT) != 0) {
        if ((Table[Index] & PTE_LARGE) != 0) {
            // Already covered by a large page.
            return EFI_ALREADY_STARTED;
        }

        *Next = (UINT64 *)(UINTN)(Table[Index] & PTE_ADDR_MASK);
        return EFI_SUCCESS;
    }

    Status = AllocateTable (Next);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Table[Index] = (UINT64)(UINTN)*Next | PTE_PRESENT | PTE_WRITABLE;
    return EFI_SUCCESS;
}

EFI_STATUS PageTableCreate(
    OUT UINT64  **Pml4
)
{
    return AllocateTable (Pml4);
}

/**
  Maps [Virt, Virt + Size) to [Phys, Phys + Size) as present and writable,
  with 2 MiB pages if Large is set and 4 KiB pages otherwise.
**/
EFI_STATUS PageMap(
    IN UINT64   *Pml4,
    IN UINT64   Virt,
    IN UINT64   Phys,
    IN UINT64   Size,
    IN BOOLEAN  Large
)
{
    EFI_STATUS  Status;
    UINT64      PageSize;
    UINT64      Offset;
    UINT64      Address;
    UINT64      *Pdpt;
    UINT64      *Pd;
    UINT64      *Pt;
    UINTN       PdIndex;

    PageSize = Large ? SIZE_2MB : SIZE_4KB;
    if (((Virt | Phys | Size) & (PageSize - 1)) != 0) {
        return EFI_INVALID_PARAMETER;
    }

    for (Offset = 0; Offset < Size; Offset += PageSize) {
        Address = Virt + Offset;

        Status = NextLevel (Pml4, (UINTN)RShiftU64 (Address, 39) & 0x1FF, &Pdpt);
        if (EFI_ERROR (Status)) {
            return Status;
        }

        Status = NextLevel (Pdpt, (UINTN)RShiftU64 (Address, 30) & 0x1FF, &Pd);
        if (EFI_ERROR (Status)) {
            return Status;
        }

        PdIndex = (UINTN)RShiftU64 (Address, 21) & 0x1FF;

        if (Large) {
            if ((Pd[PdIndex] & PTE_PRESENT) != 0) {
                return EFI_ALREADY_STARTED;
            }

            Pd[PdIndex] = (Phys + Offset) | PTE_PRESENT | PTE_WRITABLE | PTE_LARGE;
            continue;
        }

        Status = NextLevel (Pd, PdIndex, &Pt);
        if (EFI_ERROR (Status)) {
            return Status;
        }

        Pt[(UINTN)RShiftU64 (Address, 12) & 0x1FF] = (Phys + Offset) | PTE_PRESENT | PTE_WRITABLE;
    }

    return EFI_SUCCESS;
}

/**
  Builds the tables the kernel starts with: identity and HHDM maps of
  [0, MaxPhys) with 2 MiB pages, plus the kernel image with 4 KiB pages.

  @param[in]  MaxPhys  Top of physical memory to map, 1 GiB aligned.
**/
EFI_STATUS BuildKernelPageTables(
    IN  CONST LOADED_KERNEL  *Kernel,
    IN  UINT64               MaxPhys,
    OUT UINT64               **Pml4
)
{
    EFI_STATUS  Status;

    Status = PageTableCreate (Pml4);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Status = PageMap (*Pml4, 0, 0, MaxPhys, TRUE);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Identity map failed: %r\n", Status);
        return Status;
    }

    Status = PageMap (*Pml4, HHDM_BASE, 0, MaxPhys, TRUE);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "HHDM map failed: %r\n", Status);
        return Status;
    }

    Status = PageMap (*Pml4, Kernel->VirtBase, Kernel->PhysBase, Kernel->Size, FALSE);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Kernel map failed: %r\n", Status);
        return Status;
    }

    LogPrint (DEBUG_INFO, "Page tables at %p (identity + HHDM up to %Lx).\n", *Pml4, MaxPhys);
    return EFI_SUCCESS;
}
