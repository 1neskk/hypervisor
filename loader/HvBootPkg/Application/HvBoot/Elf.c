#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "HvBoot.h"
#include "Elf64.h"

#define PAGE_MASK  ((UINT64)EFI_PAGE_MASK)

STATIC CONST ELF64_PHDR *ElfPhdr(
    IN CONST VOID  *Image,
    IN UINTN       Index
)
{
    CONST ELF64_EHDR *Ehdr = Image;

    return (CONST ELF64_PHDR *)((CONST UINT8 *)Image + Ehdr->e_phoff + Index * Ehdr->e_phentsize);
}

/**
  Checks that Image is an x86_64 ET_EXEC whose PT_LOAD segments all live in
  the higher half and fit inside the file.
**/
EFI_STATUS ElfValidate(
    IN CONST VOID  *Image,
    IN UINTN       Size
)
{
    CONST ELF64_EHDR  *Ehdr = Image;
    CONST ELF64_PHDR  *Phdr;
    UINTN             Index;
    UINTN             LoadCount;
    BOOLEAN           EntryFound;

    if (Size < sizeof (ELF64_EHDR)) {
        return EFI_LOAD_ERROR;
    }

    if (Ehdr->e_ident[0] != ELFMAG0 || Ehdr->e_ident[1] != ELFMAG1 ||
        Ehdr->e_ident[2] != ELFMAG2 || Ehdr->e_ident[3] != ELFMAG3) {
        DEBUG ((DEBUG_ERROR, "[-] Bad ELF magic.\n"));
        return EFI_LOAD_ERROR;
    }

    if (Ehdr->e_ident[EI_CLASS] != ELFCLASS64 || Ehdr->e_ident[EI_DATA] != ELFDATA2LSB ||
        Ehdr->e_ident[EI_VERSION] != EV_CURRENT) {
        DEBUG ((DEBUG_ERROR, "[-] Not a little-endian ELF64 file.\n"));
        return EFI_UNSUPPORTED;
    }

    if (Ehdr->e_type != ET_EXEC || Ehdr->e_machine != EM_X86_64) {
        DEBUG ((DEBUG_ERROR, "[-] Not an x86_64 ET_EXEC (type %u, machine %u).\n", Ehdr->e_type, Ehdr->e_machine));
        return EFI_UNSUPPORTED;
    }

    if (Ehdr->e_phentsize != sizeof (ELF64_PHDR) || Ehdr->e_phnum == 0 ||
        Ehdr->e_phoff > Size || (UINT64)Ehdr->e_phnum * sizeof (ELF64_PHDR) > Size - Ehdr->e_phoff) {
        DEBUG ((DEBUG_ERROR, "[-] Bad program header table.\n"));
        return EFI_LOAD_ERROR;
    }

    LoadCount = 0;
    EntryFound = FALSE;

    for (Index = 0; Index < Ehdr->e_phnum; Index++) {
        Phdr = ElfPhdr (Image, Index);
        if (Phdr->p_type != PT_LOAD || Phdr->p_memsz == 0) {
            continue;
        }

        if (Phdr->p_filesz > Phdr->p_memsz ||
            Phdr->p_offset > Size || Phdr->p_filesz > Size - Phdr->p_offset) {
            DEBUG ((DEBUG_ERROR, "[-] Segment %u lies outside the file.\n", (UINT32)Index));
            return EFI_LOAD_ERROR;
        }

        if (Phdr->p_vaddr < KERNEL_VIRT_MIN || Phdr->p_memsz > (MAX_UINT64 - Phdr->p_vaddr)) {
            DEBUG ((DEBUG_ERROR, "[-] Segment %u at %Lx is not in the kernel range.\n", (UINT32)Index, Phdr->p_vaddr));
            return EFI_UNSUPPORTED;
        }

        if (Ehdr->e_entry >= Phdr->p_vaddr && Ehdr->e_entry - Phdr->p_vaddr < Phdr->p_memsz) {
            EntryFound = TRUE;
        }

        LoadCount++;
    }

    if (LoadCount == 0 || !EntryFound) {
        DEBUG ((DEBUG_ERROR, "[-] No loadable segment contains the entry point %Lx.\n", Ehdr->e_entry));
        return EFI_LOAD_ERROR;
    }

    return EFI_SUCCESS;
}

/**
  Copies the PT_LOAD segments of a validated image into one physically
  contiguous HVBOOT_MEM_KERNEL block, zeroing the .bss parts.
**/
EFI_STATUS ElfLoad(
    IN  CONST VOID     *Image,
    IN  UINTN          Size,
    OUT LOADED_KERNEL  *Kernel
)
{
    EFI_STATUS            Status;
    CONST ELF64_EHDR      *Ehdr = Image;
    CONST ELF64_PHDR      *Phdr;
    UINTN                 Index;
    UINT64                VirtLow;
    UINT64                VirtHigh;
    UINTN                 Pages;
    EFI_PHYSICAL_ADDRESS  PhysBase;

    VirtLow = MAX_UINT64;
    VirtHigh = 0;

    for (Index = 0; Index < Ehdr->e_phnum; Index++) {
        Phdr = ElfPhdr (Image, Index);
        if (Phdr->p_type != PT_LOAD || Phdr->p_memsz == 0) {
            continue;
        }

        VirtLow = MIN (VirtLow, Phdr->p_vaddr);
        VirtHigh = MAX (VirtHigh, Phdr->p_vaddr + Phdr->p_memsz);
    }

    VirtLow &= ~PAGE_MASK;
    VirtHigh = (VirtHigh + PAGE_MASK) & ~PAGE_MASK;
    if (VirtHigh == 0) {
        // The image ends in the very last page of the address space.
        return EFI_UNSUPPORTED;
    }

    Pages = EFI_SIZE_TO_PAGES (VirtHigh - VirtLow);

    Status = gBS->AllocatePages (AllocateAnyPages, HVBOOT_MEM_KERNEL, Pages, &PhysBase);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    ZeroMem ((VOID *)(UINTN)PhysBase, EFI_PAGES_TO_SIZE (Pages));

    for (Index = 0; Index < Ehdr->e_phnum; Index++) {
        Phdr = ElfPhdr (Image, Index);
        if (Phdr->p_type != PT_LOAD || Phdr->p_memsz == 0) {
            continue;
        }

        CopyMem (
            (VOID *)(UINTN)(PhysBase + (Phdr->p_vaddr - VirtLow)),
            (CONST UINT8 *)Image + Phdr->p_offset,
            (UINTN)Phdr->p_filesz
        );

        DEBUG ((
            DEBUG_INFO,
            "[+] PT_LOAD %Lx..%Lx (file %Lx bytes) -> phys %Lx\n",
            Phdr->p_vaddr,
            Phdr->p_vaddr + Phdr->p_memsz,
            Phdr->p_filesz,
            PhysBase + (Phdr->p_vaddr - VirtLow)
        ));
    }

    Kernel->Entry = Ehdr->e_entry;
    Kernel->PhysBase = PhysBase;
    Kernel->VirtBase = VirtLow;
    Kernel->Size = EFI_PAGES_TO_SIZE (Pages);

    DEBUG ((
        DEBUG_INFO,
        "[+] Kernel loaded: virt %Lx, phys %Lx, %Lu bytes, entry %Lx.\n",
        Kernel->VirtBase,
        Kernel->PhysBase,
        Kernel->Size,
        Kernel->Entry
    ));

    return EFI_SUCCESS;
}
