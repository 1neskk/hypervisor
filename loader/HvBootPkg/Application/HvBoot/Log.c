#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleTextOut.h>

#include "HvBoot.h"

//
// Longest message LogPrint() writes, prefix included; longer ones are cut.
//
#define LOG_MESSAGE_SIZE  256

//
// The log ring, once LogAllocate() has reserved it.
//
STATIC volatile HVLOG_HEADER  *mLog;
STATIC volatile UINT8         *mLogData;

//
// The text consoles LogPrint() writes to, found on its first call.
//
#define LOG_MAX_SCREENS  4

STATIC EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  *mScreens[LOG_MAX_SCREENS];
STATIC UINTN                            mScreenCount;
STATIC BOOLEAN                          mScreensFound;

/**
  Reserves the debug log ring (HvLog.h) and writes its header. Prefers
  HVLOG_PREFERRED_PHYS; if those pages still hold a ring of the same size
  from the previous run, its text is kept, the stream continues, and
  BootStart marks where this boot begins.

  Logs nothing itself, so the caller decides what the first line says. Must
  run before HandoffAllocate().

  @param[out] Log   Physical address of the ring.
  @param[out] Kept  TRUE if the previous run's text was kept.
**/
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
        // End the previous run's last line, in case it died mid-line, so
        // this boot's text starts on a line of its own.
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

/**
  Stops writing to the log ring. Once the boot processor runs as guest 0, the
  ring is VMM memory, which guest 0's EPT leaves out, and the kernel owns it.
  Messages after this go to serial and the screens only.
**/
VOID LogRingDetach(
    VOID
)
{
    mLog = NULL;
    mLogData = NULL;
}

/**
  Appends Length bytes of Text to the log ring. A no-op until LogAllocate()
  succeeds and after LogRingDetach(). Calls no boot service.
**/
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

/**
  Finds the text consoles on the displays.

  gST->ConOut is the firmware's console splitter, which on OVMF also drives a
  terminal on COM1; writing there would put every line on serial twice, once
  from it and once from DEBUG(). EDK2's graphics console installs its text
  output on the GOP handle it draws to, so take those, skipping the
  splitter's own handle (gST->ConsoleOutHandle), which carries both
  protocols too. Firmware with no such handle gets ConOut after all.

  Runs once, on the first LogPrint(); the handle buffer it frees is the only
  allocation.
**/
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

/**
  Writes Chunk to every screen.
**/
STATIC VOID LogScreenFlush(
    IN CHAR16  *Chunk
)
{
    UINTN  Index;

    for (Index = 0; Index < mScreenCount; Index++) {
        mScreens[Index]->OutputString (mScreens[Index], Chunk);
    }
}

/**
  Writes Text to the screens, widening it to CHAR16. A text console moves
  down a row on LF but only returns to column 0 on CR, so each "\n" goes out
  as "\r\n".

  The console driver may allocate pool while it draws, which can split a
  memory map entry; MEMORY_MAP_SLACK in Handoff.c leaves room for that.
**/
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

/**
  Formats one message into Buffer (LOG_MESSAGE_SIZE bytes): a "[hvboot] "
  prefix, "ERROR: " or "WARNING: " for those levels (as the kernel's
  messages do), then Format. Pure PrintLib work: no boot service, no I/O.

  @return The message length, without the terminating NUL.
**/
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

    // A message cut short loses its "\n"; put one back so the next message
    // still starts its own line.
    if (Length == LOG_MESSAGE_SIZE - 1 && Buffer[Length - 1] != '\n') {
        Buffer[Length - 1] = '\n';
    }

    return Length;
}

/**
  Logs one message to every place hvboot's output can be read:

    - the log ring, once LogAllocate() has succeeded and until
      LogRingDetach();
    - serial (COM1), through DEBUG(): DEBUG builds only, filtered by
      PcdDebugPrintErrorLevel;
    - the screens (LogScreenFind()).

  The message is formatted once (LogFormat()), so all three get the same
  text. Format takes PrintLib's ASCII specifiers (%a ASCII string, %s CHAR16
  string, %r EFI_STATUS) and should end in "\n". Boot processor only: the
  screens are EFI protocols, which an AP may not call (PI Vol. 2,
  "EFI_MP_SERVICES_PROTOCOL.StartupAllAPs()").

  @param[in] Level   DEBUG_ERROR, DEBUG_WARN or DEBUG_INFO.
  @param[in] Format  PrintLib format string.
**/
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
