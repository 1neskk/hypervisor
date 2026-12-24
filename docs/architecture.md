# Dual-OS hypervisor architecture

This is the design the code follows. A change to a decision here goes in the same commit as the code that needs it.

## Summary

A thin VT-x hypervisor boots Windows through the real UEFI firmware, boots Arch Linux directly, and switches all 20 hardware threads between them at once. Only the focused OS runs. The VMM freezes the other OS and hides the frozen time from its clock, so it resumes as if no time passed.

The target machine is an i7-12700K with 8 P-cores, 4 E-cores, 20 threads and a UHD 770 iGPU, on an ASUS TUF B760M-PLUS WIFI II board. It has an NVIDIA dGPU, one NVMe drive for Windows, one for Arch, and two monitors.

The design follows five decisions:

- **Windows is guest 0 and keeps the real firmware.** The loader virtualizes every core in place, then chain-loads Windows Boot Manager. Windows sees the real firmware, the real ACPI tables minus DMAR and HPET, and its own devices.
- **Linux is guest 1 on a synthetic platform.** The VMM loads the kernel itself and hands it a minimal ACPI table set and a memory map that covers only Linux's share.
- **Every device has one owner.** The VMM passes devices through under VT-d, and each guest's PCI view hides the other guest's devices. The VMM emulates nothing on any data path.
- **A switch is a world switch on every core at once.** vCPU n of each guest always runs on hardware thread n. A switch swaps state on all 20 threads behind a barrier. The target is under 1 ms.
- **The dGPU is the only device that moves.** Windows owns it by default. Linux borrows it for CUDA through a remove, reset and rescan handoff that takes seconds and needs the GPU idle.

Monitor 1 connects to the dGPU and shows Windows. Monitor 2 connects to the motherboard output, which the iGPU drives, and shows Linux. The frozen OS's monitor keeps showing its last frame.

## Repository plan

| Path | Contents |
| --- | --- |
| `src/` | The VMM, which today is the kernel that will become it, in C23 and NASM, linked in the higher half |
| `loader/` | `HvBootPkg`, the EDK2 package for `hvboot.efi`, the UEFI application `HvBoot`. `make loader` builds it against an EDK2 clone into `build/loader/hvboot.efi`. It is meant to share `src/boot_info.h`. For now its `Include/BootInfo.h` copies that header field for field, with EDK2 names |
| `tests/` | Host-side unit tests for hardware-independent code, run with `make test` |
| `tools/` | Host-side helpers. `hvlog_tail.py` reads the log ring over PCIe DMA. `hvctl.c` is the command that runs in either guest and asks for a switch |
| `docs/` | This document |

## Goals and non-goals

The goal is to replace dual-booting on this machine while the focused OS keeps within 3% of bare-metal performance.

Goals:

- Both OSes stay installed natively on their own NVMe drive and still boot on bare metal. The VMM is one more boot option, so either OS can still boot without it.
- A focus switch takes under 1 ms from the hotkey, and the frozen OS resumes with no visible jump in time.
- The focused OS gets all 20 threads, its RAM share and direct access to its devices. The target is within 3% of bare-metal performance in games and CUDA.
- The dGPU runs CUDA on Linux and games on Windows, with no reboot between them.

Non-goals for v1:

- Running both OSes at once. A later option lets the background OS run in short slices, as CPU virtualization describes.
- Kernel-level anti-cheat, and Windows VBS, Memory Integrity or Credential Guard. All of them need nested VT-x.
- Whole-machine sleep or hibernation. The VMM supports only shutdown and reboot.
- A third guest, other machines, or AMD-V.
- Snapshots, migration or memory overcommit. RAM is split statically.
- Defense against a hostile guest beyond basic isolation. Both OSes belong to the same user.

## System overview

```mermaid
flowchart TB
    g0["Guest 0, Windows 11<br/>Boots through the real UEFI firmware<br/>Platform owner: ACPI, TPM, power<br/>Monitor 1 through the NVIDIA dGPU"]
    g1["Guest 1, Arch Linux<br/>Direct kernel boot, synthetic ACPI<br/>Desktop on the iGPU, monitor 2<br/>Borrows the dGPU for CUDA"]
    v["VMM in VMX root<br/>World switch, EPT and VPID, VT-d DMA and interrupt remapping<br/>PCI config filter, APIC and time virtualization<br/>Synthetic ACPI, hypercall API, dGPU handoff"]
    hw0["Hardware Windows owns<br/>NVIDIA dGPU, by default<br/>NVMe drive with Windows<br/>PCH USB controller<br/>Wi-Fi, HD Audio<br/>TPM, SMBus, EC, PMC"]
    hwv["Hardware the VMM owns or virtualizes<br/>20 threads, gang-switched<br/>RAM, split statically<br/>Local APICs, IOAPIC<br/>TSC, HPET, PM timer<br/>VT-d units, debug port"]
    hw1["Hardware Linux owns<br/>UHD 770 iGPU<br/>NVMe drive with Arch<br/>Add-in USB card<br/>Ethernet<br/>dGPU while on loan"]
    g0 -.->|direct device access| hw0
    g0 -->|VM exits, hypercalls| v
    g1 -->|VM exits, hypercalls| v
    g1 -.->|direct device access| hw1
    v --> hwv
```

Each guest reaches its own devices directly. The VMM handles only exits, hypercalls and the dGPU handoff. The dGPU is the one device that moves between the Windows and Linux columns, and dGPU handoff describes how.

## Boot and bring-up

The loader virtualizes the running firmware on every core, then lets the firmware boot Windows the normal way. Linux starts later, on the first switch, from images the loader already placed in Linux's RAM.

The split follows from the firmware. Windows cannot boot without UEFI boot services, and the real firmware runs only once. Linux boots from its 64-bit entry point with a minimal ACPI table set, so Linux gets the synthetic platform.

1. The firmware boots `hvboot.efi` from the EFI system partition as the default entry. Windows Boot Manager and GRUB stay in the menu as fallbacks.
2. hvboot reads `hv.cfg`: the RAM split and the Linux kernel, initramfs and command line. M6 adds which device belongs to whom.
3. hvboot allocates the VMM's memory and all of Linux's RAM as `EfiReservedMemoryType`, so neither the firmware nor Windows ever uses it. Part of Linux's RAM must sit below 4 GiB.
4. hvboot loads `kernel.elf`, linked in the higher half, into that memory. It puts `vmlinuz` and the initramfs into reserved blocks of their own, so that Linux can boot again from untouched copies. Those blocks sit above 4 GiB if there is room. It then builds the VMM's page tables and `boot_info`. Last, it has the firmware's drivers let go of the PCI function that the VMM keeps, as PCI configuration space explains.
5. hvboot calls the VMM on the boot CPU through a trampoline that saves the caller's control registers, descriptor tables, selectors and segment bases, then switches to the VMM's CR3 and stack. The VMM runs VMXON and copies the saved state into a guest VMCS.
6. The VMM's VMLAUNCH resumes hvboot at the trampoline's resume label. From here on, hvboot and the firmware run as guest 0.
7. hvboot runs the same entry on every other core with `EFI_MP_SERVICES_PROTOCOL.StartupAllAPs`. Each core returns to the firmware's idle loop, now in VMX non-root mode.
8. hvboot returns `EFI_NOT_STARTED` to the boot manager, which then starts the next boot option, as UEFI 2.10 "Boot Manager Programming" says it does after a failed one. With hvboot first in BootOrder, the next option is Windows Boot Manager, or GRUB while M3 to M5 test with Arch. The OS calls ExitBootServices and starts its cores with INIT-SIPI-SIPI, which the VMM emulates.
9. On the first switch to guest 1, the VMM copies the kernel and initramfs into Linux's RAM and enters Linux's 64-bit entry point on vCPU 0. It first builds, in Linux's private first 1 MiB, the identity page table and GDT that the boot protocol requires.
10. Linux receives a filled `boot_params`: the e820 map, the command line, the initramfs location, and `acpi_rsdp_addr` pointing at the synthetic tables. Its other vCPUs wait for SIPI until Linux starts them.

`boot_info` v2, from M1, carries the VMM pool. The pool is the one contiguous block that hvboot reserves for the VMM, and the frame allocator manages it. Version 3 adds the debug log ring, which Debugging and testing describes. Version 4 keeps the layout and changes the entry contract. hvboot no longer calls `ExitBootServices()`. It calls the kernel on the boot CPU, then on each AP through MP Services, one CPU at a time on one shared stack. Version 5 keeps the layout again and changes the contract again. The kernel never returns. Its second argument is the physical address of `boot_caller_state_t`, the state the trampoline saved, and the kernel resumes the caller from it as guest 0. Once hvboot runs as guest 0 it stops writing the log ring, which guest 0's EPT leaves out with the rest of the VMM's memory. Version 6 adds the APIC-access page, which Interrupts describes, and `boot_guest1_t`: Linux's RAM below and above 4 GiB, and where hvboot put the kernel, the initramfs and the command line. All sizes in it are 0 when there is no guest 1. hvboot allocates every block it hands over as `EfiReservedMemoryType`: the kernel, the page tables, `boot_info`, the stack, the pool, the ring, the APIC-access page, and guest 1's RAM and images. `boot_info`'s memory map names each block by address, so `boot_info` is the only record of what each block is. UEFI reserves the OS-defined memory types, 0x80000000 and up, for loaders, but hvboot can't use them. In `ExitBootServices()`, EDK2's DXE core indexes a per-type table with each map entry's type, behind a `Type < EfiMaxMemoryType` check. Firmware built for the Microsoft ABI makes that a signed comparison, so these types pass as negative numbers and the read page-faults. The target board's firmware does this. So does an OVMF built with EDK2's `CLANGPDB` toolchain, which reproduces the fault in QEMU.

