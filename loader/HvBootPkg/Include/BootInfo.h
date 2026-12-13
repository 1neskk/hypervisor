/** @file
  Boot information handed from the bootloader to the kernel.

  This header is shared by the bootloader (built with EDK2) and the kernel
  (built freestanding), so it only depends on <stdint.h> outside EDK2.

  Kernel entry contract:
    - Signature: void kmain (BOOT_INFO *BootInfo), System V AMD64 ABI.
      RDI holds the HHDM virtual address of BOOT_INFO.
    - Interrupts are disabled and RSP + 8 is 16-byte aligned.
    - CR3 points to the bootloader's page tables, which map:
        * identity:  [0, MaxPhys)                       -> [0, MaxPhys)
        * HHDM:      [HhdmOffset, HhdmOffset + MaxPhys) -> [0, MaxPhys)
        * kernel:    the ELF PT_LOAD segments at their p_vaddr
      The identity map only exists for the CR3 switch and may be dropped
      (clear PML4[0..255]) once the kernel is running.
    - The firmware GDT is still loaded and there is no valid IDT; load
      your own GDT and IDT first.
    - Every address stored inside BOOT_INFO is PHYSICAL; add HhdmOffset to
      dereference it.
    - [VmmPoolPhys, VmmPoolPhys + VmmPoolSize) is the only memory the kernel
      allocates from. The memory map lists it as BootMemVmmPool.
    - [LogPhys, LogPhys + LogSize) is the log ring (HvLog.h), already
      initialized; the kernel attaches to it and keeps appending. LogPhys is
      0 if the loader could not reserve it. The map lists it as BootMemLog.

  Kernel build requirements: ET_EXEC, EM_X86_64, linked at or above
  0xFFFFFFFF80000000 (-mcmodel=kernel), no relocations.
**/

#ifndef HVBOOT_BOOT_INFO_H_
#define HVBOOT_BOOT_INFO_H_

#ifndef MDE_CPU_X64
#include <stdint.h>
typedef uint64_t  UINT64;
typedef uint32_t  UINT32;
#endif

#define BOOT_INFO_MAGIC    0x4F464E49544F4F42ULL  // "BOOTINFO"
#define BOOT_INFO_VERSION  3

typedef enum {
  BootMemUsable,
  BootMemReserved,
  BootMemAcpiReclaim,
  BootMemAcpiNvs,
  BootMemMmio,
  BootMemBootloaderReclaimable,   // loader image/pool, reusable once the identity map is gone
  BootMemKernel,                  // the loaded kernel image
  BootMemPageTables,              // the page tables CR3 points to at entry
  BootMemBootData,                // BOOT_INFO, this memory map and the initial stack
  BootMemRuntimeServices,         // UEFI runtime services code/data
  BootMemVmmPool,                 // the VMM's memory pool
  BootMemLog                      // the debug log ring (HvLog.h)
} BOOT_MEMORY_TYPE;

typedef struct {
  UINT64  Base;                   // physical
  UINT64  Length;                 // bytes
  UINT32  Type;                   // BOOT_MEMORY_TYPE
  UINT32  Reserved;
} BOOT_MEMORY_REGION;

typedef struct {
  UINT64  Base;                   // physical, 0 if there is no framebuffer
  UINT64  Size;                   // bytes
  UINT32  Width;                  // pixels
  UINT32  Height;                 // pixels
  UINT32  Pitch;                  // bytes per scanline
  UINT32  Bpp;                    // bits per pixel
  UINT32  RedMask;
  UINT32  GreenMask;
  UINT32  BlueMask;
  UINT32  ReservedMask;
} BOOT_FRAMEBUFFER;

typedef struct {
  UINT64              Magic;      // BOOT_INFO_MAGIC
  UINT32              Version;    // BOOT_INFO_VERSION
  UINT32              Size;       // sizeof (BOOT_INFO)

  UINT64              HhdmOffset; // virtual = physical + HhdmOffset

  UINT64              KernelPhysBase;
  UINT64              KernelVirtBase;
  UINT64              KernelSize;

  UINT64              MemoryMap;  // physical address of BOOT_MEMORY_REGION[]
  UINT64              MemoryMapCount;

  BOOT_FRAMEBUFFER    Framebuffer;

  UINT64              AcpiRsdp;   // physical, 0 if absent

  UINT64              VmmPoolPhys; // physical, page aligned, contiguous
  UINT64              VmmPoolSize; // bytes, page aligned

  UINT64              LogPhys;    // physical, 0 if there is no log ring
  UINT64              LogSize;    // bytes, header page included
} BOOT_INFO;

_Static_assert (sizeof (BOOT_MEMORY_REGION) == 24, "BOOT_MEMORY_REGION layout changed");
_Static_assert (sizeof (BOOT_FRAMEBUFFER) == 48, "BOOT_FRAMEBUFFER layout changed");
_Static_assert (sizeof (BOOT_INFO) == 152, "BOOT_INFO layout changed");
_Static_assert (BootMemVmmPool == 10, "BOOT_MEMORY_TYPE values changed");
_Static_assert (BootMemLog == 11, "BOOT_MEMORY_TYPE values changed");

#endif // HVBOOT_BOOT_INFO_H_
