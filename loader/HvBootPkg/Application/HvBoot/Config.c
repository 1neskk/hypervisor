#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>

#include "HvBoot.h"

// hv.cfg holds "key = value" lines. A '#' starts a comment line.
// docs/architecture.md, "Boot and bring-up"

#define MAX_FILE_PATH  128

// Free memory that guest 0's boot loader must find below 4 GiB, in one block.
// GRUB takes all of its memory there, and some loaders the whole initramfs.
#define LOADER_ROOM  SIZE_256MB

typedef struct {
    UINT64       LowRam;
    UINT64       HighRam;
    CHAR16       KernelPath[MAX_FILE_PATH];
    CHAR16       InitramfsPath[MAX_FILE_PATH];
    CONST CHAR8  *CommandLine;
    UINTN        CommandLineSize;
} GUEST1_CONFIG;

STATIC BOOLEAN IsBlank(
    IN CHAR8  Char
)
{
    return Char == ' ' || Char == '\t' || Char == '\r';
}

// Shrinks [*Start, *End) by the blanks at both ends.
STATIC VOID Trim(
    IN OUT CONST CHAR8  **Start,
    IN OUT CONST CHAR8  **End
)
{
    while (*Start < *End && IsBlank (**Start)) {
        (*Start)++;
    }

    while (*Start < *End && IsBlank ((*End)[-1])) {
        (*End)--;
    }
}

// A decimal number with an optional K, M or G. Rounded down to whole pages.
STATIC BOOLEAN ParseSize(
    IN  CONST CHAR8  *Start,
    IN  CONST CHAR8  *End,
    OUT UINT64       *Size
)
{
    UINT64  Value;
    UINT64  Unit;

    Unit = 1;
    if (Start < End) {
        switch (End[-1]) {
            case 'K':
                Unit = SIZE_1KB;
                break;
            case 'M':
                Unit = SIZE_1MB;
                break;
            case 'G':
                Unit = SIZE_1GB;
                break;
        }
    }

    if (Unit != 1) {
        End--;
    }

    if (Start == End) {
        return FALSE;
    }

    for (Value = 0; Start < End; Start++) {
        if (*Start < '0' || *Start > '9' || Value > MAX_PHYS_LIMIT) {
            return FALSE;
        }

        Value = Value * 10 + (UINT64)(*Start - '0');
    }

    if (Value > MAX_PHYS_LIMIT / Unit) {
        return FALSE;
    }

    *Size = (Value * Unit) & ~(UINT64)EFI_PAGE_MASK;
    return TRUE;
}

STATIC BOOLEAN ParsePath(
    IN  CONST CHAR8  *Start,
    IN  CONST CHAR8  *End,
    OUT CHAR16       *Path
)
{
    UINTN  Index;

    if (Start == End || (UINTN)(End - Start) >= MAX_FILE_PATH) {
        return FALSE;
    }

    for (Index = 0; Start < End; Index++, Start++) {
        Path[Index] = *Start == '/' ? L'\\' : (CHAR16)(UINT8)*Start;
    }

    Path[Index] = L'\0';
    return TRUE;
}

STATIC BOOLEAN KeyIs(
    IN CONST CHAR8  *Start,
    IN CONST CHAR8  *End,
    IN CONST CHAR8  *Name
)
{
    UINTN  Length;

    Length = AsciiStrLen (Name);
    return (UINTN)(End - Start) == Length && CompareMem (Start, Name, Length) == 0;
}

// Config->CommandLine points into Text.
STATIC BOOLEAN ParseConfig(
    IN  CONST CHAR8    *Text,
    IN  UINTN          Size,
    OUT GUEST1_CONFIG  *Config
)
{
    CONST CHAR8  *Limit;
    CONST CHAR8  *LineEnd;
    CONST CHAR8  *Key;
    CONST CHAR8  *KeyEnd;
    CONST CHAR8  *Value;
    CONST CHAR8  *ValueEnd;
    UINT32       Line;
    BOOLEAN      Ok;

    ZeroMem (Config, sizeof (*Config));
    Limit = Text + Size;

    for (Line = 1; Text < Limit; Line++, Text = LineEnd + 1) {
        for (LineEnd = Text; LineEnd < Limit && *LineEnd != '\n'; LineEnd++) {
        }

        Key = Text;
        ValueEnd = LineEnd;
        Trim (&Key, &ValueEnd);
        if (Key == ValueEnd || *Key == '#') {
            continue;
        }

        for (KeyEnd = Key; KeyEnd < ValueEnd && *KeyEnd != '='; KeyEnd++) {
        }

        Ok = KeyEnd < ValueEnd;
        if (Ok) {
            Value = KeyEnd + 1;
            Trim (&Key, &KeyEnd);
            Trim (&Value, &ValueEnd);

            if (KeyIs (Key, KeyEnd, "linux.ram_low")) {
                Ok = ParseSize (Value, ValueEnd, &Config->LowRam);
            } else if (KeyIs (Key, KeyEnd, "linux.ram_high")) {
                Ok = ParseSize (Value, ValueEnd, &Config->HighRam);
            } else if (KeyIs (Key, KeyEnd, "linux.kernel")) {
                Ok = ParsePath (Value, ValueEnd, Config->KernelPath);
            } else if (KeyIs (Key, KeyEnd, "linux.initramfs")) {
                Ok = ParsePath (Value, ValueEnd, Config->InitramfsPath);
            } else if (KeyIs (Key, KeyEnd, "linux.cmdline")) {
                Config->CommandLine = Value;
                Config->CommandLineSize = (UINTN)(ValueEnd - Value);
            } else {
                Ok = FALSE;
            }
        }

        if (!Ok) {
            LogPrint (DEBUG_ERROR, "%s line %u is not a setting hvboot knows.\n", CONFIG_PATH, Line);
            return FALSE;
        }
    }

    if (Config->LowRam == 0 || Config->KernelPath[0] == L'\0') {
        LogPrint (DEBUG_ERROR, "%s needs linux.ram_low and linux.kernel.\n", CONFIG_PATH);
        return FALSE;
    }

    return TRUE;
}

