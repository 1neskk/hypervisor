# Dual-OS hypervisor

A thin Intel VT-x type-1 hypervisor for a single PC. Windows 11 is guest 0. The loader
virtualizes every core in place and hands control back to the firmware's boot manager,
which starts Windows Boot Manager, so Windows boots through the real UEFI firmware.
Windows sees the real machine, minus the memory reserved for the VMM and Linux, the
IOMMU, the HPET and Linux's devices. Arch Linux is guest 1. The VMM boots its kernel
directly, with VMM-built ACPI tables and an e820 map that covers only Linux's share of
RAM.

A focus switch is a gang world switch. vCPU n of each guest always runs on hardware
thread n, and every hardware thread swaps guests behind a barrier. The frozen guest's
TSC offset grows by the time it spent frozen, so it resumes as if no time passed. The
NVIDIA dGPU is the only device that moves. Windows owns it by default, and Linux borrows
it for CUDA through a remove, reset and rescan handoff.

The design targets one desktop, an i7-12700K with 8 P-cores, 4 E-cores, 20 threads and a
UHD 770 iGPU, on an ASUS TUF B760M-PLUS WIFI II board, with an NVIDIA dGPU, two NVMe
drives and two monitors. [docs/architecture.md](docs/architecture.md) has the full
design, with the goals, non-goals, invariants, risks and milestone plan.

## Status

The project is early-stage and **not yet usable as a dual-OS machine**. It runs two guests
and switches between them, but guest 1 has no disk, display or network until M6.

The UEFI loader keeps boot services running and enters the kernel on every processor
through MP Services. Each processor runs VMXON and resumes the loader as guest 0 under an
identity EPT that leaves out the VMM's memory. The loader then returns to the firmware's
boot manager, which boots the next boot option as guest 0. VT-d DMA remapping keeps every
device out of the VMM's memory, except that one debug card may read the log ring. The VMM
denies and logs any other access that a guest or a device tries there. Every device
interrupt goes through VT-d interrupt remapping, and each guest has a virtual local APIC.

If the loader finds an `hv.cfg`, it also reserves RAM for guest 1 and loads a Linux kernel
and initramfs. The VMM boots that Linux on the first switch, with its own ACPI tables. All
processors then change guests together, and the clock of the frozen guest stands still.

M1 to M4 have run on the target machine as well as in QEMU. Arch boots through GRUB with
all 20 CPUs, in QEMU and on the target. Windows boots on the target, and has run a game
under M3 for a few hours. Under M5, both have run on the target as guest 0, and each has
switched to Linux and back once. The milestone plan and each milestone's exit test are
under Roadmap in the architecture doc.

Done:

- [x] IDT with #DF, NMI and #MC exception reports on IST stacks, and triple-fault halt
- [x] Polled 16550 UART on COM1, and a RAM log ring in `src/log/` that survives crashes
- [x] Memory pipeline: a frame allocator over the loader-reserved VMM pool, four-level
      VMM page tables that map the HHDM window and the kernel image, a first-fit kernel
      heap, and the panic path
- [x] CPUID and VMX capability MSR detection, which lists every feature the design
      relies on as required or optional and reports it over serial
- [x] ACPI table walk through the RSDP and the XSDT or RSDT, and a MADT parser that
      reports the usable processors and IOAPICs over serial
- [x] DMAR, MCFG and FADT parsers: VT-d remapping units and reserved memory regions,
      ECAM windows, and the PM1 control, PM timer and reset registers
- [x] Per-CPU GDT, TSS and IST stacks, one area per processor, reached through GS base
- [x] Reserved memory and VMXON on every core: the loader keeps boot services running,
      enters the kernel on each processor through MP Services, and checks that the
      firmware's memory map still reserves everything the VMM owns
- [x] VMCS and VMLAUNCH back into the firmware, identity EPT and INIT/SIPI, in M3,
      with an in-tree VM-entry checker
- [x] M3's exit test on the target: Arch boots through GRUB on all 20 CPUs under the
      VMM, and Windows boots under it and runs a game
