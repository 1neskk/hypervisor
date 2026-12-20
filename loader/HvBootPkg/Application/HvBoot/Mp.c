#include <Uefi.h>
#include <Pi/PiMultiPhase.h>                // EFI_AP_PROCEDURE, which MpService.h uses
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/MpService.h>

#include "HvBoot.h"

/**
  Runs on each AP: enters the kernel, which puts this processor in VMX root
  operation and returns.

  No LogPrint() here. It writes to the screens through EFI protocols, which an
  AP may not call (PI Vol. 2, "EFI_MP_SERVICES_PROTOCOL.StartupAllAPs()"). The
  kernel reports for the AP on serial instead.
**/
STATIC VOID EFIAPI ApEnterKernel(
    IN OUT VOID  *Buffer
)
{
    CONST KERNEL_ENTRY  *Entry;

    Entry = Buffer;
    EnterKernel (Entry->Cr3, Entry->Entry, Entry->StackTop, Entry->BootInfo);
}

/**
  Enters the kernel on every AP, one at a time, through MP Services. The boot
  processor has entered it already.

  Call this once. Each AP the kernel returns from is in VMX root operation,
  which blocks INIT (SDM Vol. 3C, "Restrictions on VMX Operation"). Firmware
  whose APs idle in a HLT loop, as distro OVMF's do (PcdCpuApLoopMode = 1),
  wakes them with INIT-SIPI-SIPI, so a second StartupAllAPs() would wait
  forever on the first AP. ExitBootServices() wakes them the same way, to
  park them, so hvboot never calls it either.
**/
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

    //
    // SingleThread = TRUE: one AP at a time. Every AP runs on the one kernel
    // stack, and the kernel takes no locks: its frame allocator and serial
    // port assume one CPU at a time. No timeout and no event, so this blocks
    // until the last AP returns. An AP whose kernel fails halts, and then
    // this never returns, which is what the boot should do.
    //
    Status = Mp->StartupAllAPs (Mp, ApEnterKernel, TRUE, NULL, 0, Entry, NULL);
    if (Status == EFI_NOT_STARTED) {
        LogPrint (DEBUG_INFO, "No APs to enter the kernel on.\n");
        return EFI_SUCCESS;
    }

    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "StartupAllAPs(): %r\n", Status);
        return Status;
    }

    LogPrint (DEBUG_INFO, "The kernel returned on all %Lu APs.\n", (UINT64)(Enabled - 1));
    return EFI_SUCCESS;
}