STATIC EFI_STATUS LoadGuest1(
    IN  EFI_HANDLE     ImageHandle,
    IN  GUEST1_CONFIG  *Config,
    OUT BOOT_GUEST1    *Guest1
)
{
    EFI_STATUS            Status;
    EFI_PHYSICAL_ADDRESS  Block;
    UINT64                Room;

    Status = LoadFileToBlock (ImageHandle, Config->KernelPath, BootMemGuest1Image, &Guest1->Kernel);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "Failed to read %s: %r\n", Config->KernelPath, Status);
        return Status;
    }

    if (Config->InitramfsPath[0] != L'\0') {
        Status = LoadFileToBlock (ImageHandle, Config->InitramfsPath, BootMemGuest1Image, &Guest1->Initramfs);
        if (EFI_ERROR (Status)) {
            LogPrint (DEBUG_ERROR, "Failed to read %s: %r\n", Config->InitramfsPath, Status);
            return Status;
        }
    }

    if (Config->CommandLineSize != 0) {
        Status = BlockAllocateHigh (BootMemGuest1Image, EFI_SIZE_TO_PAGES (Config->CommandLineSize), &Block);
        if (EFI_ERROR (Status)) {
            return Status;
        }

        CopyMem ((VOID *)(UINTN)Block, Config->CommandLine, Config->CommandLineSize);
        Guest1->CommandLine.Phys = Block;
        Guest1->CommandLine.Size = Config->CommandLineSize;
    }

    Block = MAX_UINT32;
    Status = BlockAllocate (BootMemGuest1Ram, AllocateMaxAddress, EFI_SIZE_TO_PAGES (Config->LowRam), &Block);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "No %Lu MiB below 4 GiB for guest 1: %r\n", Config->LowRam / SIZE_1MB, Status);
        return Status;
    }

    Guest1->LowRam.Phys = Block;
    Guest1->LowRam.Size = Config->LowRam;

    if (Config->HighRam != 0) {
        Status = BlockAllocateHigh (BootMemGuest1Ram, EFI_SIZE_TO_PAGES (Config->HighRam), &Block);
        if (EFI_ERROR (Status)) {
            LogPrint (DEBUG_ERROR, "No %Lu MiB for guest 1: %r\n", Config->HighRam / SIZE_1MB, Status);
            return Status;
        }

        Guest1->HighRam.Phys = Block;
        Guest1->HighRam.Size = Config->HighRam;
    }

    Room = LargestFreeBlock (0, SIZE_4GB, &Block);
    LogPrint (DEBUG_INFO, "Largest free block below 4 GiB: %Lu MiB.\n", Room / SIZE_1MB);
    if (Room < LOADER_ROOM) {
        LogPrint (
            DEBUG_ERROR,
            "Guest 0's boot loader needs %u MiB there. Make linux.ram_low smaller.\n",
            (UINT32)(LOADER_ROOM / SIZE_1MB)
        );
        return EFI_OUT_OF_RESOURCES;
    }

    return EFI_SUCCESS;
}

// Never fatal: guest 0 has to boot even if hv.cfg is wrong.
VOID Guest1Load(
    IN  EFI_HANDLE   ImageHandle,
    OUT BOOT_GUEST1  *Guest1
)
{
    EFI_STATUS     Status;
    VOID           *Text;
    UINTN          Size;
    GUEST1_CONFIG  Config;

    ZeroMem (Guest1, sizeof (*Guest1));
    Status = LoadFile (ImageHandle, CONFIG_PATH, &Text, &Size);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_WARN, "No %s (%r), so there is no guest 1.\n", CONFIG_PATH, Status);
        return;
    }

    Status = EFI_INVALID_PARAMETER;
    if (ParseConfig (Text, Size, &Config)) {
        Status = LoadGuest1 (ImageHandle, &Config, Guest1);
    }

    FreePool (Text);
    if (EFI_ERROR (Status)) {
        LogPrint (DEBUG_ERROR, "There is no guest 1.\n");
        BlockFreeAll (BootMemGuest1Ram);
        BlockFreeAll (BootMemGuest1Image);
        ZeroMem (Guest1, sizeof (*Guest1));
        return;
    }

    LogPrint (
        DEBUG_INFO,
        "Guest 1: %Lu MiB at %Lx, %Lu MiB at %Lx.\n",
        Guest1->LowRam.Size / SIZE_1MB,
        Guest1->LowRam.Phys,
        Guest1->HighRam.Size / SIZE_1MB,
        Guest1->HighRam.Phys
    );
}