Other projects have done steps 5 to 7 before. [MiniVisor](https://github.com/tandasat/MiniVisorPkg) and [SimpleVisor](https://github.com/ionescu007/SimpleVisor) both run as UEFI code and virtualize every processor before the OS boots. Read their per-core launch and INIT/SIPI handling before writing this one.

### The `hv.cfg` file

`\hv.cfg` sits next to `\kernel.elf` on the volume that hvboot started from. Each line is `key = value`, and a line that starts with `#` is a comment.

| Key | Value |
| --- | --- |
| `linux.ram_low` | Linux's RAM below 4 GiB, such as `512M`. Required. The first 1 MiB of it stands behind Linux's addresses below 1 MiB |
| `linux.ram_high` | Linux's RAM above 4 GiB, or below if there is no room. Optional |
| `linux.kernel` | Path of the bzImage on the same volume. Required |
| `linux.initramfs` | Path of the initramfs. Optional |
| `linux.cmdline` | The kernel command line |

Sizes are decimal with an optional `K`, `M` or `G`. Each RAM range is one contiguous block. Without the file there is no guest 1. If the file has a line that hvboot doesn't know, or asks for memory or files that aren't there, hvboot logs the reason and also goes on without guest 1, because a mistake in the file must not stop Windows from booting. If the kernel can't use what hvboot loaded, for example because the image isn't a bzImage with a 64-bit entry point, it logs that and does the same. `hvctl info` says whether there is a guest 1.

Keep `linux.ram_low` small. The target has about 1.7 GiB of RAM below 4 GiB, and the firmware and the VMM use part of it. Guest 0's boot loader needs the rest: GRUB takes all of its memory there. So after hvboot has reserved everything, it logs the largest free block below 4 GiB, and goes on without guest 1 if that is under 256 MiB. On 2026-12-24, before that check, `1G` stopped Arch on the target in GRUB with `out of memory`. The firmware then also chose where the images went, and it prefers memory below 4 GiB. In QEMU, GRUB with Arch's 220 MiB of initramfs and microcode booted with 114 MiB free there and failed with 50 MiB.

### Kernel entry contract

`src/boot_info.h` and the loader's `Include/BootInfo.h` hold the layouts. This is what the two sides agree on besides them:

- **Signature:** `kmain(boot_info, caller_phys)` in the System V AMD64 ABI. RDI holds the HHDM virtual address of `boot_info`. RSI holds the physical address of a `boot_caller_state_t`, which the firmware's identity map also maps.
- **Calls:** hvboot calls the entry on the boot CPU first, then on each AP through `EFI_MP_SERVICES_PROTOCOL.StartupAllAPs()`, with the same `boot_info`. Calls never overlap.
- **Return:** the kernel never returns. It puts the CPU in VMX root operation and resumes the caller as guest 0. VM entry loads the caller state, and the guest starts at `resume_rip` with RSP = `resume_rsp`, in `EnterKernel()`, which pops what it pushed and returns to hvboot. A kernel that fails halts that CPU instead.
- **Boot services** are still running. Nothing calls `ExitBootServices()` until the OS that the firmware boots next does, as guest 0.
- **CPU state:** interrupts are disabled, and the firmware's GDT and IDT are loaded. Every call runs on the same kernel stack, from its top, with RSP + 8 16-byte aligned.
- **The local APIC** is enabled and in xAPIC mode on every CPU. The kernel refuses to start otherwise, because guest 0's APIC only has that mode.
- **CR3** points at the loader's page tables. They map `[0, MaxPhys)` both to itself and at `hhdm_offset`, and the kernel's PT_LOAD segments at their `p_vaddr`.
- **Addresses** stored in `boot_info` are physical.
- **The memory map** is the firmware's, taken before the first call. The firmware and hvboot still use what it lists as usable and bootloader-reclaimable.
- **Handed-over blocks** are the kernel, its page tables, `boot_info` and its memory map, the stack, the VMM pool, the log ring, the APIC-access page, and guest 1's RAM and images. All are `EfiReservedMemoryType` in the firmware's own map, and guest 0's EPT leaves them out.
- **The VMM pool** is the only memory the kernel allocates from.
- **The log ring** is already initialized, and the kernel keeps appending to it. Its address is 0 if the loader couldn't reserve one.
- **The kernel image** is ET_EXEC for EM_X86_64, linked at or above 0xFFFFFFFF80000000 (`-mcmodel=kernel`), with no relocations.
- **The kernel's one ELF note**, `boot_note_t`, names the PCI function that the VMM keeps. hvboot disconnects the firmware's drivers from it before the first call. A kernel without the note still boots, and hvboot prints a warning.

## CPU virtualization

Each guest has its own VMCS on every thread, 40 in total, and vCPU n always runs on hardware thread n. There is no scheduler. The only CPU decision the VMM makes is which guest the whole machine runs.

Pinning vCPU n to thread n lets both guests see the real topology, including which cores are P-cores and which are E-cores. The hybrid schedulers in Windows and Linux then work unmodified. A vCPU never migrates, so per-core facts such as CPUID leaf 0x1A stay true.

### World switch

`src/guest/switch.c` is the switch, and `src/guest/state.c` the state it saves.

1. One processor asks for a switch, today through an `hvctl` hypercall and later through an in-VMM hotkey. It sends an IPI to every processor that is in the guest. External-interrupt exiting forces an exit even when the guest has interrupts off. A processor that is already in the VMM sees the request before its next VM entry.
2. Each processor saves the registers of the outgoing guest that the VMCS doesn't hold. Then all processors meet at a first barrier. The last one to arrive stops the outgoing guest's TSC and, if guest 1 isn't running yet, loads Linux.
3. Each processor loads the same state of the other guest: the general registers, CR0's CD and NW bits, CR2, DR0 to DR3, DR6, XCR0, the XSAVE area, and the MSRs in the list below. It then makes the other guest's VMCS current and issues IBPB.
4. All processors meet at a second barrier. The last one to arrive sets the incoming guest's TSC offset so that its TSC goes on from where it stopped.
5. Each processor writes the new offset to its VMCS, arms the physical APIC timer for the incoming guest's own deadline, and enters.

CR0's CD and NW bits are in the list because VM entry and exit don't change them, although the VMCS has a CR0 field. Linux sets CD on each processor for a moment when it starts, and a switch can come in that moment. Without the save, the other guest would run uncached on that processor until the first one came back.

No guest code runs between the two barriers. One TSC value per guest is therefore enough, and no processor of a guest can see another's clock go back.

The MSRs are STAR, LSTAR, CSTAR, FMASK, KERNEL_GS_BASE, TSC_AUX, SPEC_CTRL, XSS, UMWAIT_CONTROL, PERF_GLOBAL_CTRL, RTIT_CTL, LBR_CTL, MISC_FEATURES_ENABLES and MEMORY_CTRL. Guest 1 can write some of them. The others are guest 0's and would still act on guest 1. Examples are its performance counters, and the #AC on split locks that Linux turns on. Each processor checks which of them it has, because P-cores and E-cores may differ. A P-core and an E-core of the target report the same XCR0 bits and XSAVE size, so one layout serves all. An MSR is written only if its value changes. Two hyperthreads share some of them, such as MEMORY_CTRL, so no processor loads a value before all have saved theirs. The first barrier keeps that order. The VMCS holds the rest of what both guests can write. Every other MSR is out of guest 1's reach, so it keeps guest 0's value.

`hvctl` makes the hypercalls, and `src/hypercall_abi.h` defines them. A guest passes a magic number in RCX. Without it, VMCALL raises #UD, as on a CPU without VMX. `hvctl switch` runs the other guest. From guest 0 it takes an optional time in seconds, after which guest 0 comes back even if guest 1 hangs. The VMX-preemption timer checks that limit, so it can be late by up to one period. `hvctl stats` prints how many switches ran and how long they took. The time runs from the request to the moment the last processor is ready to enter. A switch that boots Linux isn't counted, because copying the images takes far longer.

Guest 1 stops when Linux powers off, resets, triple-faults, or does something that the VMM would treat as fatal in guest 0. The VMM logs the reason and switches back to guest 0. The next switch boots Linux again from the untouched images.

All threads freeze and resume together on purpose. A partly frozen guest hits IPI and watchdog timeouts. Windows bugchecks with CLOCK_WATCHDOG_TIMEOUT when one processor stops responding. Each guest has its own VPID, so the TLB needs no flush.

The VMM itself never uses x87, SSE or AVX registers, because the build passes `-mgeneral-regs-only`. Exit handlers run on top of the guest's live FPU and SIMD state, and only the world switch saves and restores it.

### Exits the VMM handles

| Exit | Why it happens | Handling |
| --- | --- | --- |
| CPUID | Hide VMX, add hypervisor leaf 0x40000000, hide Thread Director from Linux | Pass through with masks |
| MSR access (bitmap) | Guest 0: the APIC base, the TSC, TSC_ADJUST, TSC_DEADLINE and the x2APIC range. Guest 1: every MSR except a short list | Virtualize the TSC and APIC ones. Guest 0 reaches every other MSR directly. Guest 1 gets #GP |
| I/O port (bitmap) | Guest 0: PCI ports CF8/CFC, the PM timer, COM1's data register and the 8259s' command ports. M8 adds PM1 control. Guest 1: every port | Filter or emulate. What guest 0 sends to COM1 and the 8259s goes on to the hardware, and the log ring gets a copy of the COM1 output |
| EPT violation | PCI config space, MSI-X tables, the IOAPIC, the HPET, and memory the guest may not touch | Emulate or deny |
| APIC access, APIC write, virtualized EOI | What the CPU can't finish in the virtual APIC: IPIs, the timer, and the EOI of a level-triggered interrupt | Emulate |
| INIT, SIPI | Core startup in both guests | Emulate reset and real-mode entry; needs unrestricted guest |
| Triple fault | A guest crashed | Guest 0's resets the machine. Guest 1's stops guest 1 |
| VMCALL | `hvctl` and the guest agents | Hypercall API |
| External interrupt | Device interrupts, the physical APIC timer, IPIs between processors | Route to the right guest |
| NMI, NMI window, interrupt window | NMIs, and interrupts from the 8259 | Inject when the guest can take them |
| XSETBV | Always exits | Validate, then execute |
| Preemption timer | Runs on the boot processor | Polls the VT-d units for blocked DMA, checks the switch's time limit, and logs where a starting guest 0 is |

HLT does not exit. An idle guest halts the real core, and its interrupts wake it as usual.

`src/vmx/exit.c` handles the exits. Any other exit is fatal for the guest that caused it. For guest 0 that halts the processor, and for guest 1 it stops guest 1.

- **CPUID** passes through with VMX and SMX hidden. OSXSAVE and OSPKE follow the guest's CR4. Leaf 0x40000000 returns the signature `ElfKernelVMM`, and the rest of 0x40000000 to 0x4FFFFFFF returns zeros. The hypervisor-present bit, CPUID.1:ECX[31], stays clear, so guest 0 looks like bare metal and no OS reads those leaves. Tools that check the bit first, such as `systemd-detect-virt`, therefore report no hypervisor. `cpuid -1 -l 0x40000000` asks for the leaf directly and shows the signature. hvboot reads leaf 0x40000000 to refuse to start twice. Guest 1 sees less, as `src/guest/guest1_policy.c` lists: no PMU, power management, machine checks, CET or Thread Director, and nothing else that it would share with guest 0 or that the switch doesn't save. Its hypervisor-present bit is set, because Linux then leaves the microcode alone.
- **MOV to CR0** exits only when it changes a bit VMX fixes, such as NE. The VMM emulates the write, including entering and leaving IA-32e mode when PG changes, and the guest reads its own value from the read shadow. `src/vmx/emulate.c` decides what the write does, including when it raises #GP, and `tests/test_vmx_emulate.c` tests it. Turning on 32-bit PAE paging this way is fatal, since the VMM does not load PDPTEs. **MOV to CR4** exits only for VMXE or a bit the CPU doesn't support, and gets #GP, as on a CPU without VMX.
- **XSETBV** is checked against the XCR0 rules and CPUID leaf 0xD, then executed. **INVD** runs as WBINVD. **GETSEC**, the VMX instructions and VMFUNC get #UD.
- **INIT and SIPI** never reach the hardware once the target processor is under the VMM. The sender's exit posts them in the target vCPU's `events` and kicks that processor. The target applies the INIT reset state, waits in the HLT activity state, and starts in real mode at the vector's page when the SIPI is there. So a SIPI that comes too soon after its INIT isn't lost, although Linux on Intel CPUs waits only about 20 µs between them (`smp_set_init_udelay()` in `arch/x86/kernel/smpboot.c`). `src/vmx/startup.c` holds the states, and `tests/test_vmx_startup.c` tests them.
  - A processor that isn't under the VMM yet gets the real IPI, because the firmware starts the APs for hvboot this way.
  - An INIT for guest 0's boot processor, and a guest 0 triple fault, reset the machine through the FADT reset register or port 0xCF9. The same events in guest 1 stop guest 1.
- **APIC accesses.** Interrupts describes the virtual APIC. When the CPU can't complete an access itself, the VMM reads the instruction through the guest's own page tables, does the access and skips the instruction. The same code, `src/guest/mmio.c`, serves every emulated register page. `src/vmx/insn.c` decodes MOV, MOVZX, MOVSX and MOVS, and the arithmetic, compare and test instructions that compilers make of `reg |= x` or `if (reg != x)`. It refuses LOCK, XCHG and anything else, and every instruction outside 64-bit mode.
- **EPT violations.** An access to an emulated page goes to that page's handler. Any other is a guest touching memory it may not: the VMM's blocks, the other guest's RAM, a VT-d unit's registers, or an address past the EPT's limit. The VMM logs the processor, the access, the guest-physical address, RIP and the instruction's bytes, and injects #GP. An instruction that the decoder doesn't know gets the same, so the log shows what to add. The violation is fatal if the access came from delivering an event, which the #GP would lose. An EPT misconfiguration is a bug in the EPT builder and is fatal too.
- **The VMX-preemption timer** runs on the boot processor only. Its exit polls the VT-d units for blocked DMA, as Devices and VT-d describes, and ends guest 1's turn if `hvctl switch` gave it a time limit. Until guest 0 starts its second processor, it also logs where guest 0 is, as Debugging and testing describes.
- **NMIs** exit, and the VMM uses virtual NMIs, so it knows when the guest can take one. Each NMI goes to guest 0, the platform owner. One that arrives while guest 1 runs waits until guest 0 runs again. IPIs with NMI delivery stay inside the guest that sent them.
- **An event that an exit interrupted** goes in again with the next VM entry.

### CPU state shared across threads

- **Thread Director, or HFI.** Its feedback table pointer is package-wide. Give it to Windows, whose scheduler uses it, and clear CPUID.06H:EAX bit 19 for Linux.
- **Package power and thermal MSRs.** These hold the RAPL limits, the performance-state requests and the package thermal interrupt. They are Windows's, and its settings stay in force while Linux runs. Linux sees no such feature in CPUID and gets #GP from the MSRs.
- **Microcode.** Keep it current through BIOS updates or load it in hvboot. In VMX non-root operation the CPU ignores writes to the microcode load MSR, 0x79, so no guest can load microcode, Arch's early initramfs microcode included (SDM Vol. 3C, "Changes to Instruction Behavior in VMX Non-Root Operation").

### Background guest, a v2 option

A fully frozen guest stops its downloads and servers. To keep the all-or-nothing rule, the VMM can run the background guest on every core for a short slice at a low duty cycle, timed by the preemption timer. Timers and networking keep running slowly, and the foreground loses the same share of CPU time.

## Memory

RAM is split statically, and each guest's guest-physical addresses equal host-physical addresses across its own share. That identity mapping keeps device DMA addresses correct with no translation. It also means the boot-time takeover needs no remapping, since the firmware already uses real addresses.

| Region | Owner | Where it comes from |
| --- | --- | --- |
| VMM image, heap, VMCSs, EPT and VT-d tables, APIC-access page | VMM | Reserved by hvboot; mapped in neither guest's EPT nor any IOMMU domain |
| Log ring | VMM | Reserved by hvboot; in neither guest's EPT. The log reader's IOMMU domain maps it read-only, and no other domain maps it |
| Linux RAM below 4 GiB | Linux | Reserved by hvboot; DMA32 buffers and boot structures need it |
| Linux RAM above 4 GiB | Linux | Reserved by hvboot; the bulk of Linux's share |
| Linux's kernel and initramfs as read from the disk | VMM | Reserved by hvboot; mapped in neither guest's EPT, so each boot of Linux starts from the same bytes |
| Everything else the firmware reports as usable | Windows | Left in the firmware's memory map |
| First 1 MiB of guest 1 | Linux, remapped | Both OSes put real-mode core-startup code there, so Linux's first 1 MiB maps to the first 1 MiB of its RAM below 4 GiB, which is then not at its own address |

EPT design:

- Four-level EPT, one per guest. Use 1 GiB pages where a range is uniform, and split down to 2 MiB and 4 KiB only at region edges and trapped pages.
- Memory types come from the firmware's MTRRs, read at boot: write-back for RAM, uncached for MMIO. With EPT on, the guest's PAT combines with the EPT type, so a guest's write-combining framebuffer still works.
- The VMM records guest writes to MTRRs and does not apply them. In M3 they still reach the hardware. With EPT on, the EPT memory type takes the MTRR type's place for guest accesses, so such a write changes only the VMM's own accesses.
- The VMM builds each guest's IOMMU domain from the same region list as its EPT, so the CPU's view and the devices' DMA view always match. For guest 0 that list is `phys_holes_t` in `src/mm/holes.h`: the blocks hvboot handed over and every VT-d unit's registers. The domain also leaves out the interrupt range at `0xFEE00000`, which VT-d entries must not map. Guest 0's EPT leaves out more than that list, because its CPUs may only reach the emulated registers through the VMM: the ECAM window, the IOAPIC, the HPET and each MSI-X table in use. Guest 1's EPT maps only its RAM, as write-back, and the APIC-access page. It has no devices yet, so it has no domain.
- There is no overcommit and no ballooning, and the accessed and dirty flags are off.

The split stays undecided until the RAM size is known. Risks and open questions tracks it.

## Platform virtualization

Windows is the platform owner. It runs the firmware's ACPI code and drives power, thermals and the TPM. Linux gets a synthetic platform that gives it no access to the real ACPI hardware.

### ACPI

- **Windows** sees the real tables, minus DMAR and HPET. Without DMAR, Windows never tries to drive the IOMMU. Devices it doesn't own are absent from PCI.
  - The VMM hides the DMAR by renaming it to `XMAR` in place and correcting its checksum, as Xen does. Removing its XSDT entry would move the other entries, and the firmware may still add to that list. The HPET becomes `XPET` the same way.
- **Linux** sees tables the VMM generates. The FADT has the HW_REDUCED_ACPI flag, so there are no PM1 registers and no SCI. The MADT lists all 20 local APICs, and the MCFG points at the filtered config window. There is no IOAPIC. `src/acpi/build.c` writes the tables into Linux's first 1 MiB each time Linux boots. The FADT's sleep registers and its reset register are ports that the VMM traps.
- Linux's DSDT, `src/acpi/guest1.asl`, holds one PCI root bridge and a serial port. The compiled table is in the repository, so the build doesn't need `iasl`. In M6 the bridge's `_CRS` gets windows that cover the BARs of Linux's devices and the dGPU. [cloud-hypervisor](https://github.com/cloud-hypervisor/cloud-hypervisor) generates the same minimal set, and its ACPI code is a good reference.
- Linux can also run as a Jailhouse guest with no ACPI at all, configured from a setup_data block in `arch/x86/kernel/jailhouse.c`. Read that code even if the design doesn't use it.

### PCI configuration space

Neither guest's EPT maps the ECAM window. Each access exits, and `src/pci/filter.c` decides by the function it names:

- **Owned function:** the access goes to the hardware, except that the guest sees and changes only its own copy of the MSI and MSI-X registers.
- **Hidden function:** reads return all ones, which means no device, and the VMM drops writes.
- **Shared bridge:** the dGPU's root port. From M7 on, the VMM shadows it per guest.

The CF8/CFC ports take the same path, and each guest has its own address register. An earlier version of this design mapped owned functions read-only, so that reads didn't exit. The guest would then read the VMM's MSI values instead of its own. OSes read config space mainly while they start and when a driver loads, so an exit for each read costs little.

Until M6, guest 0 owns every function except the log reader at `07:00.0` and the root port above it. The port is hidden too, because an OS that sees an empty port may turn it off or give its buses away. If the port were function 0 of a device with more functions, hiding it would hide those as well, so the VMM leaves such a port visible and prints a warning. Guest 1 owns nothing and reads all ones everywhere.

The firmware sees the log reader as an NVMe drive, and its driver is already using the card when hvboot starts. The launch then takes away the card's config space and its DMA, except for the ring, and the driver doesn't notice. In QEMU it went on retrying, and GRUB never got past its search for disks. On the target the card's blocked reads went on for 9 to 19 s in each M5 boot. So hvboot disconnects the firmware's drivers from the card in `DeviceDetach()`. It does that before it calls the kernel, because a driver may send the card a last command as it stops, and hangs if the VMM blocks the answer. After the launch the card reads as absent, so no driver starts on it again. hvboot takes the card's address from the note in `kernel.elf`, so that `LOG_READER` stays the only place that names it. On the target, the log of the first boot with this change has no blocked read.

### Interrupts

- **The physical local APICs** are the VMM's, in x2APIC mode. Each guest gets a virtual xAPIC through the CPU's APIC virtualization, so TPR accesses, EOIs and most register reads and writes don't exit. CPUID hides x2APIC mode. Without a DMAR both OSes pick xAPIC mode anyway, and with one mode there is one set of registers to test.
- **IPIs** exit on the ICR write. The VMM sets the vector's bit in the target vCPU's posted-interrupt descriptor and sends a notification IPI if that vCPU is in the guest, which then takes the interrupt without an exit. With 1:1 pinning, finding the target is a table lookup.
- **Device interrupts** go through VT-d interrupt remapping. Every MSI, MSI-X entry and IOAPIC pin has its own entry in one table of 4096 that all units share. The entry checks the requester ID and names a processor and a vector that the VMM picked. The interrupt exits, and the VMM looks up which guest and which guest vector it stands for and requests that vector in the guest's virtual APIC.
- **MSI and MSI-X.** The VMM keeps the guest's address and data and writes a message in the remappable format to the device. While a function has MSI-X enabled, the pages of its table are out of the guest's EPT, so the VMM sees each change. While it is disabled, the registers hold the guest's own values.
- **The frozen guest's interrupts.** The physical interrupt arrives while the other guest runs. The VMM requests it in the frozen guest's virtual APIC, and the guest takes it when it resumes.
- **The IOAPIC.** Guest 0 works on a copy of the redirection entries, which carry the ACPI SCI and a few legacy lines. When a level-triggered interrupt arrives, the VMM masks the pin until the guest's EOI, because the guest may be frozen for minutes. The EOI of such a vector exits, and no other does. Linux has no IOAPIC and uses only MSI and MSI-X.
- **What VT-d blocks.** The VMM turns on extended interrupt mode, so a unit blocks every interrupt in the compatibility format. A device can then send only the interrupts that its own entries name. Functions behind a PCIe-to-PCI bridge send with the bridge's requester ID, so the VMM doesn't check theirs.
- **Guest 0's local sources.** Its LINT0, LINT1, performance-monitoring, thermal and CMCI entries reach the physical APIC. Guest 1's do not.
- **The 8259s.** They stay guest 0's, and their output reaches the boot processor through LINT0. Their interrupts bypass the virtual APIC, so the VMM injects the vector itself, at an interrupt-window exit if the guest can't take it yet.
  - An exit acknowledges an interrupt even while the guest has interrupts off, which a bare CPU never does. That matters when the guest initializes an 8259. The first write, ICW1, unmasks every IRQ, and the vector base comes only with the next one, ICW2. An IRQ that waits in between gets a vector from the old base, which is 0 after a reset, and the guest would take that vector as an exception once it turns interrupts on.
  - So the VMM traps the two command ports. On ICW1 it takes back an interrupt that the guest hasn't seen yet, and keeps LINT0 masked until the guest can take interrupts. It logs each ICW1 in an `[interrupt]` line, with the IRQs that waited (IRR) and the guest's LINT0 entry.
- VMX root runs with interrupts disabled, and external interrupts arrive as VM exits.

### Time

- **TSC:** each guest sees the host TSC plus its own offset. The offset is set at each switch so that the guest's TSC goes on from where it stopped. The VMM never writes the physical TSC. A guest's write to its TSC or to TSC_ADJUST moves only that vCPU's offset. Both guests use the TSC as their clock, and Linux should get `tsc=reliable` on its command line, since it has no other clock to check the TSC against.
- **LAPIC timer:** the VMM emulates it, in TSC-deadline mode as well as in the one-shot and periodic modes. It arms the physical timer, in TSC-deadline mode, for whichever guest runs. A frozen guest's deadline is in that guest's own TSC, so it waits with the guest.
- **HPET:** the VMM hides its table from guest 0 and has none for guest 1. If guest 0 finds the HPET anyway, its registers work, and its messages go through interrupt remapping. The HPET doesn't stop while guest 0 is frozen.
- **ACPI PM timer:** the VMM traps Windows' port and emulates it from guest 0's TSC, so the two agree. Linux has no PM timer.
- **Wall clock:** after a resume it lags by the frozen time. chrony on Arch and Windows Time correct it, and `hvctl` can later ask for an immediate resync. Linux has no real-time clock yet, so its clock starts at 1970 until something sets it. In M6 it has a network for that.

### Power and reset

- **Windows shutdown, in M8:** the VMM traps the PM1 control write. On an S5 request it asks Linux to shut down, waits, then performs the real power-off.
- **Linux shutdown or reboot:** the VMM stops guest 1 only and switches to Windows. The next switch boots Linux again.
- **Resets.** The VMM traps guest 1's resets through 0xCF9, which its FADT names, and through the keyboard controller, when it writes 0xFE to port 0x64. Guest 0's still reach the hardware and reset the machine, Linux with it. M8 traps them for the shutdown flow.
- **Sleep and hibernation.** Neither works in v1, and until M8 the VMM doesn't stop Windows from trying. Turn off hibernation and Fast Startup in Windows, because Fast Startup hibernates the Windows kernel at shutdown.
- **SMM:** firmware SMIs still run while either guest is active, and the VMM can't see or stop them.

## Devices and VT-d

From M6 on, `hv.cfg` gives every PCI function exactly one owner, and VT-d enforces it. Each guest's devices are in an IOMMU domain that maps only that guest's RAM.

| Device | Owner | Notes |
| --- | --- | --- |
| NVIDIA dGPU, all its functions | Windows by default; Linux on loan | Moves as one unit; see dGPU handoff |
| CPU root port above the dGPU | VMM, shadowed to both | Only the VMM resets the link |
| NVMe drive with Windows | Windows | |
| NVMe drive with Arch | Linux | Kernel and initramfs are also copied to the EFI partition |
| UHD 770 iGPU | Linux | Drives monitor 2; the VMM maps its stolen memory and OpRegion, as described below |
| PCH USB controller | Windows in v1, VMM in v2 | In v2 it becomes the VMM's keyboard and mouse source |
| Add-in PCIe USB card | Linux | Gives each OS its own USB controller |
| Ethernet | Linux | Can be swapped with Wi-Fi |
| Wi-Fi | Windows | |
| PCH HD Audio | Windows | Linux uses a USB audio device on its own card |
| TPM, SMBus, SPI, eSPI, PMC, thermal | Windows | The platform owner; Windows 11 needs the TPM |
| VT-d remapping units | VMM | Hidden from both guests |
| PCILeech FPGA, the log reader, at `07:00.0` | VMM | The PCI filter hides it from both guests, with the root port above it. Its own domain lets it read the log ring, as described below. `hv.cfg` can give it to a guest later |
| Debug serial port or USB debug port | VMM | See Debugging and testing |

The iGPU needs three things to work under Linux:

1. The VMM identity-maps the iGPU's stolen memory, which the BDSM config register locates, in Linux's EPT, and lists it as reserved in Linux's e820.
2. The VMM maps the IGD OpRegion, which the ASLS register locates, the same way. i915 reads its video tables from there.
3. In the BIOS, the primary display is the dGPU and iGPU multi-monitor is on. The iGPU stays enabled, but the firmware boots Windows on the dGPU.

VT-d setup:

- Use legacy mode, with a root table, context tables and second-level page tables. Scalable mode adds nothing this design needs. Program every remapping unit, including the iGPU's dedicated one.
- M4 puts every function of every bus in domain 1, guest 0's, except the log reader. All units share one root table. Every bus shares one context table, except the log reader's bus, which has its own. The DMA tables never change after boot. The target's units don't look in the CPU's caches when they read the tables, so the VMM runs WBINVD once after it builds them, and CLFLUSH after each change to an interrupt remapping entry. M5 turned on queued invalidation, because interrupt remapping needs it. Once it is on, every invalidation has to go through the queue, which all processors share behind a lock.
- The VMM turns on each unit before it launches guest 0. The log shows the GSTS register each unit was found with. If firmware left DMA remapping, interrupt remapping or queued invalidation on, the VMM turns it off and prints a warning. Such firmware may also access the unit later, and the VMM denies that access. If the warning appears on the target, turn off the IOMMU's pre-boot protection in firmware setup.
- Domain 1 is Windows, domain 2 is the log reader, and domain 3 is Linux. The dGPU's context entry points at whichever domain owns it now.
- The log reader is the one device that may reach VMM memory, and only the log ring, and only to read it. So the second PC can follow the log while a guest runs, and a fault in the card or a wrong command on that PC can't write to the VMM. The CMake setting `LOG_READER` holds the card's PCI address, `07:00.0` by default. The kernel uses it, and hvboot reads it from `kernel.elf`. Check it after you add or move a card, because PCI bus numbers can change. If it names the wrong device, that device can read the log, and the card's reads are blocked and logged.
- Domain 2 holds only the ring. The PCI filter hides the card, so no guest programs it, and the VMM turns on the bus mastering of the card and of the port above it. Guest 0's EPT still maps the card's BARs, since the VMM doesn't read BARs. A guest that guesses their address can write to the card's registers, but the card can still only read the ring. The port also keeps decoding its address window, which guest 0 now sees as free, so an OS that places another device's BAR there would cause a conflict. The card itself stops decoding if the firmware's driver turns that off when it lets go, as the target's does. The VMM turns off neither.
- Interrupt remapping is on, and the VMM blocks compatibility-format interrupts, as Interrupts describes. The VMM turns it on first and then rewrites the IOAPIC, HPET and MSI entries that the firmware left enabled. An interrupt that one of them sends in between is lost.
- The VMM logs the device, address and reason of each blocked DMA. An unexpected fault is the first sign of a wrong ownership map. The boot processor polls the units from a VMX-preemption timer exit, whichever guest runs, and the fault interrupt stays masked. The timer fires after about 0.3 s, not counting the time that processor spends in a deep idle state. On the target an idle CPU 0 spends most of its time in C8 and C10, so a report can come seconds late. A target unit has one fault record, so of several faults between two polls it keeps the first, and the log says when others were lost. A repeat of the last source and reason is printed only when its count reaches a power of two, so a device that faults forever can't fill the log ring.

While a guest is frozen, its devices keep running. Its NVMe drive finishes queued commands, and its NIC fills its receive rings and then drops packets. Their interrupts queue in the guest's virtual APIC until the guest resumes.

Devices behind a bridge without ACS can DMA to each other without the IOMMU seeing it. Between two cooperating OSes that's acceptable, but check the IOMMU groups under Arch, in `/sys/kernel/iommu_groups`, to know where the boundaries are.

## Display and input

Each monitor belongs to one OS, so a focus switch moves only the CPUs and the keyboard and mouse. No display ever changes hands. The frozen OS's monitor keeps showing its last frame, because the display hardware keeps scanning out.

Wiring:

- Monitor 1: dGPU output, driven by Windows.
- Monitor 2: motherboard video output, iGPU, driven by Niri on Arch.
- BIOS: primary display set to PEG, the dGPU's slot, and iGPU multi-monitor enabled.
- While Linux borrows the dGPU, monitor 1 goes dark unless Niri extends onto it.

### Focus switch v1, with no input code in the VMM

- The keyboard and mouse go through a two-port USB switch. One port connects to the PCH USB controller, which Windows owns, and the other to the add-in card, which Linux owns.
- A global shortcut in each OS runs `hvctl switch`: a Niri keybind on Arch, and a small tray tool or AutoHotkey script on Windows.
- `hvctl` executes VMCALL from user mode. VMCALL always exits in a guest, and the VMM accepts its calls from ring 3 because they're harmless.
- The user presses the shortcut, then the switch button. The method is crude, but it tests the whole CPU path before any USB work.

### Focus switch v2, with input in the VMM

- The VMM takes one USB controller and runs a minimal xHCI and HID driver for one keyboard and one mouse, polled at the mouse's own rate.
- It watches for a reserved key chord and forwards everything else to the focused guest through an emulated virtio-input device.
- Linux has virtio-input built in. Windows uses the vioinput driver from virtio-win.
- The cost is an xHCI driver and one emulated virtio-pci device in the VMM.
- v2 needs one more USB controller than v1, because the VMM's controller can't also serve a guest. Count the controllers with `lspci | grep -i xhci`, and the free PCIe slots, first.

## dGPU handoff

Windows owns the dGPU. Linux borrows it with an explicit command, and no process on the lending side may be using it. A handoff takes seconds, because the VMM resets the GPU and the receiving driver starts it from scratch.

A handoff can't be instant, because the VMM can't read or rebuild the GPU's state: VRAM, firmware, command queues and GPU page tables. The VMM can't save and restore that state like registers. Keeping both OSes live on one card needs NVIDIA vGPU, which only runs on data-center GPUs under hypervisors that NVIDIA supports.

### Reset and restore

- At boot, before any driver uses the card, the VMM snapshots the config space of every dGPU function and of its root port.
- Each handoff resets the card with a secondary bus reset from the root port's Bridge Control register. The VMM then waits for the link and for config space to answer.
- A reset clears the BARs, the command register and the Resizable BAR sizes. The VMM restores all three from the snapshot before the new owner sees the device.

### Handoff v1, where guest agents remove and rescan

To lend the dGPU to Linux, run `hvctl gpu lend` on Windows:

1. The Windows agent checks that nothing is using the GPU, then removes every GPU function with `pnputil /remove-device`.
2. The agent makes a `GPU_RELEASE` hypercall. The VMM disables bus mastering, hides the functions from Windows, resets the card and restores its config.
3. The VMM points the dGPU's IOMMU context entry at Linux's domain and maps the BARs into Linux's EPT.
4. Focus moves to Linux, and the Linux agent writes 1 to `/sys/bus/pci/rescan`. The NVIDIA driver binds, and CUDA works.

To return it to Windows, run `hvctl gpu return` on Linux:

1. The Linux agent checks that no process holds `/dev/nvidia*` and stops nvidia-persistenced. It then writes 1 to each function's `remove` file in sysfs.
2. The agent makes the release hypercall. The VMM resets and restores the card, and moves it back to Windows' domain and view.
3. Focus moves to Windows, and its agent runs `pnputil /scan-devices`. The driver loads, and monitor 1 comes back.

While the GPU is on loan, the VMM refuses to switch focus to Windows, since Windows would come up with no display. `hvctl focus --force` overrides the refusal.

### Handoff v2, with an emulated hot-plug slot

- In each guest's shadow of the root port, the VMM advertises hot-plug support: an attention button, a power controller and presence detection.
- Lending becomes an attention-button press on Windows' side, which runs Windows' own eject flow. On Linux's side it's a presence-detect event, and pciehp enumerates the card.
- Thunderbolt external GPUs use the same mechanism, so the drivers already support it.
- Windows drives native PCIe hot-plug only if the firmware's `_OSC` grants it control. Check this before building v2.

## Roadmap

Each gate leaves something usable on its own: a hardware report, a one-OS hypervisor, then the full two-OS system. Milestones are ordered, not dated.

### Phase A, foundations

- **M1, kernel foundations.** Done. Scope: IDT and exception handlers, with #DF, NMI and #MC on the existing IST stacks; the polled 16550 UART; the physical frame allocator over the VMM pool in `boot_info`; VMM page tables; the heap; the panic path. M1 delivered `kstatus_t`, KASAN and UBSan, the CMake presets, `-mgeneral-regs-only`, the host tests, and the EDK2 loader imported as `loader/HvBootPkg`, which `make loader` builds. The IDT reports exceptions on serial, with #DF, NMI and #MC on IST1 to IST3. The polled 16550 UART runs on COM1 at 115200 8N1, with FIFOs on and interrupts masked. M1 also added the panic path and the HHDM conversion helpers. The physical frame allocator is a first-fit bitmap over a 64 MiB VMM pool that hvboot reserves and `boot_info` v2 carries. It has a host stress test and a boot-time self-test. The VMM's four-level page tables, in `src/mm/pagetable.[ch]`, have the shape the EPT will take. They map the HHDM window and the kernel image. The HHDM window covers physical memory up to the top of the memory map or the framebuffer, with 1 GiB pages where CPUID reports them. At boot these tables replace the loader's identity map and leave page 0 unmapped. The first-fit kernel heap, in `src/mm/heap.[ch]`, takes a region of the pool and has a self-test. In the exit test, a deliberate #PF prints decoded state on serial, and the allocator passes a stress test.
- **M2, discovery and per-CPU state.** Done. Scope: CPUID and VMX capability MSRs, the ACPI parsers for the MADT, DMAR, MCFG and FADT, and per-CPU GDT, TSS and stacks. The VMX check and report on the boot CPU is in `src/vmx/`. It checks the CPUID vendor and VMX bit, reads `IA32_FEATURE_CONTROL` without locking it, and reads each VMX capability MSR the CPU has. It reads the TRUE ones when `IA32_VMX_BASIC` bit 55 says they exist. It then lists every VMX feature the design relies on as required or optional and fails the boot if a required one is missing. The decoder is host-tested, including `vmx_ctl_value()`, which M3 uses to build each control field. The ACPI table walk in `src/acpi/` reads the RSDP and the XSDT, or the RSDT on ACPI 1.0 firmware. It checks their checksums and finds tables by signature. Four parsers read what the VMM needs: the MADT's usable processors, IOAPICs and local APIC address; the FADT's PM1 control blocks, PM timer, reset register, SCI and flags; the MCFG's ECAM windows; and the DMAR's remapping units, reserved memory regions and device scopes. The FADT parser handles every revision the same way. When an X_ field's address is nonzero, it ignores the 32-bit field the X_ field replaces, as ACPI requires. All four parsers are host-tested, against synthetic tables and against the target's real ones. The kernel copies the parsed results into its heap and prints them on serial. It copies them because Windows may reuse the memory that holds the ACPI tables once it boots. A missing or malformed MADT or FADT fails the boot. A missing MCFG or DMAR is a warning, and a malformed one fails the boot. Per-CPU state is in `src/arch/percpu.[ch]`. Every usable processor gets a page-aligned area with its own GDT, TSS and IST stacks. The kernel numbers the areas in MADT order, and each CPU's GS base points at its own area. The kernel loads the boot CPU's area before it installs the IDT, then reads back GS base, the GDTR base and TR to check that the CPU uses that area. It also prepares the other processors' areas, which the APs load when they start in M3. If the MADT does not list the boot CPU, the boot fails. In the exit test, the serial report lists 20 threads, the DMAR units and every VMX feature the design needs. The test passes in QEMU and on the target.

**Gate 1.** The hardware can run this design.

### Phase B, one guest

- **M3, boot-time takeover with one guest.** Done. Scope: reserved memory, VMXON on every core via MP Services, identity EPT, INIT/SIPI. In the exit test, Arch boots through GRUB under the VMM, then Windows boots and runs a game. The test passes on the target. On 2026-12-20, Arch booted through GRUB on the target with all 20 CPUs under the VMM's debug build. Windows first booted under the VMM on the target on 2026-12-21, and it has run a game for a few hours. hvboot keeps boot services running and calls the kernel through `EnterKernel` in `X64/Trampoline.nasm`. The trampoline saves the firmware's CR0, CR3, CR4, GDT, IDT, selectors, TR, LDTR and FS and GS bases in a `boot_caller_state_t`, then switches to the loader-built page tables and the kernel stack. On the boot CPU the first call runs the whole kernel init. `StartupAllAPs` with `SingleThread` then enters the kernel on each AP in turn. Every CPU loads its own per-CPU area, the IDT and the VMM's page tables, enables VMXON in `IA32_FEATURE_CONTROL` if firmware left it unlocked, and runs VMXON with its own region from the pool. It then fills a VMCS from the saved state and VMLAUNCHes the caller as guest 0 at the trampoline's resume label. The controls come from the capability MSRs through `vmx_ctl_value()`. They turn on EPT and unrestricted guest, which INIT and SIPI need for real mode, VPID when the CPU has it, and an MSR bitmap that traps only writes to the x2APIC ICR. Guest 0's EPT, built once in `src/vmx/ept.c`, maps every physical address below 2^MAXPHYADDR, capped at 2^47, to itself, except the blocks hvboot hands the VMM. It uses 1 GiB pages where the range and its memory type allow, and 2 MiB and 4 KiB pages at edges. Each page's memory type comes from the firmware's MTRRs, which `src/arch/mtrr.c` reads at boot, with IPAT clear so the guest's PAT still combines with it. Exits the VMM handles lists the exits M3 handles. Each CPU handles its own exits on its own host stack in its per-CPU area. Serial output from several CPUs goes through one recursive console lock in `src/console.c`. Before VMLAUNCH the entry checker runs over the VMCS. The last CPU prints SUCCESS. hvboot then checks that the firmware's memory map still holds every block it handed over as `EfiReservedMemoryType`, and returns `EFI_NOT_STARTED`, so the boot manager starts the next boot option as guest 0. The first version handled INIT by parking the vCPU in the CPU's wait-for-SIPI state. That lost SIPIs whenever the INIT exit took longer than the guest waited. On 2026-12-20 on the target, only the 8 second hyperthreads of the P-cores started, and in QEMU with Linux's default timing 14 of 20 CPUs came up. Now the sender's ICR write is trapped and the vector goes through memory. In QEMU with nested KVM and distro OVMF, on 20 vCPUs with an emulated IOMMU, so that Linux uses x2APIC as it does on the target, GRUB boots the host's Arch kernel with default timing. All 20 CPUs came up in all six boots, across the release, debug and asan builds, and so did all 57 restarts through CPU hotplug in each. The same held with the INIT handler 1 ms late and every doorbell sent twice, and with the APs parked in wait-for-SIPI beforehand. INITs took up to 5.7 ms to arrive there. With Linux in xAPIC mode, which M3 does not trap, 17 of 20 came up in one boot. M4 closes that gap. On the target, all 19 APs started through the new path with Linux's default timing. The 8 second hyperthreads took their INIT within 1.0 to 4.1 µs. The other 11, the same 11 that the first version lost, took 23.5 to 87.0 µs, longer than the 20 µs or so that Linux waits. Waking from a deep idle state is the likely reason, since the second hyperthreads start after their core is already awake. A Linux triple fault resets the machine. Open: CPU hotplug on the target, and 32-bit PAE paging after a MOV to CR0 that exits.
- **M4, protect the VMM.** Done. Scope: VT-d DMA remapping, DMAR hidden from the guest, VMM memory absent from EPT and the IOMMU. Interrupt remapping was in this scope and moved to M5 on 2026-12-23, because it needs the MSI and IOAPIC traps that M5 builds. In the exit test, guest writes and device DMA into VMM memory fault and appear in the log, and both boots work as before. The code is in `src/vtd/`, `src/acpi/` and `src/vmx/exit.c`. The boot fails without a DMAR, so VT-d has to be on in firmware setup. The QEMU test boots the host's Arch kernel on 20 vCPUs with an emulated IOMMU and QEMU's `edu` device. Under M3, that device read and overwrote the log ring by DMA, and a CPU read of the ring halted the machine. Under M4, on the release, debug and asan builds, the log names each blocked access, the ring is unchanged, the process that touched it gets SIGSEGV, and the device can still use the guest's own memory. Hiding the DMAR puts Linux in xAPIC mode, where M3 started 13 to 18 of the 20 processors in three boots. With the xAPIC page trapped, all 20 came up in all 13 boots of the merged build that also cycled CPU hotplug, and so did all 19 restarts in each. On 2026-12-23 the debug build ran on the target. DMA remapping came on in both units, Arch booted in xAPIC mode with all 20 CPUs, and Windows booted too. On 2026-12-24 Windows' log showed that it also started its 19 APs in xAPIC mode. The VMM blocked and logged the PCILeech card's reads of the log ring. Since 2026-12-24 that card has its own domain and may read the ring. In QEMU, on the release, debug and asan builds with 20 vCPUs, an `edu` device at `07:00.0` read the VMM's newest log line while the guest ran. Its writes to the ring and its access to other VMM memory stayed blocked, and so did a second device's access to the ring. The live read has not run on the target. A CPU access to VMM memory was not tried on the target. The 8 second hyperthreads took their INIT within 1.3 to 3.8 µs, and the other 11 APs took 27 to 79 µs, longer than the 20 µs or so that Linux waits, as under M3.

**Gate 2.** One guest is stable for a week of daily use.

### Phase C, two guests

- **M5, second guest and world switch.** Scope: RAM split, PCI filter, synthetic ACPI, Linux direct boot, APIC and time virtualization, VT-d interrupt remapping, gang switch. In the exit test, `hvctl` switches in under 1 ms, and 1,000 switches run with no crash and no time jump. The code is written. In QEMU the test passes with 4 processors. With 16 and 20 nothing crashed and no clock jumped, but some switches took longer than 1 ms. On the target, two switches have been measured, and the 1,000 switches have not run. The code is in `src/guest/`, `src/pci/`, `src/vtd/`, `src/vmx/vapic.c` and `src/acpi/build.c`, and `tools/hvctl.c` is the command.
  - **Setup.** In QEMU with nested KVM and an emulated IOMMU, Arch's kernel ran as guest 0 through GRUB and as guest 1 through the direct boot. Both guests used all processors, checked their clocks and registers all the time, and guest 0 read from a disk.
  - **Switches.** 1,201 switches ran with 4, 16 and 20 processors on the release, debug and asan builds, and 200,000 with 4 processors on the release build. No TSC or monotonic clock went back, on one processor or between two. No register, debug register or AVX state changed, and no disk read failed or took over a second.
  - **Time.** In the final runs on 2026-12-24, a switch took 17 to 19 µs on average with 4 processors, and the longest took 0.35 ms. One of the 200,000 took 2.3 ms. With 16 busy processors the average was 150 to 174 µs, and single switches took up to 19 ms. With 20 the average was 8 to 10 ms, and single switches took up to 55 ms. The machine has 20 threads and its desktop was in use, so other work stops some of the virtual processors, and a switch waits for the last one. In an earlier test, 20 vCPU threads waited 4.7 s for a host CPU, and 16 waited 24 ms. The best run with 16 processors, on an earlier build, averaged 47 µs, and its longest switch took 0.7 ms. The time of many switches has to be measured on the target.
  - **On the target.** On 2026-12-24 the release build ran with Windows as guest 0 on all 20 processors. `hvctl switch 30` from Windows booted Arch's kernel as guest 1, which started its 19 other processors and ran its initramfs until it needed a root disk. Windows came back by itself, and that switch took 41.5 µs. The first switch isn't timed, because it copies Linux's images. The VMM denied seven reads of config register 50h of the host bridge, with no instruction bytes in the log. The low RIPs point to a 32-bit program, which the decoder doesn't handle. Arch as guest 0 took three tries that day. It first stopped in GRUB, as The `hv.cfg` file describes. With that fixed, Linux panicked before it started its second processor, with `Attempted to kill the idle task!`. The most likely cause is an early interrupt from the 8259, which Linux took as an exception, as Interrupts explains. With those interrupts held back, it booted on all 20 processors in the next try. The log of that boot fits the explanation: when Linux initialized the 8259, the timer's and the keyboard's IRQs were waiting (IRR 03h), and the firmware had left LINT0 open to them (700h). `hvctl switch` then booted Linux as guest 1 and came back, in 37.6 µs. It isn't known why Windows didn't run into the 8259 problem.
  - **Isolation.** Guest 1's accesses to the VMM's memory, guest 0's RAM, the IOAPIC, the HPET, the VT-d registers and the log ring got #GP. The first config register read as all ones, through ECAM and through the ports, and Linux found no PCI function. Linux powered off, reset itself in three ways and triple-faulted, and guest 0 went on each time. `hvctl switch 3` came back by itself while guest 1 was still running. Linux with `reboot=b` or `reboot=e` jumps to a BIOS, which guest 1 doesn't have, and can hang. Its default reset works.
  - **Not tested.** The HPET's messages, because QEMU's HPET bypasses its IOMMU. The effect of CR0.CD across a switch, because KVM loads it from the VMCS and hardware doesn't. MSR MEMORY_CTRL and LBR_CTL, which KVM doesn't have. An 8259 interrupt that arrives while the guest is frozen or has interrupts off, because QEMU passes one on only while interrupts are on.
- **M6, devices for guest 1.** Scope: Arch's NVMe, iGPU, Ethernet and USB card passed through; one IOMMU domain per guest; queued interrupts for the frozen guest. In the exit test, the Arch desktop on monitor 2 keeps working through switches under disk and network load.
- **M7, dGPU handoff v1.** Scope: agent-driven PCI remove and rescan, secondary bus reset, config restore, shadowed root port. In the exit test, a CUDA job on Arch and a game on Windows make 50 round trips with no reboot.

**Gate 3.** The machine no longer needs dual boot.

### Phase D, polish

- **M8, v2 polish.** Scope: VMM-owned USB input with virtio-input and an in-VMM hotkey, the emulated hot-plug slot, the shutdown flow. In the exit test, focus switches with no USB switch and no guest agent. Background slices are optional.

## Debugging and testing

Test each milestone in up to four places, in this order: host unit tests for pure logic, QEMU with KVM for fast iteration, Bochs for exact VM-entry diagnostics, then the real machine.

- **Host unit tests.** Hardware-independent code, such as parsers, allocators and page-table builders, compiles into `tests/` with the system compiler. `make test` runs it under ASan and UBSan.
- **QEMU with KVM, nested.** Run with `-enable-kvm -cpu host` and check `/sys/module/kvm_intel/parameters/nested`. Since M4 every boot needs a DMAR, so add `-device intel-iommu,intremap=on` with `-machine q35,kernel-irqchip=split`. QEMU's software CPU, TCG, has no VMX at all. The split irqchip, which interrupt remapping needs, treats the 8259 differently from hardware. QEMU passes on its interrupts only while the running guest has interrupts on. KVM also loses one that arrives while a nested VM entry is pending, so a Linux with `noapic` or `nolapic` can hang under the VMM in QEMU.
- **Bochs.** It emulates VMX, including EPT, and says which VM-entry check failed. That makes it the fastest way to find the cause of "VM entry failed: invalid guest state".
- **An in-tree entry checker.** `src/vmx/entry_check.[ch]` walks the SDM's control, host-state and guest-state checks over the current VMCS and names the first one that fails, with its SDM section, field and value. The VMM runs it before each VMLAUNCH and prints a failure as a warning, and again when VM entry fails. A control it has no rules for counts as a failure, so nothing passes unchecked. It is host-tested against the target's and nested KVM's capability MSRs.
- **Real machine.** Boot `hvboot.efi` from a USB stick first, so a broken VMM never blocks a normal boot.
- **Debug output.** The target board has no COM header, so on the target serial output reaches nobody. It still works in QEMU. hvboot and the kernel also write every serial byte to a log ring in RAM. Another PC reads the ring live over PCIe DMA, with a PCILeech FPGA in a free slot and `tools/hvlog_tail.py`. The FPGA's firmware presents it as an NVMe drive, at `07:00.0` on the target, so don't pick a guest's drive by PCI class. hvboot's `LogPrint()` sends each message to serial, the ring and the screen. hvboot no longer calls `ExitBootServices()`, so its messages stay on screen, and the kernel does not draw. Once hvboot runs as guest 0 it no longer writes to the ring itself. The ring still gets its messages, as part of guest 0's console below. Reading the ring needs nothing from the target's CPUs, but it does need VT-d to let the reads through. The VMM maps the ring read-only for the card that `LOG_READER` names, as Devices and VT-d describes. If the reader stops at the `[vtd]` lines and the log shows its reads as blocked DMA, `LOG_READER` names another address. Until you fix that, leave the reader running and reset the target. The reset turns VT-d off, and the reader then prints what it missed, as long as it gets a read in before the VMM starts again. There are two fallbacks: the board's undocumented `COM_DEBUG` header may carry COM1's TX line, and the xHCI Debug Capability works over a USB 3 A-to-A debug cable.
- **Where a hung target is.** `hvlog_tail.py --nmi` sends the target's boot processor an NMI as an MSI write. Once the kernel has loaded its IDT, its NMI handler prints the exception report, with RIP and the registers, to serial and so to the ring, then halts. Once the kernel turns on interrupt remapping, `--nmi` no longer works, because VT-d blocks an MSI that names no remapping entry. Such an attempt shows up in the log as a blocked interrupt. Before the kernel loads its IDT, the firmware's own handler takes the NMI, writes nothing to the ring and can stop the boot. Reproduce firmware bugs in QEMU instead, with an OVMF built for the Microsoft ABI like vendor firmware. Boot and bring-up explains why.
- **Where a hung guest 0 is.** A boot that stops in the firmware, in GRUB or early in Linux leaves no log of its own. So until guest 0 starts its second processor, the boot processor logs a `[watch]` report every 5 s, and after five minutes every 60 s, because a boot menu may just be open. A normal boot prints a few of them. `src/guest/watch.c` writes them.
  - A report gives RIP, RSP, CR0, CR3 and RFLAGS, the exits since the last report with the most frequent reason, the SMIs since then, and the interrupt vectors in service and requested. If processors haven't taken an INIT, SIPI or NMI that guest 0 sent them, it says how many. Then come 16 bytes of code on each side of RIP, and the stack's return addresses, some of which can be left over from earlier calls. The VMM reads only RAM for this, never a device register.
  - A Linux that panicked before its screen works looks like a hang too. RIP is then in `delay_tsc`, called from `vpanic`, and the next return addresses show which `panic()` call it was.
  - To name the code, search for its bytes in the firmware image, in GRUB's modules or in the kernel. KASLR moves Linux by multiples of 2 MiB, so the low 21 bits of an address match `System.map`.
  - Another processor checks every 10 s that the boot processor still exits to the VMM, and logs it if not. The line says whether the boot processor is in the VMM, and at which address, or else in guest 0 or in SMM.
  - If both kinds of lines stop and no `INIT-SIPI` line follows, no processor runs the VMM anymore. An SMI handler that hangs looks like this, because an SMI takes every processor.
- **Crash log that survives reset.** hvboot reserves the ring, 1 MiB of text at physical 8 GiB when it can, and passes it in `boot_info` v3. The kernel attaches to the ring and appends to it, in `src/log/hvlog.[ch]`. When hvboot finds an intact ring at boot, it keeps the text and marks in the header where the new boot starts. `hvlog_tail.py --prev` then reads the previous run's tail. The VMM does not yet print that tail before anything else.
- **Fatal exits.** On an unexpected exit, dump the exit reason, the qualification, the guest RIP, CR3 and the instruction bytes to serial, then halt every core with an NMI. Today the VMM dumps the exit reason, the qualification, the guest's RIP, RSP, RFLAGS, CR0, CR3, CR4, EFER and CS. If the guest was guest 0, it then halts only the core that took the exit. If it was guest 1, it stops guest 1 and switches to guest 0.
- **Guest 0's console.** COM1 stays guest 0's, but the VMM copies each line that guest 0 sends there into the log ring, with a `[guest0]` prefix. To see Linux's messages from its first moments on, press `e` in GRUB and add `earlyprintk=serial,ttyS0,115200,keep` to the `linux` line. A Linux that hangs or panics before its screen works then still leaves its messages.
- **Guest 1's console.** Linux's COM1 output goes to serial and the log ring with a `[guest1]` prefix on each line. The VMM's UART model only sends. Put `console=ttyS0` on `linux.cmdline` to see it.
- **Regression runs.** Script a switch stress test of 1,000 switches with disk, network and GPU load in both guests. Also script a GPU round-trip test. Run both after every change to the world switch or interrupt code.

For M3 to M5, use Arch as guest 0 through GRUB before trying Windows. A Linux guest 0 gives dmesg and a serial console while the CPU and memory code is still unstable.

## Risks and open questions

The biggest risk is interrupt virtualization. It is the largest body of code here, and its bugs show up as hangs rather than crashes.

| Risk | Why it hurts | Mitigation |
| --- | --- | --- |
| Interrupt virtualization: virtual APIC, IOAPIC, MSI and MSI-X rewriting | Most code, hardest to debug | Built with Arch as guest 0 in QEMU first. Boot Arch on the target before Windows, and read the log for `denied` and `blocked` lines |
| VT-d posted interrupts missing on this client chipset, as the open questions confirm for the target | Device interrupts exit to the VMM before delivery | M5 remaps them to VMM vectors and requests them in software. The cost on the target is not measured |
| Windows reacts badly to the dGPU disappearing | v1 handoff fails | Fall back to v2 hot-plug; as a last resort, lend only at boot |
| Intel VMD gets turned back on in firmware setup | Every NVMe drive then sits behind it, and their DMA carries VMD's requester ID, `00:0e.0`. VT-d picks a domain by that ID, so it can't separate the Windows drive from the Arch drive. Their config space goes through VMD's BAR, which the ECAM filter doesn't see | Keep it off. It is off since 2026-12-24, and Arch and Windows both boot under the VMM without it. A Windows that was booting through VMD stops with 0x7B, INACCESSIBLE_BOOT_DEVICE, until its own NVMe driver loads at boot |
| Firmware AML or SMM handlers assume one OS | Rare, hard-to-reproduce platform glitches | Linux never runs firmware AML; keep platform devices with Windows |
| Scope | This is a multi-year solo project | Each gate leaves something usable on its own |

Open questions to answer on the target machine, most with one command under Arch:

- [x] Does the board have a COM header? No. ASUS lists none for the TUF B760M-PLUS WIFI II. The manual's layout shows an undocumented `COM_DEBUG` header, which on other ASUS boards carries COM1's TX line. Logging uses the RAM ring over PCIe DMA instead, as Debugging and testing describes.
- [x] Does the CPU have the VMX features the design relies on: unrestricted guest, VPID, 1 GiB EPT pages, virtual-interrupt delivery, posted interrupts and the preemption timer? Yes. On 2026-12-20, the M2 kernel's VMX report on the target listed all six as present. It also listed TPR shadow, x2APIC mode virtualization and APIC-register virtualization, so the CPU can deliver virtual interrupts and virtualize EOIs without exits. Device interrupts still exit, because VT-d lacks posted interrupts, as the next question records. IPI virtualization is missing, so IPIs exit on the ICR write, as Interrupts already plans. `IA32_VMX_BASIC` reads `0x03DA050000000013` and `IA32_VMX_EPT_VPID_CAP` reads `0x00010F0106F34141`. `IA32_VMX_MISC` reads `0x7004C1E7`, and its bits 4:0 read 7, so the preemption timer counts down once every 128 TSC ticks.
- [x] Does VT-d support posted interrupts, which the PI bit in the DMAR capability register reports? No. On 2026-12-19, with VT-d enabled in firmware setup, Linux's log on the target showed two remapping units: `0xFED90000` for the iGPU, with CAP `0x01C0000C40660462` and ECAP `0x29A00F0505E`, and `0xFED91000` for everything else, with CAP `0x00D2008C40660462` and ECAP `0xF050DA`. CAP bit 59, PI, is clear on both. Both report interrupt remapping with x2APIC in the ECAP IR and EIM bits, queued invalidation, 2 MiB and 1 GiB second-level pages, 4-level tables in SAGAW, and a 39-bit address width.
- [x] How does guest 0 stay in x2APIC mode once M4 hides the DMAR? Linux doesn't. It needs interrupt remapping for that mode, and falls back to xAPIC without a DMAR. M4 traps the xAPIC page instead, so its processors start in either mode.
- [x] Which APIC mode does Windows use without a DMAR, and can the VMM decode its xAPIC accesses? xAPIC mode, and yes. On 2026-12-24 on the target, the start lines of all 19 APs named an xAPIC sender, and the log had no WARNING about an instruction the VMM can't decode. That run lasted about 70 s.
- [x] What does an exit on every xAPIC access cost on the target? About 1.7 to 2.0 µs more per IPI than M3's x2APIC trap. On 2026-12-23, with the debug build, the `membarrier()` round trip that the next question describes took a median of 2.72 µs to CPU 1, 2.57 µs to CPU 2 and 2.85 µs to CPU 16. Part of that is xAPIC mode itself, which has not been timed without the VMM. The release build is not measured.
- [x] Does the target's firmware use VT-d itself while it boots? No. On 2026-12-23 GSTS read 0 in both units when the VMM found them.
- [x] What does the exit on every ICR write cost on the target? About 0.2 µs per IPI with the debug build. On 2026-12-21, a `membarrier()` round trip from CPU 0 under the VMM took a median of 0.85 µs to CPU 1, 0.89 µs to CPU 2 and 0.88 µs to CPU 16. Without the VMM, on 2026-12-20, it took 0.62, 0.68 and 0.69 µs. The release build is not measured.
- [ ] Can guest 0's performance counters write a PEBS record while the CPU runs the VMM? A VM exit doesn't stop them, and the record goes to a guest address that the VMM's page tables don't map, which would halt the machine. This has been possible since M3 and has not been tried. Find out before using `perf` or another profiler in guest 0.
- [ ] How much RAM is installed, and how should it split between the two OSes?
- [ ] How many USB controllers are there, and how many free PCIe slots for add-in cards?
- [x] What do the IOMMU groups look like? Linux without the VMM, on 2026-12-24 with Intel VMD off, gave the iGPU, each NVMe drive and the PCILeech card a group of its own, and put the dGPU's two functions in another. With VMD on, every drive shared VMD's group, which the risk table describes.
- [ ] Which NVIDIA card is it, how many PCI functions does it expose, and is Resizable BAR on?
- [ ] Does the firmware's `_OSC` grant native PCIe hot-plug to the OS, which the v2 handoff needs?
