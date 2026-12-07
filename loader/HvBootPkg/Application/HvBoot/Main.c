#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "HvBoot.h"

EFI_STATUS EFIAPI UefiMain(
    IN EFI_HANDLE        ImageHandle,
    IN EFI_SYSTEM_TABLE  *SystemTable
)
{
    EFI_STATUS        Status;
    VOID              *File;
    UINTN             FileSize;
    LOADED_KERNEL     Kernel;
    BOOT_FRAMEBUFFER  Framebuffer;
    UINT64            AcpiRsdp;
    UINT64            MaxPhys;
    UINT64            *Pml4;
    HANDOFF           Handoff;
    EFI_PHYSICAL_ADDRESS  VmmPool;

    DEBUG ((DEBUG_INFO, "[+] HvBoot started.\n"));

    gBS->SetWatchdogTimer (0, 0, 0, NULL);

    // The page tables we build are 4-level only.
    if ((AsmReadCr4 () & BIT12) != 0) {
        DEBUG ((DEBUG_ERROR, "[-] 5-level paging (CR4.LA57) is enabled; unsupported.\n"));
        return EFI_UNSUPPORTED;
    }

    Status = LoadKernelFile (ImageHandle, KERNEL_PATH, &File, &FileSize);
    if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "[-] Failed to read %s: %r\n", KERNEL_PATH, Status));
        return Status;
    }

    Status = ElfValidate (File, FileSize);
    if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "[-] %s is not a loadable kernel: %r\n", KERNEL_PATH, Status));
        FreePool (File);
        return Status;
    }

    Status = ElfLoad (File, FileSize, &Kernel);
    FreePool (File);
    if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "[-] Failed to load the kernel: %r\n", Status));
        return Status;
    }

    Status = VmmPoolAllocate (&VmmPool);
    if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "[-] Failed to reserve the VMM pool: %r\n", Status));
        return Status;
    }

    // A missing framebuffer is not fatal (headless machines).
    Status = CollectFramebuffer (&Framebuffer);
    if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_WARN, "[-] No usable GOP framebuffer: %r\n", Status));
        ZeroMem (&Framebuffer, sizeof (Framebuffer));
    }

    AcpiRsdp = FindRsdp ();

    Status = GetMaxPhysicalAddress (&Framebuffer, &MaxPhys);
    if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "[-] Failed to size physical memory: %r\n", Status));
        return Status;
    }

    Status = BuildKernelPageTables (&Kernel, MaxPhys, &Pml4);
    if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "[-] Failed to build the page tables: %r\n", Status));
        return Status;
    }

    // Must be the last allocation before ExitBootServices().
    Status = HandoffAllocate (&Handoff);
    if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "[-] Failed to allocate the boot data: %r\n", Status));
        return Status;
    }

    Status = ExitAndJump (ImageHandle, &Handoff, &Kernel, Pml4, &Framebuffer, AcpiRsdp, VmmPool);

    // Only reached if ExitBootServices() failed.
    DEBUG ((DEBUG_ERROR, "[-] Handoff failed: %r\n", Status));
    return Status;
}
