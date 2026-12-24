#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/PciIo.h>

#include "HvBoot.h"

// A requester ID's fields. PCI Express Base Specification, "Transaction ID"
#define SOURCE_BUS(Source)       ((Source) >> 8)
#define SOURCE_DEVICE(Source)    (((Source) >> 3) & 0x1F)
#define SOURCE_FUNCTION(Source)  ((Source) & 0x7)

STATIC BOOLEAN IsAt(
    IN EFI_PCI_IO_PROTOCOL  *PciIo,
    IN UINT32               Source
)
{
    UINTN  Segment;
    UINTN  Bus;
    UINTN  Device;
    UINTN  Function;

    return !EFI_ERROR (PciIo->GetLocation (PciIo, &Segment, &Bus, &Device, &Function)) &&
           Segment == 0 && Bus == SOURCE_BUS (Source) &&
           Device == SOURCE_DEVICE (Source) && Function == SOURCE_FUNCTION (Source);
}

// Stops the firmware's drivers on a function that the VMM is about to cut off, as they
// would wait forever for its answers. Must run before HandoffAllocate().
// docs/architecture.md, "PCI configuration space"
VOID DeviceDetach(
    IN UINT32  Source
)
{
    EFI_STATUS           Status;
    EFI_HANDLE           *Handles;
    UINTN                Count;
    UINTN                Index;
    EFI_PCI_IO_PROTOCOL  *PciIo;

    if (Source == 0) {
        return;
    }

    Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &Count, &Handles);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_WARN, "Could not list the PCI functions: %r\n", Status);
        return;
    }

    for (Index = 0; Index < Count; Index++) {
        Status = gBS->HandleProtocol (Handles[Index], &gEfiPciIoProtocolGuid, (VOID **)&PciIo);
        if (EFI_ERROR (Status) || !IsAt (PciIo, Source)) {
            continue;
        }

        Status = gBS->DisconnectController (Handles[Index], NULL, NULL);
        LogPrint (
            EFI_ERROR (Status) ? DEBUG_WARN : DEBUG_INFO,
            "Detached the firmware's drivers from %02x:%02x.%x, which the VMM keeps: %r\n",
            SOURCE_BUS (Source),
            SOURCE_DEVICE (Source),
            SOURCE_FUNCTION (Source),
            Status
        );

        // A driver may turn this off as it stops, and the card needs it to read the log
        // ring, even if the kernel fails before it turns it on itself.
        PciIo->Attributes (PciIo, EfiPciIoAttributeOperationEnable, EFI_PCI_IO_ATTRIBUTE_BUS_MASTER, NULL);
        break;
    }

    FreePool (Handles);
}
