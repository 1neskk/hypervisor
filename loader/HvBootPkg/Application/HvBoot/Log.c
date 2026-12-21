#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleTextOut.h>

#include "HvBoot.h"

// Prefix included. LogPrint() cuts longer messages.
#define LOG_MESSAGE_SIZE  256

// NULL until LogAllocate() has reserved the ring.
STATIC volatile HVLOG_HEADER  *mLog;
STATIC volatile UINT8         *mLogData;

// The text consoles LogPrint() writes to, found on its first call.
#define LOG_MAX_SCREENS  4

STATIC EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  *mScreens[LOG_MAX_SCREENS];
STATIC UINTN                            mScreenCount;
STATIC BOOLEAN                          mScreensFound;

// Reserves the ring, at HVLOG_PREFERRED_PHYS if it can. A ring left there by the
// previous run keeps its text, and *Kept is TRUE. Logs nothing itself. Must run
// before HandoffAllocate().
EFI_STATUS LogAllocate(
    OUT EFI_PHYSICAL_ADDRESS  *Log,
    OUT BOOLEAN               *Kept
)
{
    EFI_STATUS             Status;
    EFI_PHYSICAL_ADDRESS   Base;
    UINTN                  Pages;
    volatile HVLOG_HEADER  *Header;
    volatile UINT8         *Data;
    UINT64                 Head;

    Pages = EFI_SIZE_TO_PAGES (HVLOG_TOTAL_SIZE);

    Base = HVLOG_PREFERRED_PHYS;
    Status = BlockAllocate (BootMemLog, AllocateAddress, Pages, &Base);
    if (EFI_ERROR (Status)) {
        Status = BlockAllocate (BootMemLog, AllocateAnyPages, Pages, &Base);
        if (EFI_ERROR (Status)) {
            return Status;
        }
    }

    Header = (volatile HVLOG_HEADER *)(UINTN)Base;
    Data = (volatile UINT8 *)(UINTN)(Base + HVLOG_DATA_OFFSET);
    *Kept = Header->Magic == HVLOG_MAGIC && Header->DataSize == HVLOG_DATA_SIZE;

    // Hide the ring from readers while the header changes.
    Header->Magic = 0;
    MemoryFence ();

    if (*Kept) {
        // The previous run may have died mid-line, so end its last line.
        Head = Header->Head;
        if (Head != 0 && Data[(Head - 1) & (HVLOG_DATA_SIZE - 1)] != '\n') {
            Data[Head & (HVLOG_DATA_SIZE - 1)] = '\n';
            Header->Head = Head + 1;
        }
    } else {
        Header->DataSize = HVLOG_DATA_SIZE;
        Header->Reserved = 0;
        Header->Head = 0;
    }

    Header->BootId = AsmReadTsc ();
    Header->BootStart = Header->Head;

    MemoryFence ();
    Header->Magic = HVLOG_MAGIC;

    mLog = Header;
    mLogData = Data;

    *Log = Base;
    return EFI_SUCCESS;
}

// Guest 0's EPT leaves the ring out and the kernel owns it, so messages after
// this go to serial and the screens only.
VOID LogRingDetach(
    VOID
)
{
    mLog = NULL;
    mLogData = NULL;
}

// A no-op before LogAllocate() and after LogRingDetach(). Calls no boot service.
STATIC VOID LogRingWrite(
    IN CONST CHAR8  *Text,
    IN UINTN        Length
)
{
    UINTN   Index;
    UINT64  Head;

    if (mLog == NULL) {
        return;
    }

    Head = mLog->Head;
    for (Index = 0; Index < Length; Index++) {
        mLogData[Head++ & (HVLOG_DATA_SIZE - 1)] = (UINT8)Text[Index];
    }

    // The text must be in place before Head says it is.
    MemoryFence ();
    mLog->Head = Head;
}

