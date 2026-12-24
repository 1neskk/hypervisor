# AGENTS.md

This file guides AI coding agents that work in this repository.

## What this is

A bare-metal Intel VT-x type-1 hypervisor in C23 and NASM. The end goal is a VMM that holds Windows and Arch Linux on one PC and runs one at a time. It switches every core between them on a hotkey and lends the NVIDIA dGPU from Windows to Linux. [`docs/architecture.md`](docs/architecture.md) is the design. Read the sections your task touches before you change code.

**Current stage: M5, second guest and world switch, is written, and its exit test has to run on the target next.** In QEMU, 1,201 switches run with 4, 16 and 20 processors with no crash and no time jump. Every one of them stays under 1 ms with 4 processors. With 16 the average does, but single switches took up to 19 ms. On the target, Windows and Arch as guest 0 each switched to Linux and back once, and the switches back took 41.5 µs and 37.6 µs. M4, protect the VMM, is done. Its exit test passes in QEMU, and Arch and Windows boot under it on the target. M3, boot-time takeover with one guest, is done, and its exit test passes on the target: Arch boots through GRUB under the VMM with all 20 CPUs, and Windows boots under it and runs a game. M2, discovery and per-CPU state, is done, and its exit test passes in QEMU and on the target machine. M1, kernel foundations, is done and has run on the target machine. The EDK2 loader in `loader/HvBootPkg` builds `hvboot.efi`, which boots `kernel.elf`. The kernel programs the COM1 UART, attaches the RAM log ring and validates `boot_info`. It loads the boot CPU's per-CPU area, which holds that CPU's own GDT, TSS and IST stacks, and points GS base at it. It installs an IDT whose exception handlers report on serial and halt. It sets up the physical frame allocator over the VMM pool that the loader reserves. It builds the VMM's own four-level page tables, which map the HHDM window and the kernel image and nothing identity-mapped, and switches CR3 to them. It then brings up a first-fit kernel heap out of the pool. For M2 it follows the RSDP and XSDT to the MADT, FADT, MCFG and DMAR, parses them and prints what it keeps. It prepares a per-CPU area for every processor the MADT lists, then checks and reports the boot CPU's VMX capabilities. For M3, hvboot no longer calls `ExitBootServices()`. It enters the kernel on the boot CPU, then on each AP through MP Services, one CPU at a time. Each CPU loads its own per-CPU area, the IDT and the VMM's page tables and runs VMXON with its own VMXON region. It then fills a VMCS from the state hvboot's trampoline saved, checks it against the SDM's VM-entry rules, and VMLAUNCHes hvboot back as guest 0, under an identity EPT that leaves out the VMM's memory. The kernel never returns. The VMM handles CPUID, CR0 and CR4 writes, XSETBV, INIT, SIPI and triple faults. hvboot then checks that the firmware's memory map still reserves every block it handed over, and returns to the boot manager, which boots the next boot option as guest 0. For M4, the kernel puts every device behind VT-d DMA remapping before it launches guest 0, in one domain that leaves out the VMM's memory, and hides the DMAR. One card, the PCILeech log reader, has its own domain, which holds only the log ring, read-only. It logs the DMA that VT-d blocks. It logs and denies guest 0's accesses to VMM memory with #GP. For M5, it takes over the local APICs, the IOAPIC, the HPET and every MSI through VT-d interrupt remapping, and gives each guest a virtual xAPIC. It filters PCI config space and hides the log reader, which hvboot first detaches from the firmware's NVMe driver. Until guest 0 starts its second processor, the VMM logs every few seconds where guest 0 is. If hvboot finds an `hv.cfg`, it reserves RAM for guest 1 and loads a Linux kernel and initramfs. The VMM boots that Linux on the first switch, with ACPI tables it builds. `tools/hvctl.c` asks for a switch from either guest, and all processors change guests together. Guest 1 owns no devices yet, which is M6. The milestone list and each milestone's exit test are under Roadmap in the architecture doc.

The design targets one machine, an i7-12700K with 8 P-cores, 4 E-cores, 20 threads and a UHD 770 iGPU, on an ASUS TUF B760M-PLUS WIFI II board, with an NVIDIA dGPU, one NVMe drive for Windows, one for Arch, and two monitors.

## How to work here

