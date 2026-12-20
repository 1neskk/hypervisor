# AGENTS.md

Guidance for AI coding agents working in this repository.

## What this is

A bare-metal Intel VT-x type-1 hypervisor in C23 and NASM. The end goal is a VMM that holds Windows and Arch Linux on one PC, runs one at a time, and switches every core between them on a hotkey, lending the NVIDIA dGPU between them. [`docs/architecture.md`](docs/architecture.md) is the design: read the sections your task touches before changing code.

**Current stage: M2, discovery and per-CPU state, is code complete. Its exit test passes in QEMU and has not run on the target yet. M3 is next.** M1, kernel foundations, is done and has run on the target machine. The EDK2 loader in `loader/HvBootPkg` (`hvboot.efi`) boots `kernel.elf`. The kernel programs the COM1 UART, attaches the RAM log ring and validates `boot_info`. It loads the boot CPU's per-CPU area, which holds that CPU's own GDT, TSS and IST stacks, and points GS base at it. It installs an IDT whose exception handlers report on serial and halt. It sets up the physical frame allocator over the VMM pool the loader reserves, builds the VMM's own four-level page tables (HHDM window and kernel image, nothing identity mapped) and switches CR3 to them, and brings up a first-fit kernel heap out of the pool. For M2 it then follows the RSDP and XSDT to the MADT, FADT, MCFG and DMAR, parses them and prints what it keeps. It prepares a per-CPU area for every processor the MADT lists, then checks and reports the boot CPU's VMX capabilities. There is no VMXON, EPT, SMP or VT-d code yet. The milestone list and each milestone's exit test are under Roadmap in the architecture doc.

The design targets one machine: i7-12700K (8 P-cores + 4 E-cores, 20 threads, UHD 770 iGPU), ASUS TUF B760M-PLUS WIFI II, an NVIDIA dGPU, two NVMe drives (Windows, Arch), two monitors.

## How to work here

- Implement features end to end and leave the result uncommitted in the working tree; the owner reviews the diff before anything is committed. Work in milestone order, and keep the build green whenever you hand work back.
- Don't commit, amend, rebase or push unless the owner asks you to in the current session. A request to commit covers that commit only, not later work.
- The owner reads the code to learn the hardware. Comment non-obvious hardware behavior and cite the spec (see Code conventions).
- Stop and ask before you:
  - break an invariant listed below
  - change `boot_info` in a way the loader can't follow in the same change
  - add a dependency or vendored code (it must be Apache-2.0 compatible)
- Never claim a result you didn't observe. If you couldn't boot it, say so.

## Layout

```
src/                  VMM (today: the kernel that becomes it), freestanding C23 + NASM
  main.c              kmain: loader entry, inits the UART, runs .init_array constructors, calls kernel_init
  kernel.c, kernel.h  kernel_init: boot_info checks, then each subsystem's init in order; GDT and TSS descriptor types, write_tss
  panic.c, panic.h    panic() and halt_forever()
  boot_info.h         loader <-> kernel ABI, versioned
  status.h            kstatus_t error codes
  serial.h            polled 16550 UART on COM1: register names, uart_init, putc, puts, puthex, putdec, kv
  mem.c, mem.h        memcpy, memmove, memset, memcmp (the compiler emits calls to these)
  X64/*.asm           NASM: GDT/TSS loading, EFER check
  arch/idt.c, idt.h   exception vectors, IDT gate encoding and table policy (host-tested)
  arch/exception.*    LIDT, exception frame, decoded serial report; exception_entry.asm has the stubs
  arch/percpu.*       per-CPU areas (GDT, TSS, IST1 #DF, IST2 NMI, IST3 #MC stacks), this_cpu() through GS base
  arch/cpuid.h        CPUID wrapper and the leaves and feature bits the VMM reads
  arch/msr.h          RDMSR/WRMSR wrappers and the MSR indices the VMM reads
  arch/mmu.h          CR3 load and INVLPG
  log/hvlog.*         RAM log ring that every serial byte also goes to, kept across resets (host-tested)
  acpi/tables.*       RSDP, XSDT/RSDT and lookup by signature, through a caller's map function (host-tested)
  acpi/madt.*         MADT parser: usable processors, IOAPICs, local APIC address (host-tested)
  acpi/fadt.*         FADT parser: PM1 control, PM timer, reset register, SCI, flags, any revision (host-tested)
  acpi/mcfg.*         MCFG parser: ECAM windows (host-tested)
  acpi/dmar.*         DMAR parser: VT-d remapping units, reserved memory regions, device scopes (host-tested)
  acpi/acpi.*         acpi_init: walks the firmware's tables through the HHDM and prints the report
  mm/page.h           page and large-page sizes
  mm/hhdm.*           phys_to_virt / virt_to_phys over the HHDM offset, the span it maps, hhdm_covers() (host-tested)
  mm/frame_alloc.*    first-fit bitmap frame allocator over one pool (host-tested)
  mm/pmm.*            the kernel's allocator over the boot_info VMM pool: zeroes, panics on bad frees
  mm/pagetable.*      four-level page tables: map, unmap, translate; the shape the EPT will take (host-tested)
  mm/heap.*           first-fit kernel heap over one region of the pool (host-tested)
  vmx/vmcs.h          VMCS control bits the VMM reads or sets
  vmx/caps.*          VMX capability MSR decoder, the features the design needs, vmx_ctl_value() (host-tested)
  vmx/vmm.*           vmm_init: vendor, VMX and IA32_FEATURE_CONTROL checks, the VMX capability report
  sanitizers/         in-kernel KASAN + UBSan runtime (asan preset only)
tests/                host unit tests (system compiler + libc, under ASan/UBSan)
tests/fixtures/       firmware tables dumped from the target, loaded with #embed
tools/hvlog_tail.py   reads the log ring from a second PC over PCIe DMA (PCILeech)
docs/architecture.md  the design
link.ld               higher-half link at 0xFFFFFFFF80000000
CMakeLists.txt        kernel build; makefile wraps the presets
loader/HvBootPkg/     EDK2 package for hvboot.efi (UEFI application HvBoot), built by `make loader`
```

