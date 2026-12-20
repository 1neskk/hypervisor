/** @file
  Boot information handed from the bootloader to the kernel.

  This header is shared by the bootloader (built with EDK2) and the kernel
  (built freestanding), so it only depends on <stdint.h> outside EDK2.

  Kernel entry contract:
    - Signature: void kmain (BOOT_INFO *BootInfo), System V AMD64 ABI.
      RDI holds the HHDM virtual address of BOOT_INFO.
    - hvboot calls the entry on the boot processor first, then on each
      application processor through EFI_MP_SERVICES_PROTOCOL.StartupAllAPs(),
      one processor at a time, with the same BOOT_INFO. Every call returns
      to hvboot. A kernel that fails halts that processor instead.
    - Boot services are still running, and nothing calls ExitBootServices().
    - Interrupts are disabled. Every call runs on the same kernel stack, from
      its top, with RSP + 8 16-byte aligned. Calls never overlap.
    - CR3 points to the bootloader's page tables, which map:
        * identity:  [0, MaxPhys)                       -> [0, MaxPhys)
        * HHDM:      [HhdmOffset, HhdmOffset + MaxPhys) -> [0, MaxPhys)
        * kernel:    the ELF PT_LOAD segments at their p_vaddr
      Every call returns into hvboot's code, which only the identity map
      holds, so the kernel leaves these tables as they are and loads this
      CR3 again before it returns.
    - The firmware's GDT and IDT are loaded; load your own. After the return
      hvboot restores the firmware's CR3, GDTR, IDTR, segment selectors, TR,
      IA32_FS_BASE, IA32_GS_BASE, IA32_KERNEL_GS_BASE and RFLAGS. The kernel
      keeps the System V callee-saved registers. CR0, CR4 and the other MSRs
      stay as the kernel leaves them, so the processor stays in VMX root
      operation after the return.
    - Every address stored inside BOOT_INFO is PHYSICAL; add HhdmOffset to
      dereference it.
    - The memory map is the firmware's, taken before the first call. The
      firmware and hvboot still use what it lists as BootMemUsable and
      BootMemBootloaderReclaimable.
    - Every block hvboot hands over is EfiReservedMemoryType in the
      firmware's own map, which no OS uses: the kernel, its page tables,
      BOOT_INFO and its memory map, the stack, the VMM pool and the log ring.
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
#define BOOT_INFO_VERSION  4                      // 4: entered on every CPU with boot services running, and returns

typedef enum {
  BootMemUsable,
  BootMemReserved,
  BootMemAcpiReclaim,
  BootMemAcpiNvs,
  BootMemMmio,
  BootMemBootloaderReclaimable,   // loader image and pool; hvboot keeps running from them
  BootMemKernel,                  // the loaded kernel image
  BootMemPageTables,              // the page tables CR3 points to at entry
  BootMemBootData,                // BOOT_INFO, this memory map and the kernel stack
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