- Implement features end to end and leave the result uncommitted in the working tree. The owner reviews the diff before anything is committed. Work in milestone order, and keep the build passing whenever you hand work back.
- Don't commit, amend, rebase or push unless the owner asks you to in the current session. A request to commit covers that commit only, not later work.
- The owner reads the code to learn the hardware. Comment non-obvious hardware behavior briefly and cite the spec, as Code conventions describes.
- Stop and ask before you:
  - break an invariant listed below
  - change `boot_info` in a way the loader can't follow in the same change
  - add a dependency or vendored code, which must be Apache-2.0 compatible
- Never claim a result you didn't observe. If you couldn't boot it, say so.

## Layout

```
src/                  VMM, today the kernel that becomes it, in freestanding C23 and NASM
  main.c              kmain: loader entry on every CPU; the first call inits the UART, runs .init_array constructors and kernel_init, then each CPU runs VMXON and launches guest 0, and never returns
  kernel.c, kernel.h  kernel_init: boot_info checks, then each subsystem's init in order; GDT and TSS descriptor types, write_tss
  panic.c, panic.h    panic() and halt_forever()
  boot_info.h         ABI between the loader and the kernel, versioned, and the ELF note that names the log reader
  hypercall_abi.h     ABI between the VMM and tools/hvctl.c
  status.h            kstatus_t error codes
  serial.h            polled 16550 UART on COM1: register names, uart_init, putc, puts, puthex, putdec, kv
  mem.c, mem.h        memcpy, memmove, memset, memcmp, which the compiler emits calls to
  console.c, console.h  recursive spinlock that keeps serial output from several CPUs apart
  X64/*.asm           NASM: GDT/TSS loading, EFER check
  arch/idt.c, idt.h   exception vectors, IDT gate encoding and table policy (host-tested)
  arch/exception.*    LIDT, exception frame, decoded serial report; exception_entry.asm has the stubs
  arch/percpu.*       per-CPU areas with the GDT, TSS, IST stacks (IST1 #DF, IST2 NMI, IST3 #MC) and VM-exit host stack; this_cpu() through GS base
  arch/io.h           IN and OUT
  arch/ioapic.*       IOAPIC registers
  arch/pic.h          8259 ports and commands
  arch/clock.*        the rates of the TSC and the APIC timer, measured against the PM timer
  arch/cpuid.h        CPUID wrapper and the leaves and feature bits the VMM reads
  arch/msr.h          RDMSR/WRMSR wrappers and MSR indices; wrmsr_checked.asm has the WRMSR that reports #GP to its caller
  arch/apic.*         the physical local APIC, which the VMM runs in x2APIC mode: register names, IPIs, timer, local sources
  arch/tsc.h          RDTSC
  arch/mmu.h          CR3 load and INVLPG
  arch/cr.h           CR0, CR4, RFLAGS, debug-register and XCR0 bits and accessors, XSAVE; xcr0_valid() (host-tested)
  arch/mtrr.*         MTRR reader and memory-type lookup over a caller's MSR reader (host-tested)
  arch/reset.*        platform reset through the FADT reset register or port 0xCF9
  log/hvlog.*         RAM log ring that every serial byte also goes to, kept across resets (host-tested)
  acpi/tables.*       RSDP, XSDT/RSDT and lookup by signature, through a caller's map function (host-tested)
  acpi/madt.*         MADT parser: usable processors, IOAPICs, local APIC address (host-tested)
  acpi/fadt.*         FADT parser: PM1 control, PM timer, reset register, SCI, flags, any revision (host-tested)
  acpi/mcfg.*         MCFG parser: ECAM windows (host-tested)
  acpi/dmar.*         DMAR parser: VT-d remapping units, reserved memory regions, device scopes (host-tested)
  acpi/acpi.*         acpi_init: walks the firmware's tables through the HHDM and prints the report; hides the DMAR and HPET
  acpi/build.*        guest 1's tables: FADT, MADT, MCFG, and the DSDT from guest1.asl, compiled to guest1.aml (host-tested)
  mm/page.h           page and large-page sizes
  mm/hhdm.*           phys_to_virt and virt_to_phys over the HHDM offset, the span it maps, hhdm_covers() (host-tested)
  mm/holes.*          the physical ranges guest 0 must not reach, for its EPT and its IOMMU domain (host-tested)
  mm/frame_alloc.*    first-fit bitmap frame allocator over one pool (host-tested)
  mm/pmm.*            the kernel's allocator over the boot_info VMM pool: zeroes frames, panics on bad frees
  mm/pagetable.*      four-level page tables in the paging, EPT or VT-d format: map, unmap, translate (host-tested)
  mm/heap.*           first-fit kernel heap over one region of the pool (host-tested)
  mm/device.*         maps device registers outside the HHDM window
  vmx/vmcs.h          VMCS field encodings, control bits, exit reasons, access rights, interruption info
  vmx/instr.h         one wrapper per VMX instruction, each checking VMfailInvalid and VMfailValid
  vmx/caps.*          VMX capability MSR decoder, the features the design needs, vmx_ctl_value() (host-tested)
  vmx/vmm.*           vmm_init: checks, capability report, VMCS controls, guest 0's EPT; vmm_cpu_on: VMXON; vmm_cpu_launch: both guests' VMCSs and VMLAUNCH
  vmx/ept.*           guest 0's identity EPT with MTRR memory types, minus the VMM's memory; trapping single pages; telling RAM from device registers (host-tested)
  vmx/vapic.*         the virtual APIC: register rules, IPI destinations, timer (host-tested)
  vmx/exit.*          VM-exit dispatch table and handlers; exit_entry.asm saves the guest's GPRs and VMRESUMEs
  vmx/emulate.*       what the CPUID and MOV to CR0 handlers do for the guest, and the exceptions they inject (host-tested)
  vmx/insn.*          decodes the instruction behind an access to an emulated register; finds return addresses (host-tested)
  vmx/startup.*       INIT, SIPI and NMI between vCPUs, posted through memory (host-tested)
  vmx/entry_check.*   VM-entry checker: names the first SDM entry check the current VMCS fails (host-tested)
  vtd/regs.h          VT-d register offsets and fields
  vtd/irte.h          interrupt remapping table entries and the remappable message format (host-tested)
  vtd/remap.*         VT-d capabilities, root, context and domain tables, fault records (host-tested)
  vtd/vtd.*           vtd_init: DMA remapping on in every unit, and the log reader's domain; vtd_remap_interrupts; vtd_report_faults: logs what VT-d blocked
  pci/config.*        ECAM access to config space
  pci/msi.*           shadows MSI and MSI-X registers and gives the hardware remapped messages (host-tested)
  pci/filter.*        which guest sees which function, through ECAM and CF8/CFC
  guest/vcpu.*        guest_t and vcpu_t: what a guest's processors share, and one virtual processor
  guest/switch.*      the world switch behind lib/barrier.h, its time limit and statistics
  guest/watch.*       logs where guest 0 is, or that its boot processor is stuck, until it starts its second one
  guest/state.*       the registers the VMCS doesn't hold, saved and loaded by the switch
  guest/interrupt.*   physical interrupts to virtual ones, IPIs, the virtual timer, what goes in at VM entry
  guest/irq.*         which guest and vector each remapped device interrupt stands for (host-tested)
  guest/ioapic.*      guest 0's IOAPIC (host-tested)
  guest/hpet.*        guest 0's HPET, whose messages are remapped
  guest/mmio.*        runs the instruction behind an access to an emulated page, and reads the running guest's RAM
  guest/trap.*        takes pages out of a guest's EPT while it runs
  guest/ports.*       I/O ports: CF8/CFC, the PM timer, the 8259s' command ports, the log's copy of guest 0's COM1 output, and everything for guest 1
  guest/hypercall.*   VMCALL, for hvctl
  guest/guest1.*      guest 1: its memory, first boot, stop and ports
  guest/guest1_policy.* the CPUID and MSRs that guest 1 sees (host-tested)
  guest/linux_boot.*  bzImage checks, memory layout, boot_params, e820 (host-tested)
  guest/uart.*        guest 1's send-only COM1, and the buffer that logs COM1 output line by line (host-tested)
  lib/barrier.h       the barrier that all processors meet at (host-tested)
  lib/spinlock.h, lib/muldiv.h  a spinlock, and 64-bit multiply and divide without overflow
  sanitizers/         in-kernel KASAN and UBSan runtime, asan preset only
tests/                host unit tests, built with the system compiler and libc under ASan and UBSan
tests/fixtures/       firmware tables dumped from the target, loaded with #embed
tests/stubs/          a serial.h that prints nothing, for modules that log
tools/hvlog_tail.py   reads the log ring from a second PC over PCIe DMA with PCILeech
tools/hvctl.c         runs in either guest and asks the VMM to switch, or for switch times
docs/architecture.md  the design
link.ld               higher-half link at 0xFFFFFFFF80000000
CMakeLists.txt        kernel build; the makefile wraps the presets
loader/HvBootPkg/     EDK2 package for hvboot.efi, the UEFI application HvBoot, built by `make loader`
```