Create these subsystem directories as their first file lands; don't pre-create empty trees:

| Directory | Contents |
| --- | --- |
| `src/arch/` | IDT, per-CPU data, CPUID/MSR helpers, asm |
| `src/mm/` | Frame allocator, page tables, heap |
| `src/log/` | The RAM log ring |
| `src/acpi/` | Table parsing for the VMM, table generation for guest 1 |
| `src/vmx/` | VMXON, VMCS, exit dispatch, EPT |
| `src/vtd/` | DMA and interrupt remapping |
| `src/pci/` | ECAM, config filtering, the shadowed dGPU root port |
| `src/guest/` | Guest objects, guest 0 and guest 1 boot, world switch |
| `src/lib/` | mem*, string and formatting helpers |

Move existing files into this layout as a separate `refactor:` change, not mixed with behavior changes. If a task needs both, do the move first and stop so the owner can review and commit it on its own.

## Build, test, run

Requires CMake 3.25+, NASM, Ninja (the makefile falls back to Unix Makefiles), and GCC with GNU ld or Clang with LLD.

```sh
make                      # release preset  -> build/release/kernel.elf
make debug                # -O0 -g3
make asan                 # in-kernel KASAN + UBSan, reports over serial
make test                 # host unit tests (build/test, via ctest)
make loader               # EDK2 loader     -> build/loader/hvboot.efi
make clean                # deletes build/
make debug BUILD_ROOT=build/clang CMAKE_ARGS=-DCMAKE_C_COMPILER=clang
```

`make loader` builds against the EDK2 clone at `EDK2_DIR` (default `~/sources/edk2-workspace/edk2`, BaseTools already built). `LOADER_TARGET` (`DEBUG` or `RELEASE`, default `DEBUG`) and `LOADER_TOOLCHAIN` (default `GCC`) select the EDK2 build. The EDK2 workspace lives in `build/loader/`, so the clone is never written to.

`CMAKE_ARGS` only applies when a build directory is first configured, so build Clang in its own `BUILD_ROOT`. `build/compile_commands.json` links to the most recently configured preset.

A change is done when all of these hold:

1. `make release debug asan` succeeds with GCC and no warnings. `-Werror` is on, and the linker must be silent too.
2. If you changed build flags or compiler-sensitive code, the same three presets also succeed with Clang.
3. `make test` passes.
4. `objdump -d build/release/kernel.elf | grep -cE '%[xyz]mm|%st'` prints `0` (no FPU or SIMD in the VMM).
5. If you changed a boot or runtime path, you booted it in QEMU and read the serial log. If you couldn't boot (no loader or OVMF in your environment), say so in your summary.

Running in QEMU:

- The README command copies `build/loader/hvboot.efi` to `esp/EFI/BOOT/BOOTX64.efi` and the kernel to `esp/kernel.elf`, serves `esp/` as a FAT drive, and boots it with OVMF under KVM. Add `-s -S` to wait for gdb on port 1234. The owner's gitignored `qemu/run*.sh` scripts pass `-s -S`, so don't run them unattended.
- To boot unattended, stage the ESP and a copy of `OVMF_VARS` in a scratch directory, swap `-serial stdio` for `-serial file:serial.log -display none -monitor none`, add `-d int,cpu_reset -D qemu.log`, and run QEMU under `timeout` with stdin from `/dev/null`. After `[kernel] SUCCESS` the kernel halts forever, so exit status 124 from `timeout` is the normal ending. QEMU logs two "CPU Reset" lines per CPU at power-on; they are not triple faults. Arch's OVMF is at `/usr/share/edk2/x64/OVMF_CODE.4m.fd` and `OVMF_VARS.4m.fd`.
- QEMU's software CPU (TCG) has no VMX. Anything from VMXON onward needs `-accel kvm -cpu host` on a host with nested virtualization (`/sys/module/kvm_intel/parameters/nested` reads `Y`).
- For ACPI and SMP work, `-smp 20` matches the target's thread count. For VT-d work, add `-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on`; QEMU then also publishes a DMAR table.
- When VM entry fails with invalid guest state, Bochs reports which check failed.

## Code conventions

Match the existing code:

- **Language:** freestanding C23. Use only freestanding headers (`stdint.h`, `stddef.h`, `stdbool.h`, `stdarg.h`, `stdalign.h`, `limits.h`); there is no libc.
- **Style:** 4-space indent and braces on the same line. Functions and variables are `snake_case`, typedefs end in `_t`, macros and constants are `UPPER_CASE`. Headers use `#ifndef NAME_H` guards. Write `T *p` in new code.
- **Errors:** a function that can fail returns `kstatus_t`: negative is an error, 0 is success, positive is a warning.
  - Test results with `kstatus_failed()` or `kstatus_succeeded()`, and propagate failures.
  - Add new codes to `KSTATUS_LIST` with the next negative value.
  - The enum is `[[nodiscard]]`, so a discarded status fails the build.
- **Firmware data is untrusted input.** Before reading an ACPI table or another firmware structure, check its length against what is mapped, and its checksum where the format has one. Fail with `KSTATUS_MALFORMED` or `KSTATUS_BAD_CHECKSUM`, and report which structure was bad on serial.
- **Hardware structures:** use packed structs with `_Static_assert` on size and key offsets, as `kernel.c` does for the TSS and `src/acpi/` does for ACPI tables.
  - Name every architectural constant once in a header: MSR indices, VMCS field encodings, CR/EFER bits, exit reasons. No bare magic numbers in logic.
  - Cite the source beside each definition by volume and section title, for example `// SDM Vol. 3C, "Guest Register State"` or `// ACPI 6.5, "Processor Local APIC Structure"`. Section numbers shift between revisions, so cite titles.
  - Firmware tables pack structures back to back, so fields are often misaligned. Read them through packed structs, never through a cast to an aligned type; UBSan in `make test` catches the cast.
- **Addresses:** physical addresses are `uint64_t` named `*_phys`; virtual addresses are pointers.
  - Convert through one helper pair over the HHDM offset, never with inline `+ hhdm_offset`.
  - Existing code converts inline; switch it to the helpers when you touch it.
  - Check a physical address firmware hands over with `hhdm_covers()` before reading it through `phys_to_virt()`, so a bad pointer is an error instead of a page fault.
- **Inline asm:** mark it `volatile` when it has side effects, with explicit `"memory"` and `"cc"` clobbers.
  - Give each VMX instruction one wrapper, all in a single header, and have each wrapper return `kstatus_t`.
  - Each wrapper checks CF (VMfailInvalid) and ZF (VMfailValid); on ZF it reads the VM-instruction error field.
- **NASM:** `bits 64`, one routine per global symbol, System V AMD64 ABI for anything callable from C, and comments on register use. End every `.asm` file with `section .note.GNU-stack noalloc noexec nowrite progbits`.
- **No floating point or SIMD in the VMM.** Exit handlers run on top of the guest's live FPU/SIMD state; only the world switch saves and restores it. The build passes `-mgeneral-regs-only`, so keep it, and use `rep movsb` for bulk copies.
- **Interrupts:** keep them disabled in VMX root, and in the kernel until the IDT and its handlers exist. Never `sti` in root mode.
- **Per-CPU state:** keep it in `percpu_t`, the per-CPU area in `src/arch/percpu.h`, never in globals. `this_cpu()` reaches the running CPU's area through GS base. Each CPU's GDT, TSS and IST stacks are already in its area.
- **Memory:** no dynamic allocation before the frame allocator exists. After that, allocate from the VMM heap carved out of loader-reserved memory.
- **Logging:** serial only, with a `[subsystem]` prefix. Addresses and register values in hex (`puthex`, `kv`), counts and indices in decimal (`putdec`). Nothing on the VM-exit fast path except behind a debug flag.

