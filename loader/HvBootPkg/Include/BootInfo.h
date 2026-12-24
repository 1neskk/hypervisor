/** @file The ABI between hvboot and the kernel, as the kernel's src/boot_info.h has it.
The contract is in docs/architecture.md, "Kernel entry contract". Outside EDK2,
this depends only on <stdint.h>. **/

#ifndef HVBOOT_BOOT_INFO_H_
#define HVBOOT_BOOT_INFO_H_

#ifndef MDE_CPU_X64
#include <stdint.h>
typedef uint64_t  UINT64;
typedef uint32_t  UINT32;
#endif

#define BOOT_INFO_MAGIC    0x4F464E49544F4F42ULL  // "BOOTINFO"
#define BOOT_INFO_VERSION  6                      // 6: the APIC-access page and guest 1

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
  BootMemLog,                     // the debug log ring (HvLog.h)
  BootMemApicAccess,              // the page that the VMCSs' APIC-access address names
  BootMemGuest1Ram,               // guest 1's own memory
  BootMemGuest1Image              // guest 1's kernel, initramfs and command line
} BOOT_MEMORY_TYPE;

typedef struct {
  UINT64  Base;                   // physical
  UINT64  Length;                 // bytes
  UINT32  Type;                   // BOOT_MEMORY_TYPE
  UINT32  Reserved;
} BOOT_MEMORY_REGION;

typedef struct {
  UINT64  Base;                   // physical, 0 if none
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
  UINT64  Phys;
  UINT64  Size;                   // bytes, 0 if there is none
} BOOT_RANGE;

// What hv.cfg asked for. All sizes are 0 without a valid hv.cfg.
typedef struct {
  BOOT_RANGE  LowRam;             // below 4 GiB
  BOOT_RANGE  HighRam;            // anywhere
  BOOT_RANGE  Kernel;             // the file as it is on disk, like the two below
  BOOT_RANGE  Initramfs;
  BOOT_RANGE  CommandLine;        // no terminating 0
} BOOT_GUEST1;

typedef struct {
  UINT64              Magic;
  UINT32              Version;
  UINT32              Size;

  UINT64              HhdmOffset; // virtual = physical + HhdmOffset

  UINT64              KernelPhysBase;
  UINT64              KernelVirtBase;
  UINT64              KernelSize;

  UINT64              MemoryMap;  // physical address of BOOT_MEMORY_REGION[]
  UINT64              MemoryMapCount;

  BOOT_FRAMEBUFFER    Framebuffer;

  UINT64              AcpiRsdp;   // physical, 0 if absent

  UINT64              VmmPoolPhys; // physical, page aligned
  UINT64              VmmPoolSize; // bytes, page aligned

  UINT64              LogPhys;    // physical, 0 if there is no log ring
  UINT64              LogSize;    // bytes, header page included

  UINT64              ApicAccessPhys; // physical, one page
  BOOT_GUEST1         Guest1;
} BOOT_INFO;

// The one ELF note in kernel.elf. It names the PCI function that the VMM keeps, so that
// the firmware's drivers can let go of it first. System V ABI, "Note Section"
#define BOOT_NOTE_NAME  "hvboot"
#define BOOT_NOTE_TYPE  1
typedef struct {
  UINT32  NameSize;               // with the terminating 0
  UINT32  DescSize;               // of LogReader
  UINT32  Type;
  char    Name[8];                // padded to 4 bytes
  UINT32  LogReader;              // PCI requester ID, 0 if there is none
} BOOT_NOTE;

// CPUID leaf VMM_CPUID_LEAF returns "ElfKernelVMM" in EBX, ECX and EDX, so hvboot
// can tell it already runs as guest 0. The kernel's boot_info.h has the same values.
#define VMM_CPUID_LEAF           0x40000000
#define VMM_CPUID_SIGNATURE_EBX  0x4B666C45   // "ElfK"
#define VMM_CPUID_SIGNATURE_ECX  0x656E7265   // "erne"
#define VMM_CPUID_SIGNATURE_EDX  0x4D4D566C   // "lVMM"

// The firmware context EnterKernel() saves, at the SAVE_* offsets in
// X64/Trampoline.nasm. The kernel resumes it as guest 0, from its own copy of the
// layout, boot_caller_state_t.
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
_Static_assert (sizeof (BOOT_INFO) == 240, "BOOT_INFO layout changed");
_Static_assert (sizeof (BOOT_NOTE) == 24, "BOOT_NOTE layout changed");
_Static_assert (BootMemVmmPool == 10, "BOOT_MEMORY_TYPE values changed");
_Static_assert (BootMemLog == 11, "BOOT_MEMORY_TYPE values changed");
_Static_assert (BootMemGuest1Image == 14, "BOOT_MEMORY_TYPE values changed");
_Static_assert (sizeof (BOOT_CALLER_STATE) == 104, "BOOT_CALLER_STATE layout changed");

#endif // HVBOOT_BOOT_INFO_H_