Create these subsystem directories when their first file is added. Don't create empty directories ahead of time:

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

The build needs CMake 3.25 or later, NASM, Ninja, and GCC with GNU ld or Clang with LLD. Without Ninja, the makefile falls back to Unix Makefiles.

```sh
make                      # release preset, writes build/release/kernel.elf
make debug                # -O0 -g3
make asan                 # in-kernel KASAN and UBSan, reports over serial
make test                 # host unit tests (build/test, via ctest)
make loader               # EDK2 loader, writes build/loader/hvboot.efi
make clean                # deletes build/
make debug BUILD_ROOT=build/clang CMAKE_ARGS=-DCMAKE_C_COMPILER=clang
```

`make loader` builds against the EDK2 clone at `EDK2_DIR`, which defaults to `~/sources/edk2-workspace/edk2` and already has BaseTools built. `LOADER_TARGET` selects `DEBUG` or `RELEASE` and defaults to `DEBUG`. `LOADER_TOOLCHAIN` selects the EDK2 toolchain and defaults to `GCC`. The EDK2 workspace is in `build/loader/`, so the build never writes to the clone.

`CMAKE_ARGS` only applies when a build directory is first configured, so build Clang in its own `BUILD_ROOT`. `-DLOG_READER=bb:dd.f` names the PCI card that may read the log ring over DMA. It defaults to `07:00.0`, the target's PCILeech card, and an empty value means none. `build/compile_commands.json` links to the most recently configured preset.

