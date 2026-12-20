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
    KERNEL_ENTRY      Entry;
    EFI_PHYSICAL_ADDRESS  VmmPool;
    EFI_PHYSICAL_ADDRESS  Log;
    BOOLEAN               LogKept;

    gBS->SetWatchdogTimer (0, 0, 0, NULL);

    // First, so every message from here on reaches the ring too. Not fatal:
    // LogPrint() still writes to serial and the screen, and the kernel just
    // has no ring (BOOT_INFO.LogPhys == 0).
    Status = LogAllocate (&Log, &LogKept);

    LogPrint (DEBUG_INFO, "HvBoot started.\n");
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_WARN, "No log ring: %r\n", Status);
        Log = 0;
    } else {
        // The ring's address is on screen for a reader that is not at the
        // default (hvlog_tail.py --pa).
        LogPrint (DEBUG_INFO, "Log ring at %Lx, %a.\n", Log, LogKept ? "previous run kept" : "new");
    }

    // The page tables we build are 4-level only.
    if ((AsmReadCr4 () & BIT12) != 0) {
        LogPrint (DEBUG_ERROR, "5-level paging (CR4.LA57) is enabled; unsupported.\n");
        return EFI_UNSUPPORTED;
    }

    Status = LoadKernelFile (ImageHandle, KERNEL_PATH, &File, &FileSize);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Failed to read %s: %r\n", KERNEL_PATH, Status);
        return Status;
    }

    Status = ElfValidate (File, FileSize);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "%s is not a loadable kernel: %r\n", KERNEL_PATH, Status);
        FreePool (File);
        return Status;
    }

    Status = ElfLoad (File, FileSize, &Kernel);
    FreePool (File);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Failed to load the kernel: %r\n", Status);
        return Status;
    }

    Status = VmmPoolAllocate (&VmmPool);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Failed to reserve the VMM pool: %r\n", Status);
        return Status;
    }

    // A missing framebuffer is not fatal (headless machines).
    Status = CollectFramebuffer (&Framebuffer);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_WARN, "No usable GOP framebuffer: %r\n", Status);
        ZeroMem (&Framebuffer, sizeof (Framebuffer));
    }

    AcpiRsdp = FindRsdp ();

    Status = GetMaxPhysicalAddress (&Framebuffer, &MaxPhys);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Failed to size physical memory: %r\n", Status);
        return Status;
    }

    Status = BuildKernelPageTables (&Kernel, MaxPhys, &Pml4);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Failed to build the page tables: %r\n", Status);
        return Status;
    }

    // Must be the last allocation before HandoffFill() takes the memory map.
    Status = HandoffAllocate (&Handoff);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Failed to allocate the boot data: %r\n", Status);
        return Status;
    }

    Status = HandoffFill (&Handoff, &Kernel, &Framebuffer, AcpiRsdp, VmmPool, Log);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Failed to fill in BOOT_INFO: %r\n", Status);
        return Status;
    }

    Entry.Cr3 = (UINT64)(UINTN)Pml4;
    Entry.Entry = Kernel.Entry;
    Entry.StackTop = HHDM_BASE + Handoff.StackTop;
    Entry.BootInfo = HHDM_BASE + (UINT64)(UINTN)Handoff.BootInfo;

    LogPrint (DEBUG_INFO, "Entering the kernel at %Lx on the boot processor.\n", Entry.Entry);
    EnterKernel (Entry.Cr3, Entry.Entry, Entry.StackTop, Entry.BootInfo);
    LogPrint (DEBUG_INFO, "The kernel returned on the boot processor.\n");

    //
    // The boot processor is in VMX root operation from here on, so hvboot
    // never returns. The boot manager would boot the next option, and an OS
    // could not start the APs, which VMX root operation leaves deaf to INIT.
    //
    Status = MpEnterKernel (&Entry);
    if (!EFI_ERROR (Status)) {
        Status = CheckBlocksReserved ();
    }

    if (!EFI_ERROR (Status)) {
        LogPrint (DEBUG_INFO, "Nothing to launch yet: halting here instead of returning to the boot manager.\n");
    } else {
        LogPrint (DEBUG_ERROR, "Halting here instead of returning to the boot manager.\n");
    }

    CpuDeadLoop ();
    return EFI_ABORTED;
}
