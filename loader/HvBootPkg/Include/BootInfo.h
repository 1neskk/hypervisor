/** @file
  Boot information handed from the bootloader to the kernel.

  This header is shared by the bootloader (built with EDK2) and the kernel
  (built freestanding), so it only depends on <stdint.h> outside EDK2.

  Kernel entry contract:
    - Signature: void kmain (BOOT_INFO *BootInfo, UINT64 CallerState),
      System V AMD64 ABI. RDI holds the HHDM virtual address of BOOT_INFO,
      RSI the physical address of a BOOT_CALLER_STATE, which the firmware's
      identity map also maps.
    - hvboot calls the entry on the boot processor first, then on each
      application processor through EFI_MP_SERVICES_PROTOCOL.StartupAllAPs(),
      one processor at a time, with the same BOOT_INFO. Calls never overlap.
    - The kernel never returns. It puts the processor in VMX root operation
      and resumes the caller as guest 0: VM entry loads CallerState, and the
      guest starts at ResumeRip with RSP = ResumeRsp, in EnterKernel(), which
      pops what it pushed and returns to hvboot. A kernel that fails halts
      that processor instead.
    - Boot services are still running, and nothing calls ExitBootServices().
      The OS that the firmware boots next calls it, as guest 0.
    - Interrupts are disabled. Every call runs on the same kernel stack, from
      its top, with RSP + 8 16-byte aligned.
    - CR3 points to the bootloader's page tables, which map:
        * identity:  [0, MaxPhys)                       -> [0, MaxPhys)
        * HHDM:      [HhdmOffset, HhdmOffset + MaxPhys) -> [0, MaxPhys)
        * kernel:    the ELF PT_LOAD segments at their p_vaddr
    - The firmware's GDT and IDT are loaded; load your own.
    - Every address stored inside BOOT_INFO is PHYSICAL; add HhdmOffset to
      dereference it.
    - The memory map is the firmware's, taken before the first call. The
      firmware and hvboot still use what it lists as BootMemUsable and
      BootMemBootloaderReclaimable.
    - Every block hvboot hands over is EfiReservedMemoryType in the
      firmware's own map, which no OS uses: the kernel, its page tables,
      BOOT_INFO and its memory map, the stack, the VMM pool and the log ring.
      Guest 0's EPT leaves all of them out, so hvboot stops writing to the
      log ring once the boot processor runs as guest 0.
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
#define BOOT_INFO_VERSION  5                      // 5: entered on every CPU with boot services running; resumes the caller as guest 0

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

//
// The VMM answers CPUID leaf VMM_CPUID_LEAF with the maximum hypervisor leaf
// in EAX and "ElfKernelVMM" in EBX, ECX and EDX, so hvboot can tell it is
// already running as guest 0. The kernel's boot_info.h has the same values.
//
#define VMM_CPUID_LEAF           0x40000000
#define VMM_CPUID_SIGNATURE_EBX  0x4B666C45   // "ElfK"
#define VMM_CPUID_SIGNATURE_ECX  0x656E7265   // "erne"
#define VMM_CPUID_SIGNATURE_EDX  0x4D4D566C   // "lVMM"

//
// What EnterKernel() (X64/Trampoline.nasm) saves of its caller before it
// switches to the kernel. The kernel loads it into the guest-state area, so
// the caller resumes as guest 0. The kernel's boot_info.h has it as
// boot_caller_state_t; SAVE_* in Trampoline.nasm are these offsets.
//
#pragma pack (push, 1)
typedef struct {
  UINT64  Cr0;                    // before the kernel sets the VMX-fixed bits
  UINT64  Cr3;
  UINT64  Cr4;
  UINT16  GdtrLimit;              // SGDT layout
  UINT64  GdtrBase;
  UINT8   Reserved0[6];
  UINT16  IdtrLimit;              // SIDT layout
  UINT64  IdtrBase;
  UINT8   Reserved1[6];
  UINT64  FsBase;
  UINT64  GsBase;
  UINT16  Cs;
  UINT16  Ss;
  UINT16  Ds;
  UINT16  Es;
  UINT16  Fs;
  UINT16  Gs;
  UINT16  Tr;
  UINT16  Ldtr;
  UINT64  ResumeRip;              // where guest 0 starts
  UINT64  ResumeRsp;
} BOOT_CALLER_STATE;
#pragma pack (pop)

_Static_assert (sizeof (BOOT_MEMORY_REGION) == 24, "BOOT_MEMORY_REGION layout changed");
_Static_assert (sizeof (BOOT_FRAMEBUFFER) == 48, "BOOT_FRAMEBUFFER layout changed");
_Static_assert (sizeof (BOOT_INFO) == 152, "BOOT_INFO layout changed");
_Static_assert (BootMemVmmPool == 10, "BOOT_MEMORY_TYPE values changed");
_Static_assert (BootMemLog == 11, "BOOT_MEMORY_TYPE values changed");
_Static_assert (sizeof (BOOT_CALLER_STATE) == 104, "BOOT_CALLER_STATE layout changed");

#endif // HVBOOT_BOOT_INFO_H_