A change is done when all of these hold:

1. `make release debug asan` succeeds with GCC and no warnings. `-Werror` is on, and the linker must be silent too.
2. If you changed build flags or compiler-sensitive code, the same three presets also succeed with Clang.
3. `make test` passes.
4. `objdump -d build/release/kernel.elf | grep -cE '%[xyz]mm|%st'` prints `0`, which shows the VMM has no FPU or SIMD instructions.
5. If you changed a boot or runtime path, you booted it in QEMU and read the serial log. If you couldn't boot, for example because your environment has no loader or OVMF, say so in your summary.

Running in QEMU:

- The README command copies `build/loader/hvboot.efi` to `esp/EFI/BOOT/BOOTX64.efi` and the kernel to `esp/kernel.elf`, serves `esp/` as a FAT drive, and boots it with OVMF under KVM. Add `-s -S` to wait for gdb on port 1234. The owner's gitignored `qemu/run*.sh` scripts pass `-s -S`, so don't run them unattended.
- To boot unattended, stage the ESP and a copy of `OVMF_VARS` in a scratch directory. Swap `-serial stdio` for `-serial file:serial.log -display none -monitor none`, add `-d int,cpu_reset -D qemu.log`, and run QEMU under `timeout` with stdin from `/dev/null`. After `[kernel] SUCCESS` hvboot runs as guest 0 and returns to the boot manager, which boots the next boot option or waits in its menu, so exit status 124 from `timeout` is the normal ending. QEMU logs two "CPU Reset" lines per CPU at power-on, and they are not triple faults. Arch's OVMF is at `/usr/share/edk2/x64/OVMF_CODE.4m.fd` and `OVMF_VARS.4m.fd`.
- QEMU's software CPU, TCG, has no VMX. Anything from VMXON onward needs `-accel kvm -cpu host` on a host with nested virtualization. Nested virtualization is on when `/sys/module/kvm_intel/parameters/nested` reads `Y`.
- The development machine is the target. When its Arch runs under the VMM, it has no VMX and no `/dev/kvm`, so none of these boots work. `cpuid -1 -l 0x40000000` then prints `ElfKernelVMM`. Say so in your summary, and boot Arch without hvboot to test in QEMU.
- For ACPI and SMP work, `-smp 20` matches the target's thread count. Every boot needs `-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on`, because the kernel refuses to start without a DMAR table. The VMM hides that table, so Linux runs in xAPIC mode.
- When VM entry fails with invalid guest state, Bochs reports which check failed.

## Code conventions

Match the existing code:

