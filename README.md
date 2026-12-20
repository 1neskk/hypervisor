# Dual-OS Hypervisor

A thin Intel VT-x type-1 hypervisor for a single PC. Windows 11 is guest 0: the loader
virtualizes every core in place and chain-loads Windows Boot Manager, so Windows boots
through the real UEFI firmware and sees almost the real machine. Arch Linux is guest 1:
the VMM direct-boots its kernel with VMM-built ACPI tables and an e820 map covering only
its share of RAM. A focus switch is a gang world switch — vCPU n of each guest always
runs on hardware thread n, and every hardware thread swaps guests behind a barrier, with
the frozen guest's TSC offset absorbing the frozen time so it resumes as if no time
passed. The NVIDIA dGPU is the only device that moves: Windows owns it by default, Linux
borrows it for CUDA through a remove/reset/rescan handoff.

This is a single-machine design, developed against one specific desktop: i7-12700K
(8 P-cores + 4 E-cores, 20 threads, UHD 770 iGPU), ASUS TUF B760M-PLUS WIFI II, an
NVIDIA dGPU, two NVMe drives and two monitors. The full design — goals, non-goals,
invariants, risks and the milestone plan — is in [docs/architecture.md](docs/architecture.md).

## Status

Early-stage and **not yet usable as a hypervisor**: there is no VMXON, EPT, SMP or
device passthrough yet. The kernel boots from the UEFI loader, programs the UART,
loads the boot CPU's own GDT, TSS and IST stacks, and installs the IDT. It brings up
the frame allocator, page tables and heap over the loader-reserved memory pool. It
reads the ACPI MADT, FADT, MCFG and DMAR, prepares a per-CPU area for every processor,
and reports the CPU's VMX capabilities over serial. M1 has run on the target machine
as well as in QEMU. M2 has run in QEMU only. The milestone plan and each milestone's
exit test are under Roadmap in the architecture doc.

Done:

- [x] IDT with #DF, NMI and #MC exception reports on IST stacks, and triple-fault halt
- [x] Polled 16550 UART on COM1, and a crash-surviving RAM log ring (`src/log/`)
- [x] Memory pipeline: frame allocator over the loader-reserved VMM pool, four-level VMM
      page tables (HHDM window + kernel image), first-fit kernel heap, panic path
- [x] CPUID and VMX capability MSR detection: every feature the design relies on, listed
      as required or optional and reported over serial
- [x] ACPI table walk (RSDP, XSDT/RSDT) and MADT parser: the usable processors and
      IOAPICs, reported over serial
- [x] DMAR, MCFG and FADT parsers: VT-d remapping units and reserved memory regions,
      ECAM windows, and the PM1 control, PM timer and reset registers
- [x] Per-CPU GDT, TSS and IST stacks: one area per processor, reached through GS base
- [x] Host unit tests for the allocator, page tables, heap, HHDM, IDT, log ring, VMX
      decoder and ACPI parsers, with the MADT parser also checked against the target's
      real table

Next:

- [ ] VMXON on every core, identity EPT, INIT/SIPI — M3
- [ ] VT-d, world switch, dGPU handoff — M4–M7
- [ ] GOP framebuffer console (optional)

## Requirements

- Intel VT-x with EPT, unrestricted guest and VPID. AMD-V is not supported.
- Intel VT-d with interrupt remapping, for device passthrough.
- UEFI firmware with VT-x and VT-d enabled; CSM disabled so GPUs initialize via GOP.
- One GPU per guest that needs a display (the target machine keeps the iGPU enabled in
  firmware and boots Windows on the dGPU).

## Building

Requires CMake 3.25+, NASM, Ninja (the makefile falls back to GNU make), and GCC with
GNU ld or Clang with LLD.

```
make                  # release build (-O2 -DNDEBUG)
make debug            # debug build   (-O0 -g3 -fno-omit-frame-pointer)
make asan             # in-kernel KASAN + UBSan, reports over serial
make test             # host unit tests (tests/, via ctest)
make loader           # UEFI loader (hvboot.efi, see below)
make clean            # deletes the build directory
make help             # prints a help message
```

The kernel is written to `build/<preset>/kernel.elf`, linked higher-half at
`0xFFFFFFFF80000000`, with `compile_commands.json` symlinked into `build/`. The build is
freestanding C23 with `-mgeneral-regs-only`: no libc, and no FPU or SIMD instructions in
the VMM. `CMAKE_ARGS` only applies when a build directory is first configured, so a
Clang build needs its own root:

```
make debug BUILD_ROOT=build/clang CMAKE_ARGS=-DCMAKE_C_COMPILER=clang
```

### UEFI loader

`make loader` builds `loader/HvBootPkg` (EDK2 package for the UEFI application `HvBoot`)
against an EDK2 clone with BaseTools built, at `EDK2_DIR` (default
`~/sources/edk2-workspace/edk2`). `LOADER_TARGET` (`DEBUG` or `RELEASE`, default
`DEBUG`) and `LOADER_TOOLCHAIN` (default `GCC`) select the EDK2 build. The result is
`build/loader/hvboot.efi`.

The loader reads `\kernel.elf` from the volume it was started from, so an ESP holding
the loader as `\EFI\BOOT\BOOTX64.EFI` and the kernel as `\kernel.elf` boots straight
into the kernel.

## Running in QEMU

Tested with QEMU and OVMF (`OVMF_CODE.fd` / `OVMF_VARS.fd` from your distribution's
OVMF/edk2-ovmf package, or built from EDK2). Stage the loader and kernel in a directory
served as FAT:

```
mkdir -p esp/EFI/BOOT
cp build/loader/hvboot.efi esp/EFI/BOOT/BOOTX64.efi
cp build/release/kernel.elf esp/kernel.elf
```

```
qemu-system-x86_64 \
    -m 512M \
    -cpu host \
    -accel kvm \
    -machine q35 \
    -drive if=pflash,format=raw,readonly=on,file=OVMF_CODE.fd \
    -drive if=pflash,format=raw,file=OVMF_VARS.fd \
    -drive file=fat:rw:esp,format=raw \
    -serial stdio \
    -no-reboot -no-shutdown
```

- `-serial stdio` is the console; the kernel logs to COM1 at 115200 8N1.
- Add `-s -S` to wait for gdb on port 1234.
- QEMU's software CPU (TCG) has no VMX. Everything from VMXON on needs `-accel kvm
  -cpu host` on a host with nested virtualization enabled (`/sys/module/kvm_intel/parameters/nested`
  reads `Y`).
- VT-d work: add `-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on`.
- SMP work: add `-smp 4` or more.

## Testing

Hardware-independent logic lives in files that include no asm and touch no hardware, so
the host build compiles it directly with the system compiler and libc. That covers the
allocators, the page-table and HHDM helpers, IDT policy, the VMX capability decoder, the
ACPI table walk, and the MADT, FADT, MCFG and DMAR parsers. `make test` builds the
suites in `tests/` and runs them under ASan and UBSan via ctest:

```
make test
```

Firmware tables dumped from the target are in `tests/fixtures/`.

The `asan` kernel preset links a small in-kernel sanitizer runtime (`src/sanitizers/`)
that reports over serial:

- **KASAN** shadows only the kernel image (a static 512 KiB shadow covering up to
  4 MiB), so it catches out-of-bounds accesses to globals, including through
  `memcpy`/`memset`/`memmove`. The stack, boot info and HHDM are not checked yet. It
  halts on the first report.
- **UBSan** reports each check site once and keeps running, except for
  `__builtin_unreachable`.

## Debugging

- **Serial.** The kernel logs to COM1 with `[subsystem]` prefixes. The target board has
  no COM header, so serial is mainly a QEMU convenience there.
- **RAM log ring.** Every log byte is also appended to a ring the loader reserves in RAM
  (`src/log/hvlog.[ch]`). A second machine reads it live over PCIe DMA with a PCILeech
  FPGA and `tools/hvlog_tail.py` (needs `leechcorepyc`), so the log survives hangs.
  `--prev` includes the previous run's tail; `--nmi` makes a hung kernel print its
  exception report (RIP and the registers) into the ring before halting.
- **Bochs.** It emulates VMX including EPT and names the failing VM-entry check — the
  fastest way past "VM entry failed: invalid guest state".
- **Order of attack.** Host unit tests first, then QEMU with KVM for fast iteration,
  then Bochs for entry diagnostics, then the real machine — booting `hvboot.efi` from a
  USB stick first, so a broken VMM never blocks a normal boot.

## Repository layout

```
src/                  the VMM (today: the kernel that becomes it), C23 + NASM
  main.c              kmain: UART init, .init_array constructors, kernel_init
  kernel.[ch]         boot_info checks, then each subsystem's init in order
  panic.[ch]          panic() and halt_forever()
  boot_info.h         loader <-> kernel ABI, versioned
  status.h            kstatus_t error codes
  serial.h            polled 16550 UART on COM1
  mem.[ch]            memcpy, memmove, memset, memcmp
  X64/*.asm           GDT/TSS loading, EFER check
  arch/               IDT, exception reports, per-CPU areas, CPUID/MSR/MMU wrappers
  acpi/               ACPI table walk; MADT, FADT, MCFG and DMAR parsers
  mm/                 frame allocator, page tables, heap, HHDM, PMM
  vmx/                VMX capability detection, VMCS field encodings
  log/                RAM log ring (crash-surviving debug log)
  sanitizers/         in-kernel KASAN + UBSan runtime (asan preset only)
loader/HvBootPkg/     EDK2 package for hvboot.efi, the UEFI loader
tests/                host unit tests (system compiler + libc, ASan + UBSan)
tools/hvlog_tail.py   reads the log ring over PCIe DMA from a second machine
docs/architecture.md  the design
link.ld               higher-half link script
CMakeLists.txt        kernel build; makefile wraps the presets
```

## License

Apache-2.0. See [LICENSE](LICENSE).

## References

- [Intel® SDM Vol. 3A](https://www.intel.com/content/dam/www/public/us/en/documents/manuals/64-ia-32-architectures-software-developer-vol-3a-part-1-manual.pdf)
  and [Vol. 3C: VMCS, VM entries and exits, EPT.](https://www.intel.com/content/dam/www/public/us/en/documents/manuals/64-ia-32-architectures-software-developer-vol-3c-part-3-manual.pdf)
- [Intel Virtualization Technology for Directed I/O, Architecture Specification.](https://www.intel.com/content/www/us/en/content-details/919688/intel-virtualization-technology-for-directed-i-o-architecture-specification.html)
- [OSDev wiki](https://wiki.osdev.org/).
- [PC16550D UART datasheet](https://media.digikey.com/pdf/Data%20Sheets/Texas%20Instruments%20PDFs/PC16550D.pdf).
- Reference code, read for technique: [MiniVisor](https://github.com/tandasat/MiniVisorPkg)
  and [SimpleVisor](https://github.com/ionescu007/SimpleVisor) (UEFI-launched VMMs),
  [cloud-hypervisor](https://github.com/cloud-hypervisor/cloud-hypervisor) (minimal ACPI
  for Linux guests), and Linux's `arch/x86/kernel/jailhouse.c`.