- [x] VT-d DMA remapping on every unit, a hidden DMAR, and logged denials of CPU and
      device access to the VMM's memory, in M4
- [x] World switch between two guests on every processor at once, a directly booted Linux
      as guest 1, virtual APICs, VT-d interrupt remapping and a PCI filter, in M5, tested
      in QEMU
- [x] Host unit tests for the hardware-independent code, with all four ACPI parsers also
      checked against the target's real tables

Next:

- [ ] M5's exit test on the target: 1,000 switches, each under 1 ms on all 20 CPUs. In QEMU
      only the runs with 4 CPUs kept every switch under 1 ms
- [ ] Devices for guest 1, in M6, and the dGPU handoff, in M7
- [ ] An optional GOP framebuffer console

## Requirements

- Intel VT-x with EPT, unrestricted guest and VPID. AMD-V is not supported.
- Intel VT-d with interrupt remapping, for device passthrough.
- UEFI firmware with VT-x and VT-d enabled, CSM disabled so GPUs initialize via GOP, and
  Intel VMD disabled so each NVMe drive has its own PCI address.
- One GPU per guest that needs a display. The target machine keeps the iGPU enabled in
  firmware and boots Windows on the dGPU.

## Building

The build needs CMake 3.25 or later, NASM, Ninja, and GCC with GNU ld or Clang with LLD.
Without Ninja, the makefile falls back to GNU make.

```
make                  # release build (-O2 -DNDEBUG)
make debug            # debug build   (-O0 -g3 -fno-omit-frame-pointer)
make asan             # in-kernel KASAN and UBSan, reports over serial
make test             # host unit tests (tests/, via ctest)
make loader           # UEFI loader (hvboot.efi, see below)
make clean            # deletes the build directory
make help             # prints a help message
```

The build writes the kernel to `build/<preset>/kernel.elf`, linked in the higher half at
`0xFFFFFFFF80000000`, and symlinks `compile_commands.json` into `build/`. The build is
freestanding C23 with `-mgeneral-regs-only`. It uses no libc, and the VMM has no FPU or
SIMD instructions. `CMAKE_ARGS` only applies when a build directory is first configured,
so a Clang build needs its own root:

```
make debug BUILD_ROOT=build/clang CMAKE_ARGS=-DCMAKE_C_COMPILER=clang
```

### UEFI loader

`make loader` builds `loader/HvBootPkg`, the EDK2 package for the UEFI application
`HvBoot`. It builds against the EDK2 clone at `EDK2_DIR`, which defaults to
`~/sources/edk2-workspace/edk2` and must have BaseTools built. `LOADER_TARGET` selects
`DEBUG` or `RELEASE` and defaults to `DEBUG`. `LOADER_TOOLCHAIN` selects the EDK2
toolchain and defaults to `GCC`. The result is `build/loader/hvboot.efi`.

The loader reads `\kernel.elf` from the volume it started from. An ESP that holds the
loader as `\EFI\BOOT\BOOTX64.EFI` and the kernel as `\kernel.elf` therefore boots into
the kernel.

### Guest 1

Put a Linux kernel, its initramfs and this `hv.cfg` next to `kernel.elf` to define guest 1:

```
linux.ram_low = 512M
linux.ram_high = 4G
linux.kernel = /vmlinuz-linux-lts
linux.initramfs = /initramfs-linux-lts.img
linux.cmdline = console=ttyS0,115200 tsc=reliable
```

Without the file, or with a mistake in it, the machine boots with guest 0 alone. That
includes a `linux.ram_low` that leaves guest 0's boot loader too little memory. The keys
are described under The `hv.cfg` file in the architecture doc. Guest 1's console goes to
the VMM's log.

`hvctl` works in both guests and needs no driver and no privilege. Build it with
`gcc -O2 -o hvctl tools/hvctl.c`.

```
hvctl info              # which guest this is, and whether there is a guest 1
hvctl switch 30         # run guest 1, and come back after 30 seconds
hvctl stats             # how many switches ran, and how long they took
```