- **Language:** freestanding C23. Use only the freestanding headers `stdint.h`, `stddef.h`, `stdbool.h`, `stdarg.h`, `stdalign.h` and `limits.h`. There is no libc.
- **Style:** 4-space indent and braces on the same line. Functions and variables are `snake_case`, typedefs end in `_t`, and macros and constants are `UPPER_CASE`. Headers use `#ifndef NAME_H` guards. Write `T *p` in new code.
- **Comments:** comment only code that is somewhat complex, and keep every comment to 3 lines at most. Aim for up to two lines of text, plus one for the spec reference if there is one. This covers C, headers, NASM, the loader, tests, scripts and build files.
  - Say what the code can't: a hardware rule, a reason, a unit, or a contract the caller must keep. Don't restate a name, a type or the next line.
  - Put longer explanations in `docs/architecture.md`, and name the section in the comment.
  - Don't get around the limit by splitting one explanation into several comments in a row.
  - In the loader, write `//` lines above a function, not an EDK2 `/** ... **/` block.
- **Errors:** a function that can fail returns `kstatus_t`. Negative is an error, 0 is success, and positive is a warning.
  - Test results with `kstatus_failed()` or `kstatus_succeeded()`, and propagate failures.
  - Add new codes to `KSTATUS_LIST` with the next negative value.
  - The enum is `[[nodiscard]]`, so a discarded status fails the build.
- **Firmware data is untrusted input.** Before you read an ACPI table or another firmware structure, check its length against what is mapped, and its checksum where the format has one. Fail with `KSTATUS_MALFORMED` or `KSTATUS_BAD_CHECKSUM`, and report on serial which structure was bad.
- **Hardware structures:** use packed structs with `_Static_assert` on size and key offsets, as `kernel.c` does for the TSS and `src/acpi/` does for ACPI tables.
  - Name every architectural constant once in a header: MSR indices, VMCS field encodings, CR and EFER bits, exit reasons. Logic uses no bare magic numbers.
  - Cite the source beside each definition by volume and section title, for example `// SDM Vol. 3C, "Guest Register State"` or `// ACPI 6.5, "Processor Local APIC Structure"`. Section numbers shift between revisions, so cite titles.
  - Firmware tables pack structures back to back, so fields are often misaligned. Read them through packed structs, never through a cast to an aligned type. UBSan in `make test` catches the cast.
- **Addresses:** physical addresses are `uint64_t` named `*_phys`, and virtual addresses are pointers.
  - Convert through one helper pair over the HHDM offset, never with inline `+ hhdm_offset`.
  - Existing code converts inline. Switch it to the helpers when you touch it.
  - Check a physical address that firmware hands over with `hhdm_covers()` before you read it through `phys_to_virt()`, so a bad pointer is an error instead of a page fault.
- **Inline asm:** mark it `volatile` when it has side effects, with explicit `"memory"` and `"cc"` clobbers.
  - Give each VMX instruction one wrapper, all in a single header, and have each wrapper return `kstatus_t`.
  - Each wrapper checks CF, which signals VMfailInvalid, and ZF, which signals VMfailValid. On ZF it reads the VM-instruction error field.
- **NASM:** `bits 64`, one routine per global symbol, the System V AMD64 ABI for anything callable from C, and comments on register use. End every `.asm` file with `section .note.GNU-stack noalloc noexec nowrite progbits`.
- **No floating point or SIMD in the VMM.** Exit handlers run on top of the guest's live FPU and SIMD state, and only the world switch saves and restores it. The build passes `-mgeneral-regs-only`, so keep it, and use `rep movsb` for bulk copies.
- **Interrupts:** keep them disabled in VMX root, and in the kernel until the IDT and its handlers exist. Never `sti` in root mode.
- **Concurrency:** hvboot enters the kernel on one CPU at a time, on one shared stack, so init code takes no locks. VM-exit handlers run on every CPU at once, each on the host stack in its own per-CPU area. They share state that is read-only after init, such as the VMX capabilities. A guest's EPT changes only in `trap_pages()`, which waits until every CPU has dropped the old mapping. The VT-d invalidation queue, PCI config space, the IOAPIC, the HPET, the interrupt routes and each guest's COM1 output have a spinlock. Serial output goes through the console lock in `src/console.c`. Only the boot CPU reads the VT-d fault records. One CPU writes another's vCPU only through `posted` and `events`, which are atomic. The world switch in `src/guest/switch.c` holds every CPU between two barriers, so only code between them may change what belongs to a whole guest, such as its TSC offset. Anything else that two CPUs write needs a lock.
- **Per-CPU state:** keep it in `percpu_t`, the per-CPU area in `src/arch/percpu.h`, never in globals. `this_cpu()` reaches the running CPU's area through GS base. Each CPU's GDT, TSS and IST stacks are already in its area.
- **Memory:** don't allocate dynamically before the frame allocator exists. After that, allocate from the VMM heap in loader-reserved memory.
- **Logging:** log to serial only, with a `[subsystem]` prefix. Print addresses and register values in hex with `puthex` or `kv`, and counts and indices in decimal with `putdec`. Log nothing on the VM-exit fast path unless a debug flag enables it.

