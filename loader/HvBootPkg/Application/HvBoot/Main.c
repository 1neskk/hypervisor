#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "HvBoot.h"

// The VMM answers VMM_CPUID_LEAF with its signature. Without one, Intel CPUs
// answer with the highest basic leaf's data, which doesn't spell it.
// SDM Vol. 2A, "CPUID—CPU Identification"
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
    UINT32            LogReader;
    BOOT_FRAMEBUFFER  Framebuffer;
    UINT64            AcpiRsdp;
    UINT64            MaxPhys;
    UINT64            *Pml4;
    HANDOFF           Handoff;
    KERNEL_ENTRY      Entry;
    EFI_PHYSICAL_ADDRESS  VmmPool;
    EFI_PHYSICAL_ADDRESS  Log;
    BOOLEAN               LogKept;
    EFI_PHYSICAL_ADDRESS  ApicAccess;
    BOOT_GUEST1           Guest1;

    gBS->SetWatchdogTimer (0, 0, 0, NULL);

    // The boot manager may run hvboot again after the next option fails. It is
    // then guest 0, which can't reach the ring that LogAllocate() writes to.
    if (VmmRunning ()) {
        LogPrint (DEBUG_WARN, "Already running under the VMM; returning to the boot manager.\n");
        return EFI_ALREADY_STARTED;
    }

    // First, so every message from here on reaches the ring too. Not fatal: the
    // kernel just has no ring (BOOT_INFO.LogPhys == 0).
    Status = LogAllocate (&Log, &LogKept);

    LogPrint (DEBUG_INFO, "HvBoot started.\n");
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_WARN, "No log ring: %r\n", Status);
        Log = 0;
    } else {
        // For a reader when the ring is not at the default (hvlog_tail.py --pa).
        LogPrint (DEBUG_INFO, "Log ring at %Lx, %a.\n", Log, LogKept ? "previous run kept" : "new");
    }

    // BIT12 is LA57. The page tables hvboot builds have four levels.
    if ((AsmReadCr4 () & BIT12) != 0) {
        LogPrint (DEBUG_ERROR, "5-level paging (CR4.LA57) is enabled; unsupported.\n");
        return EFI_UNSUPPORTED;
    }

    Status = LoadFile (ImageHandle, KERNEL_PATH, &File, &FileSize);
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
    LogReader = ElfLogReader (File, FileSize);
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

    Status = BlockAllocate (BootMemApicAccess, AllocateAnyPages, 1, &ApicAccess);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Failed to reserve the APIC-access page: %r\n", Status);
        return Status;
    }

    Guest1Load (ImageHandle, &Guest1);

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

    DeviceDetach (LogReader);

    // Must be the last allocation before HandoffFill() takes the memory map.
    Status = HandoffAllocate (&Handoff);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Failed to allocate the boot data: %r\n", Status);
        return Status;
    }

    Status = HandoffFill (&Handoff, &Kernel, &Framebuffer, AcpiRsdp, VmmPool, Log, ApicAccess, &Guest1);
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

    // hvboot runs as guest 0 from here on, and guest 0's EPT leaves out the log
    // ring, which the kernel now owns.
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

    // On an error, the boot manager starts the next option in BootOrder, now under
    // the VMM. On EFI_SUCCESS it may show its menu instead.
    // UEFI 2.10, "Boot Manager Programming"
    LogPrint (DEBUG_INFO, "Every processor runs as guest 0. Returning to the boot manager for the next boot option.\n");
    return EFI_NOT_STARTED;
}