## Architecture invariants

Changing any of these needs the owner's agreement and an update to `docs/architecture.md` in the same change:

1. Windows is guest 0. It boots through the real firmware after hvboot virtualizes every core in place.
2. Linux is guest 1. The VMM boots it directly with VMM-built ACPI tables and an e820 map.
3. vCPU n of every guest runs only on hardware thread n. A switch is a gang switch of all 20 threads behind a barrier, and there is no scheduler.
4. Each guest's EPT maps its own RAM with guest-physical = host-physical. The only exception is guest 1's first 1 MiB.
5. Every PCI function has exactly one owner: the VMM, guest 0 or guest 1. Only the dGPU moves, and only through the handoff.
6. VMM memory is never mapped into any guest's EPT or any IOMMU domain.
7. No device emulation on data paths. The VMM handles config space, interrupts, time and power, plus the few emulated devices the design names.
8. `boot_info` is the loader and VMM ABI. Any layout change bumps `BOOT_INFO_VERSION`, updates both sides in one commit, and keeps the `_Static_assert`s.

## Tests

- Keep hardware-independent logic in files that include no asm and touch no hardware, so `tests/` can compile them directly. Examples: memory-map and ACPI parsers, the frame allocator, page-table and EPT builders, bitmap helpers.
- When such code has to follow physical addresses or read MSRs, take the access as a callback (`acpi_map_fn` in `acpi/tables.h`, `pt_virt_fn` in `mm/pagetable.h`, the MSR reader `vmx_caps_read()` takes). The kernel passes the real one; a test passes a fake that serves buffers and fails any access outside them.
- Build test fixtures from real hardware where you can. The target's APIC IDs are in `/proc/cpuinfo` on its Arch install; its ACPI tables are in `/sys/firmware/acpi/tables/` (root only). Copy a dumped table into `tests/fixtures/` byte for byte. The test loads it with C23 `#embed`, as `test_acpi_madt.c` does.
- Each such module gets `tests/test_<module>.c`, registered in `tests/CMakeLists.txt` with `add_host_test`. Use `CHECK` and `CHECK_EQ` from `tests/test.h`, and end `main` with `return test_result();`.
- Kernel code whose names clash with libc compiles under renamed symbols, as `mem.c` does in `tests/CMakeLists.txt`.
- A fix to host-testable code comes with a test that failed before the fix.

## Commits

Commit only when the owner asks (see How to work here). These rules apply when you do, and when you suggest a commit message:

- Subjects follow the existing conventional style: `feat:`, `fix:`, `refactor:`, `build:`, `docs:`, `test:`. Lowercase, imperative, no trailing period, 72 characters at most.
- One logical change per commit. Keep file moves and renames out of behavior changes.
- Tick the matching README TODO item in the change that completes it.

## References

- Intel SDM, mainly Vol. 3C: VMCS, VM entries and exits, EPT, APIC virtualization.
- Intel Virtualization Technology for Directed I/O, Architecture Specification.
- [ACPI 6.5](https://uefi.org/specs/ACPI/6.5/); PCI Express Base Specification (hot-plug, ACS, resets); UEFI 2.10 (MP Services, memory types). The EDK2 clone `make loader` uses has ACPI, DMAR and MCFG layouts as C structs in `MdePkg/Include/IndustryStandard/` (`Acpi65.h`, `DmaRemappingReportingTable.h`, `MemoryMappedConfigurationSpaceAccessTable.h`): handy for checking field offsets.
- Linux x86 boot protocol: `Documentation/arch/x86/boot.rst`.
- [OSDev wiki](https://wiki.osdev.org/).
- Reference code: [MiniVisorPkg](https://github.com/tandasat/MiniVisorPkg) and [SimpleVisor](https://github.com/ionescu007/SimpleVisor) (UEFI-launched VMMs), [cloud-hypervisor](https://github.com/cloud-hypervisor/cloud-hypervisor) (minimal ACPI for Linux guests), Linux `arch/x86/kernel/jailhouse.c`. Read them for technique; don't copy code without checking its license and crediting it.