## Architecture invariants

Changing any of these needs the owner's agreement and an update to `docs/architecture.md` in the same change:

1. Windows is guest 0. It boots through the real firmware after hvboot virtualizes every core in place.
2. Linux is guest 1. The VMM boots it directly with VMM-built ACPI tables and an e820 map.
3. vCPU n of every guest runs only on hardware thread n. A switch is a gang switch of all 20 threads behind a barrier, and there is no scheduler.
4. Each guest's EPT maps its own RAM with guest-physical addresses equal to host-physical addresses. The only exception is guest 1's first 1 MiB.
5. Every PCI function has exactly one owner: the VMM, guest 0 or guest 1. Only the dGPU moves, and only through the handoff.
6. VMM memory is never mapped into any guest's EPT or any IOMMU domain. The only exception is the log ring, which the log reader's own IOMMU domain maps read-only.
7. The VMM emulates no device on a data path. It handles config space, interrupts, time and power, plus the few emulated devices the design names.
8. `boot_info` is the ABI between the loader and the VMM. Any layout change bumps `BOOT_INFO_VERSION`, updates both sides in one commit, and keeps the `_Static_assert`s.

## Tests

- Keep hardware-independent logic in files that include no asm and touch no hardware, so `tests/` can compile them directly. Examples: memory-map and ACPI parsers, the frame allocator, page-table and EPT builders, bitmap helpers.
- When such code has to follow physical addresses or read MSRs, take the access as a callback. Examples are `acpi_map_fn` in `acpi/tables.h`, `pt_virt_fn` in `mm/pagetable.h`, and the MSR reader that `vmx_caps_read()` takes. The kernel passes the real one. A test passes a fake that serves buffers and fails any access outside them.
- Build test fixtures from real hardware where you can. The target's APIC IDs are in `/proc/cpuinfo` on its Arch install. Its ACPI tables are in `/sys/firmware/acpi/tables/`, which only root can read. Copy a dumped table into `tests/fixtures/` byte for byte. The test loads it with C23 `#embed`, as `test_acpi_madt.c` does.
- Each such module gets `tests/test_<module>.c`, registered in `tests/CMakeLists.txt` with `add_host_test`. Use `CHECK` and `CHECK_EQ` from `tests/test.h`, and end `main` with `return test_result();`.
- Kernel code whose names clash with libc compiles under renamed symbols, as `mem.c` does in `tests/CMakeLists.txt`.
- A fix to host-testable code comes with a test that failed before the fix.

## Commits

Commit only when the owner asks, as How to work here says. These rules apply when you do, and when you suggest a commit message:

- Subjects follow the existing conventional style: `feat:`, `fix:`, `refactor:`, `build:`, `docs:`, `test:`. Write them in lowercase and the imperative, with no trailing period and at most 72 characters.
- Make one logical change per commit. Keep file moves and renames out of behavior changes.
- Tick the matching README TODO item in the change that completes it.

## References

- Intel SDM, mainly Vol. 3C: VMCS, VM entries and exits, EPT, APIC virtualization.
- Intel Virtualization Technology for Directed I/O, Architecture Specification.
- [ACPI 6.5](https://uefi.org/specs/ACPI/6.5/), the PCI Express Base Specification for hot-plug, ACS and resets, and UEFI 2.10 for MP Services and memory types. The EDK2 clone that `make loader` uses has the ACPI, DMAR and MCFG layouts as C structs in `MdePkg/Include/IndustryStandard/`, in `Acpi65.h`, `DmaRemappingReportingTable.h` and `MemoryMappedConfigurationSpaceAccessTable.h`. Use them to check field offsets.
- Linux x86 boot protocol: `Documentation/arch/x86/boot.rst`.
- [OSDev wiki](https://wiki.osdev.org/).
- Reference code: [MiniVisorPkg](https://github.com/tandasat/MiniVisorPkg) and [SimpleVisor](https://github.com/ionescu007/SimpleVisor), two UEFI-launched VMMs; [cloud-hypervisor](https://github.com/cloud-hypervisor/cloud-hypervisor), for its minimal ACPI for Linux guests; and Linux's `arch/x86/kernel/jailhouse.c`. Read them for technique. Don't copy code without checking its license and crediting it.
