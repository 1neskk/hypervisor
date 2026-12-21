#include <Uefi.h>
#include <Pi/PiMultiPhase.h>                // EFI_AP_PROCEDURE, which MpService.h uses
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/MpService.h>

#include "HvBoot.h"

// The kernel resumes this function as guest 0, so it returns to MP Services as
// usual. No LogPrint() here: an AP may not call EFI protocols.
// PI Vol. 2, "EFI_MP_SERVICES_PROTOCOL.StartupAllAPs()"
STATIC VOID EFIAPI ApEnterKernel(
    IN OUT VOID  *Buffer
)
{
    CONST KERNEL_ENTRY  *Entry;

    Entry = Buffer;
    EnterKernel (Entry->Cr3, Entry->Entry, Entry->StackTop, Entry->BootInfo);
}

// Enters the kernel on every AP. Call it once, from guest 0 on the boot processor.
// The VMM emulates INIT and SIPI, so firmware and the OS can still wake the APs.
EFI_STATUS MpEnterKernel(
    IN KERNEL_ENTRY  *Entry
)
{
    EFI_STATUS                Status;
    EFI_MP_SERVICES_PROTOCOL  *Mp;
    UINTN                     Count;
    UINTN                     Enabled;

    Status = gBS->LocateProtocol (&gEfiMpServiceProtocolGuid, NULL, (VOID **)&Mp);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "No MP Services protocol: %r\n", Status);
        return Status;
    }

    Status = Mp->GetNumberOfProcessors (Mp, &Count, &Enabled);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "MP Services could not count the processors: %r\n", Status);
        return Status;
    }

    LogPrint (
        DEBUG_INFO,
        "MP Services: %Lu processors, %Lu enabled. Entering the kernel on each AP in turn.\n",
        (UINT64)Count,
        (UINT64)Enabled
    );

    // One AP at a time, because they share the kernel stack and bring-up takes no
    // locks. With no timeout this never returns if an AP's kernel halts, which is
    // what the boot should do.
    Status = Mp->StartupAllAPs (Mp, ApEnterKernel, TRUE, NULL, 0, Entry, NULL);
    if (Status == EFI_NOT_STARTED) {
        LogPrint (DEBUG_INFO, "No APs to enter the kernel on.\n");
        return EFI_SUCCESS;
    }

    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "StartupAllAPs(): %r\n", Status);
        return Status;
    }

    LogPrint (DEBUG_INFO, "All %Lu APs run as guest 0.\n", (UINT64)(Enabled - 1));
    return EFI_SUCCESS;
}
