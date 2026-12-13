/** @file
  Layout of the debug log ring the bootloader reserves and the kernel writes.

  The ring is plain RAM: a header page, then DataSize bytes of text. Stream
  byte n lives at Data[n % DataSize]. The bootloader creates the header and
  passes the ring in BOOT_INFO (LogPhys, LogSize); the kernel attaches to it
  and keeps appending. Another machine reads it over PCIe DMA (PCILeech) with
  tools/hvlog_tail.py, which needs no help from this machine, so it still
  works when the kernel hangs.
**/

#ifndef HVBOOT_HV_LOG_H_
#define HVBOOT_HV_LOG_H_

#ifndef MDE_CPU_X64
#include <stdint.h>
typedef uint64_t  UINT64;
typedef uint32_t  UINT32;
#endif

#define HVLOG_MAGIC        0x003276474F4C5648ULL  // "HVLOGv2\0"
#define HVLOG_DATA_OFFSET  0x1000                 // data starts one page in

typedef struct {
  UINT64  Magic;      // HVLOG_MAGIC; written last, so readers skip a half-built header
  UINT32  DataSize;   // bytes of text, a power of two
  UINT32  Reserved;
  UINT64  Head;       // bytes ever written; advanced after the bytes it covers
  UINT64  BootId;     // new value every boot (TSC at allocation)
  UINT64  BootStart;  // Head when this boot began; older bytes are the previous run
} HVLOG_HEADER;

_Static_assert (sizeof (HVLOG_HEADER) == 40, "HVLOG_HEADER layout changed");

#endif // HVBOOT_HV_LOG_H_
