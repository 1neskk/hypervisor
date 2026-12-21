#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "HvBoot.h"

/**
  Tells whether this processor already runs under the VMM: the VMM answers
  CPUID leaf VMM_CPUID_LEAF with its signature (BootInfo.h). Without a VMM,
  Intel processors answer a leaf above the highest basic leaf with the data
  of the highest basic leaf (SDM Vol. 2A, "CPUID—CPU Identification"),
  which doesn't spell the signature.
**/
STATIC BOOLEAN VmmRunning(
    VOID
)
{
    UINT32  Ebx;
    UINT32  Ecx;
    UINT32  Edx;

    AsmCpuid (VMM_CPUID_LEAF, NULL, &Ebx, &Ecx, &Edx);
    return Ebx == VMM_CPUID_SIGNATURE_EBX && Ecx == VMM_CPUID_SIGNATURE_ECX && Edx == VMM_CPUID_SIGNATURE_EDX;
}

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

    //
    // Run a second time, for example when the boot manager comes back to
    // this option after the next one failed, hvboot is already guest 0 and
    // its blocks are VMM memory that guest 0 can't reach. Before
    // LogAllocate(), which would write to the ring.
    //
    if (VmmRunning ()) {
        LogPrint (DEBUG_WARN, "Already running under the VMM; returning to the boot manager.\n");
        return EFI_ALREADY_STARTED;
    }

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

    //
    // hvboot runs as guest 0 on the boot processor from here on. Guest 0's
    // EPT leaves out every block hvboot handed over, the log ring included,
    // and the kernel keeps writing to the ring, so hvboot stops.
    //
    LogRingDetach ();
    LogPrint (DEBUG_INFO, "Running as guest 0 on the boot processor.\n");

    Status = MpEnterKernel (&Entry);
    if (!EFI_ERROR (Status)) {
        Status = CheckBlocksReserved ();
    }

    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Returning to the boot manager with every started processor still virtualized.\n");
        return Status;
    }

    //
    // Every processor runs as guest 0. Return an error so the boot manager
    // boots the next option in BootOrder, now under the VMM. On EFI_SUCCESS
    // it may stop and show its menu instead (UEFI 2.10, "Boot Manager
    // Programming"; EDK2's BdsDxe does this in BootBootOptions()). Choosing
    // the guest from a configuration file comes later, in M5.
    //
    LogPrint (DEBUG_INFO, "Every processor runs as guest 0. Returning to the boot manager for the next boot option.\n");
    return EFI_NOT_STARTED;
}
