#include <Uefi.h>
#include <Guid/Acpi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/GraphicsOutput.h>

#include "HvBoot.h"

/**
  Describes the current GOP mode's linear framebuffer.

  @retval EFI_UNSUPPORTED  The mode has no linear framebuffer (PixelBltOnly).
**/
EFI_STATUS CollectFramebuffer(
    OUT BOOT_FRAMEBUFFER  *Framebuffer
)
{
    EFI_STATUS                            Status;
    EFI_GRAPHICS_OUTPUT_PROTOCOL          *Gop;
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *Info;
    UINT32                                AllMasks;

    Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Info = Gop->Mode->Info;
    ZeroMem (Framebuffer, sizeof (*Framebuffer));

    switch (Info->PixelFormat) {
        case PixelRedGreenBlueReserved8BitPerColor:
            Framebuffer->RedMask      = 0x000000FF;
            Framebuffer->GreenMask    = 0x0000FF00;
            Framebuffer->BlueMask     = 0x00FF0000;
            Framebuffer->ReservedMask = 0xFF000000;
            break;

        case PixelBlueGreenRedReserved8BitPerColor:
            Framebuffer->RedMask      = 0x00FF0000;
            Framebuffer->GreenMask    = 0x0000FF00;
            Framebuffer->BlueMask     = 0x000000FF;
            Framebuffer->ReservedMask = 0xFF000000;
            break;

        case PixelBitMask:
            Framebuffer->RedMask      = Info->PixelInformation.RedMask;
            Framebuffer->GreenMask    = Info->PixelInformation.GreenMask;
            Framebuffer->BlueMask     = Info->PixelInformation.BlueMask;
            Framebuffer->ReservedMask = Info->PixelInformation.ReservedMask;
            break;

        default:
            return EFI_UNSUPPORTED;
    }

    AllMasks = Framebuffer->RedMask | Framebuffer->GreenMask | Framebuffer->BlueMask | Framebuffer->ReservedMask;
    if (AllMasks == 0) {
        return EFI_UNSUPPORTED;
    }

    // Round the highest used bit up to whole bytes.
    Framebuffer->Bpp    = (UINT32)((HighBitSet32 (AllMasks) + 1 + 7) & ~7);
    Framebuffer->Base   = Gop->Mode->FrameBufferBase;
    Framebuffer->Size   = Gop->Mode->FrameBufferSize;
    Framebuffer->Width  = Info->HorizontalResolution;
    Framebuffer->Height = Info->VerticalResolution;
    Framebuffer->Pitch  = Info->PixelsPerScanLine * (Framebuffer->Bpp / 8);

    DEBUG ((
        DEBUG_INFO,
        "[+] Framebuffer %Lx (%Lu bytes), %ux%u, pitch %u, %u bpp.\n",
        Framebuffer->Base,
        Framebuffer->Size,
        Framebuffer->Width,
        Framebuffer->Height,
        Framebuffer->Pitch,
        Framebuffer->Bpp
    ));

    return EFI_SUCCESS;
}

/**
  Returns the physical address of the ACPI RSDP (2.0+ preferred), or 0.
**/
UINT64 FindRsdp(
    VOID
)
{
    VOID  *Rsdp;

    if (!EFI_ERROR (EfiGetSystemConfigurationTable (&gEfiAcpi20TableGuid, &Rsdp)) && Rsdp != NULL) {
        DEBUG ((DEBUG_INFO, "[+] ACPI 2.0 RSDP at %p.\n", Rsdp));
        return (UINT64)(UINTN)Rsdp;
    }

    if (!EFI_ERROR (EfiGetSystemConfigurationTable (&gEfiAcpi10TableGuid, &Rsdp)) && Rsdp != NULL) {
        DEBUG ((DEBUG_INFO, "[+] ACPI 1.0 RSDP at %p.\n", Rsdp));
        return (UINT64)(UINTN)Rsdp;
    }

    DEBUG ((DEBUG_WARN, "[-] No ACPI RSDP found.\n"));
    return 0;
}