## Running in QEMU

The commands below are tested with QEMU and OVMF. Take `OVMF_CODE.fd` and
`OVMF_VARS.fd` from your distribution's OVMF or edk2-ovmf package, or build them from
EDK2. Stage the loader and kernel in a directory that QEMU serves as FAT:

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
    -machine q35,kernel-irqchip=split \
    -device intel-iommu,intremap=on \
    -drive if=pflash,format=raw,readonly=on,file=OVMF_CODE.fd \
    -drive if=pflash,format=raw,file=OVMF_VARS.fd \
    -drive file=fat:rw:esp,format=raw \
    -serial stdio \
    -no-reboot -no-shutdown
```

- `-serial stdio` is the console. The kernel logs to COM1 at 115200 8N1.
- Add `-s -S` to wait for gdb on port 1234.
- QEMU's software CPU, TCG, has no VMX. Everything from VMXON on needs `-accel kvm
  -cpu host` on a host with nested virtualization enabled. Nested virtualization is on
  when `/sys/module/kvm_intel/parameters/nested` reads `Y`. A Linux that runs under this
  VMM has no VMX, so it can't run these boots.
- `-device intel-iommu` gives the machine a VT-d unit, and needs the split irqchip for
  `intremap=on`. The kernel refuses to start without a DMAR table.
- For SMP work, add `-smp 4` or more.

## Testing

Hardware-independent logic is in files that include no asm and touch no hardware, so
the host build compiles it directly with the system compiler and libc. That covers the
allocators, the page-table and HHDM helpers, IDT policy, the VMX capability decoder, the
ACPI table walk, the MADT, FADT, MCFG and DMAR parsers, the VT-d tables and fault
records, and the xAPIC instruction decoder. `make test` builds the suites in `tests/`
and runs them under ASan and UBSan via ctest:

```
make test
```

Firmware tables dumped from the target are in `tests/fixtures/`.

The `asan` kernel preset links a small in-kernel sanitizer runtime, in
`src/sanitizers/`, that reports over serial:

- **KASAN** shadows only the kernel image, with a static 512 KiB shadow that covers up
  to 4 MiB. It catches out-of-bounds accesses to globals, including through `memcpy`,
  `memset` and `memmove`. It doesn't check the stack, boot info or HHDM yet. It halts
  on the first report.
- **UBSan** reports each check site once and keeps running, except for
  `__builtin_unreachable`.

## Debugging

- **Is this OS under the VMM?** Run `cpuid -1 -l 0x40000000`. Under the VMM it prints
  `hypervisor_id (0x40000000) = "ElfKernelVMM"`. The VMM leaves the hypervisor-present
  bit clear so that the OS sees bare metal, so `systemd-detect-virt`, `lscpu` and a plain
  `cpuid` report no hypervisor.
- **Serial.** The kernel logs to COM1 with `[subsystem]` prefixes. The target board has
  no COM header, so serial output is only readable in QEMU.
- **RAM log ring.** The loader and the kernel also append every log byte to a ring that
  the loader reserves in RAM. The kernel side is `src/log/hvlog.[ch]`. A second machine
  reads the ring live over PCIe DMA with a PCILeech FPGA and `tools/hvlog_tail.py`,
  which needs `leechcorepyc`. VT-d lets one card read the ring, and only read it. That
  is the card at `07:00.0`, unless you configure the build with
  `CMAKE_ARGS=-DLOG_READER=bb:dd.f`, after `make clean`. If the reader stops once VT-d
  is on, look for blocked DMA in the log, which names the card's address. Leave the
  reader running over a reset to get that log.
  `--prev` includes the previous run's tail.
  `--nmi` makes a hung kernel print its exception report, with RIP and the registers,
  into the ring before it halts. That only works until the kernel turns on interrupt
  remapping, because VT-d then blocks the card's NMI.
- **Guest 0 hangs while it boots.** Until guest 0 starts its second processor, the log
  gets a `[watch]` report every 5 s with where it is: RIP, the code around RIP and the
  return addresses on its stack. Leave the machine on for a minute before you reset it, so
  that the log has a few reports. "Debugging and testing" in the architecture doc says how
  to read them. If guest 0 is Linux, press `e` in GRUB and add
  `earlyprintk=serial,ttyS0,115200,keep` to the `linux` line. The log then has the
  kernel's messages too, as `[guest0]` lines.
- **Bochs.** It emulates VMX, including EPT, and names the VM-entry check that failed.
  That makes it the fastest way to find the cause of "VM entry failed: invalid guest
  state".
- **Test order.** Run the host unit tests first, then QEMU with KVM for fast iteration,
  then Bochs for entry diagnostics, then the real machine. On the real machine, boot
  `hvboot.efi` from a USB stick first, so a broken VMM never blocks a normal boot.

## Repository layout

```
src/                  the VMM, today the kernel that becomes it, in C23 and NASM
  main.c              kmain: init on the first call, then VMXON and guest 0 on each CPU
  console.[ch]        lock that keeps serial output from several CPUs apart
  kernel.[ch]         boot_info checks, then each subsystem's init in order
  panic.[ch]          panic() and halt_forever()
  boot_info.h         ABI between the loader and the kernel, versioned
  status.h            kstatus_t error codes
  serial.h            polled 16550 UART on COM1
  mem.[ch]            memcpy, memmove, memset, memcmp
  X64/*.asm           GDT/TSS loading, EFER check
  arch/               IDT, exception reports, per-CPU areas, CPUID/MSR/MMU wrappers, MTRRs, reset
  acpi/               ACPI table walk; MADT, FADT, MCFG and DMAR parsers
  mm/                 frame allocator, page tables, heap, HHDM, PMM, ranges hidden from guest 0
  vtd/                VT-d DMA remapping and the log of blocked DMA
  vmx/                VMX capabilities, VMXON, guest 0's VMCS and EPT, exit handlers, entry checker
  pci/                config space filter, MSI and MSI-X remapping
  guest/              the two guests, the world switch, their interrupts and emulated devices
  lib/                barrier, spinlock, 64-bit multiply and divide
  log/                RAM log ring, a debug log that survives crashes
  sanitizers/         in-kernel KASAN and UBSan runtime, asan preset only
loader/HvBootPkg/     EDK2 package for hvboot.efi, the UEFI loader
tests/                host unit tests, built with the system compiler and libc under ASan and UBSan
tools/hvlog_tail.py   reads the log ring over PCIe DMA from a second machine
tools/hvctl.c         asks the VMM for a switch, from either guest
docs/architecture.md  the design
link.ld               higher-half link script
CMakeLists.txt        kernel build; the makefile wraps the presets
```

## License

Apache-2.0. See [LICENSE](LICENSE).

## References

- [Intel SDM Vol. 3A](https://www.intel.com/content/dam/www/public/us/en/documents/manuals/64-ia-32-architectures-software-developer-vol-3a-part-1-manual.pdf)
  and [Vol. 3C, for the VMCS, VM entries and exits, and EPT.](https://www.intel.com/content/dam/www/public/us/en/documents/manuals/64-ia-32-architectures-software-developer-vol-3c-part-3-manual.pdf)
- [Intel Virtualization Technology for Directed I/O, Architecture Specification.](https://www.intel.com/content/www/us/en/content-details/919688/intel-virtualization-technology-for-directed-i-o-architecture-specification.html)
- [OSDev wiki](https://wiki.osdev.org/).
- [PC16550D UART datasheet](https://media.digikey.com/pdf/Data%20Sheets/Texas%20Instruments%20PDFs/PC16550D.pdf).
- Reference code, read for technique: [MiniVisor](https://github.com/tandasat/MiniVisorPkg)
  and [SimpleVisor](https://github.com/ionescu007/SimpleVisor), two UEFI-launched VMMs;
  [cloud-hypervisor](https://github.com/cloud-hypervisor/cloud-hypervisor), for its
  minimal ACPI for Linux guests; and Linux's `arch/x86/kernel/jailhouse.c`.
