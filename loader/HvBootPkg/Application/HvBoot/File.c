#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FileHandleLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>

#include "HvBoot.h"

// Reads Path from the volume this image was loaded from. The caller frees *Buffer
// with FreePool().
EFI_STATUS LoadFile(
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

    LogPrint (DEBUG_INFO, "Read %s (%Lu bytes).\n", Path, FileSize);

    *Buffer = Data;
    *Size = ReadSize;

Close:
    FileHandleClose (File);
    return Status;
}

// Reads the file into a block that the kernel gets. The file goes through a pool
// buffer, because a storage driver may not reach a block above 4 GiB.
EFI_STATUS LoadFileToBlock(
    IN  EFI_HANDLE        ImageHandle,
    IN  CHAR16            *Path,
    IN  BOOT_MEMORY_TYPE  Type,
    OUT BOOT_RANGE        *Range
)
{
    EFI_STATUS            Status;
    VOID                  *Data;
    UINTN                 Size;
    EFI_PHYSICAL_ADDRESS  Block;

    Status = LoadFile (ImageHandle, Path, &Data, &Size);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Status = BlockAllocateHigh (Type, EFI_SIZE_TO_PAGES (Size), &Block);
    if (!EFI_ERROR (Status)) {
        CopyMem ((VOID *)(UINTN)Block, Data, Size);
        Range->Phys = Block;
        Range->Size = Size;
    }

    FreePool (Data);
    return Status;
}
