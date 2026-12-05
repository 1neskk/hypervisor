#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/FileHandleLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>

#include "HvBoot.h"

/**
  Reads a whole file from the volume this image was loaded from.

  @param[in]  ImageHandle  The bootloader's image handle.
  @param[in]  Path         Absolute path on that volume.
  @param[out] Buffer       Pool buffer holding the file; free with FreePool.
  @param[out] Size         File size in bytes.
**/
EFI_STATUS LoadKernelFile(
    IN  EFI_HANDLE  ImageHandle,
    IN  CHAR16      *Path,
    OUT VOID        **Buffer,
    OUT UINTN       *Size
)
{
    EFI_STATUS                       Status;
    EFI_LOADED_IMAGE_PROTOCOL        *LoadedImage;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *FileSystem;
    EFI_FILE_PROTOCOL                *Root;
    EFI_FILE_PROTOCOL                *File;
    UINT64                           FileSize;
    UINTN                            ReadSize;
    VOID                             *Data;

    Status = gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Status = gBS->HandleProtocol (LoadedImage->DeviceHandle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&FileSystem);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Status = FileSystem->OpenVolume (FileSystem, &Root);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Status = Root->Open (Root, &File, Path, EFI_FILE_MODE_READ, 0);
    Root->Close (Root);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Status = FileHandleGetSize (File, &FileSize);
    if (EFI_ERROR (Status)) {
        goto Close;
    }

    if (FileSize == 0 || FileSize > MAX_UINTN) {
        Status = EFI_BAD_BUFFER_SIZE;
        goto Close;
    }

    Data = AllocatePool ((UINTN)FileSize);
    if (Data == NULL) {
        Status = EFI_OUT_OF_RESOURCES;
        goto Close;
    }

    ReadSize = (UINTN)FileSize;
    Status = FileHandleRead (File, &ReadSize, Data);
    if (!EFI_ERROR (Status) && ReadSize != FileSize) {
        Status = EFI_END_OF_FILE;
    }

    if (EFI_ERROR (Status)) {
        FreePool (Data);
        goto Close;
    }

    DEBUG ((DEBUG_INFO, "[+] Read %s (%Lu bytes).\n", Path, FileSize));

    *Buffer = Data;
    *Size = ReadSize;

Close:
    FileHandleClose (File);
    return Status;
}