// ConOut may also drive a terminal on COM1, which would print each line on serial
// twice. So take the text output on each GOP handle except the splitter's, and
// ConOut only if there is none.
STATIC VOID LogScreenFind(
    VOID
)
{
    EFI_STATUS                       Status;
    EFI_HANDLE                       *Handles;
    UINTN                            HandleCount;
    UINTN                            Index;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  *TextOut;

    mScreensFound = TRUE;

    Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &HandleCount, &Handles);
    if (!EFI_ERROR (Status)) {
        for (Index = 0; Index < HandleCount && mScreenCount < LOG_MAX_SCREENS; Index++) {
            if (Handles[Index] == gST->ConsoleOutHandle) {
                continue;
            }

            Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleTextOutProtocolGuid, (VOID **)&TextOut);
            if (!EFI_ERROR (Status)) {
                mScreens[mScreenCount++] = TextOut;
            }
        }

        FreePool (Handles);
    }

    if (mScreenCount == 0 && gST->ConOut != NULL) {
        mScreens[mScreenCount++] = gST->ConOut;
    }
}

STATIC VOID LogScreenFlush(
    IN CHAR16  *Chunk
)
{
    UINTN  Index;

    for (Index = 0; Index < mScreenCount; Index++) {
        mScreens[Index]->OutputString (mScreens[Index], Chunk);
    }
}

// A text console returns to column 0 only on CR, so "\n" goes out as "\r\n".
// Drawing may allocate pool, which MEMORY_MAP_SLACK in Handoff.c leaves room for.
STATIC VOID LogScreenWrite(
    IN CONST CHAR8  *Text
)
{
    CHAR16  Chunk[64];
    UINTN   Used;

    if (gST == NULL) {
        return;
    }

    if (!mScreensFound) {
        LogScreenFind ();
    }

    Used = 0;
    for ( ; *Text != '\0'; Text++) {
        // Room for "\r\n" and the terminating NUL.
        if (Used + 3 > ARRAY_SIZE (Chunk)) {
            Chunk[Used] = L'\0';
            LogScreenFlush (Chunk);
            Used = 0;
        }

        if (*Text == '\n') {
            Chunk[Used++] = L'\r';
        }

        Chunk[Used++] = (CHAR16)(UINT8)*Text;
    }

    if (Used != 0) {
        Chunk[Used] = L'\0';
        LogScreenFlush (Chunk);
    }
}

// Adds "[hvboot] " and the level's prefix. Buffer holds LOG_MESSAGE_SIZE bytes.
// Calls no boot service. Returns the length without the terminating NUL.
STATIC UINTN LogFormat(
    OUT CHAR8        *Buffer,
    IN  UINTN        Level,
    IN  CONST CHAR8  *Format,
    IN  VA_LIST      Marker
)
{
    CONST CHAR8  *Prefix;
    UINTN        Length;

    if ((Level & DEBUG_ERROR) != 0) {
        Prefix = "[hvboot] ERROR: ";
    } else if ((Level & DEBUG_WARN) != 0) {
        Prefix = "[hvboot] WARNING: ";
    } else {
        Prefix = "[hvboot] ";
    }

    Length = AsciiSPrint (Buffer, LOG_MESSAGE_SIZE, "%a", Prefix);
    Length += AsciiVSPrint (Buffer + Length, LOG_MESSAGE_SIZE - Length, Format, Marker);

    // A message cut short loses its "\n". Put one back, so the next message
    // starts its own line.
    if (Length == LOG_MESSAGE_SIZE - 1 && Buffer[Length - 1] != '\n') {
        Buffer[Length - 1] = '\n';
    }

    return Length;
}

// Logs to the ring, the screens, and serial (DEBUG builds). Boot processor only,
// because an AP may not call the screens' EFI protocols.
// PI Vol. 2, "EFI_MP_SERVICES_PROTOCOL.StartupAllAPs()"
VOID EFIAPI LogPrint(
    IN UINTN        Level,
    IN CONST CHAR8  *Format,
    ...
)
{
    CHAR8    Buffer[LOG_MESSAGE_SIZE];
    VA_LIST  Marker;
    UINTN    Length;

    VA_START (Marker, Format);
    Length = LogFormat (Buffer, Level, Format, Marker);
    VA_END (Marker);

    LogRingWrite (Buffer, Length);
    DEBUG ((Level, "%a", Buffer));
    LogScreenWrite (Buffer);
}
