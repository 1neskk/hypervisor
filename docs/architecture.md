# Dual-OS Hypervisor — Architecture

This is the design the code follows. A change to a decision here goes in the same commit as the code that needs it.

## Summary

A thin VT-x hypervisor boots Windows through the real UEFI firmware, boots Arch Linux directly, and switches all 20 hardware threads between them at once. Only the focused OS runs. The other is frozen with its clock hidden, so it resumes as if no time passed.

Target machine: i7-12700K (8 P-cores + 4 E-cores, 20 threads, UHD 770 iGPU), ASUS TUF B760M-PLUS WIFI II, an NVIDIA dGPU, two NVMe drives (Windows, Arch), two monitors.

The design rests on five decisions:

- **Windows is guest 0 and keeps the real firmware.** The loader virtualizes every core in place, then chain-loads Windows Boot Manager. Windows sees almost the real machine.
- **Linux is guest 1 on a synthetic platform.** The VMM loads the kernel itself and hands it a minimal ACPI table set and a memory map covering only its share.
- **Every device has one owner.** Devices are passed through under VT-d, and each guest's PCI view hides the other's devices. No emulation sits on any data path.
- **A switch is a world switch on every core at once.** vCPU n of each guest always runs on hardware thread n. A switch swaps state on all 20 threads behind a barrier; target under 1 ms.
- **The dGPU is the only device that moves.** Windows owns it by default. Linux borrows it for CUDA through a remove, reset and rescan handoff that takes seconds and needs the GPU idle.

Monitor 1 hangs off the dGPU (Windows); monitor 2 off the motherboard output (iGPU, Linux). The frozen OS's monitor keeps showing its last frame.

## Repository plan

| Path | Contents |
| --- | --- |
| `src/` | The VMM (today: the kernel that will become it), C23 + NASM, linked higher-half |
| `loader/` | `HvBootPkg`, the EDK2 package for `hvboot.efi` (UEFI application `HvBoot`). `make loader` builds it against an EDK2 clone into `build/loader/hvboot.efi`. Meant to share `src/boot_info.h`; for now its `Include/BootInfo.h` mirrors that header field for field in EDK2 naming |
| `tests/` | Host-side unit tests for hardware-independent code, run with `make test` |
| `tools/` | Host-side helpers; `hvlog_tail.py` reads the log ring over PCIe DMA |
| `docs/` | This document |

## Goals and non-goals

The goal is to retire dual-booting on this one machine without the focused OS noticeably losing performance.

Goals:

- Both OSes stay installed natively on their own NVMe drive and still boot bare-metal. The VMM is a boot option, never a lock-in.
- A focus switch takes under 1 ms from the hotkey, and the frozen OS resumes with no visible jump in time.
- The focused OS gets all 20 threads, its RAM share and its devices directly. Target: within 3% of bare metal in games and CUDA.
- The dGPU runs CUDA on Linux and games on Windows, with no reboot between them.

Non-goals for v1:

- Running both OSes at once. A later option lets the background OS run in short slices (see CPU virtualization).
- Kernel-level anti-cheat, and Windows VBS, Memory Integrity or Credential Guard. All of them need nested VT-x.
- Whole-machine sleep or hibernation. Only shutdown and reboot are supported.
- A third guest, other machines, or AMD-V.
- Snapshots, migration or memory overcommit. RAM is split statically.
- Defending against a hostile guest beyond basic isolation. Both OSes belong to the same user.

## System overview

```mermaid
flowchart TB
    g0["Guest 0 · Windows 11<br/>Boots through the real UEFI firmware<br/>Platform owner: ACPI, TPM, power<br/>Monitor 1 through the NVIDIA dGPU"]
    g1["Guest 1 · Arch Linux<br/>Direct kernel boot, synthetic ACPI<br/>Desktop on the iGPU, monitor 2<br/>Borrows the dGPU for CUDA"]
    v["VMM · VMX root<br/>World switch · EPT + VPID · VT-d DMA + IR<br/>PCI config filter · APIC + time virtualization<br/>Synthetic ACPI · Hypercall API · dGPU handoff"]
    hw0["Hardware Windows owns<br/>NVIDIA dGPU (default owner)<br/>NVMe drive (Windows)<br/>PCH USB controller<br/>Wi-Fi, HD Audio<br/>TPM, SMBus, EC, PMC"]
    hwv["Hardware the VMM owns or virtualizes<br/>20 threads, gang-switched<br/>RAM, split statically<br/>Local APICs, IOAPIC<br/>TSC, HPET, PM timer<br/>VT-d units, debug port"]
    hw1["Hardware Linux owns<br/>UHD 770 iGPU<br/>NVMe drive (Arch)<br/>Add-in USB card<br/>Ethernet<br/>dGPU while on loan"]
    g0 -.->|direct device access| hw0
    g0 -->|VM exits, hypercalls| v
    g1 -->|VM exits, hypercalls| v
    g1 -.->|direct device access| hw1
    v --> hwv
```

Each guest reaches its own devices directly; the VMM handles only exits, hypercalls and the dGPU handoff. The dGPU is the one device that moves between the Windows and Linux columns (see dGPU handoff).

## Boot and bring-up

The loader virtualizes the running firmware on every core, then lets the firmware boot Windows as if nothing happened. Linux starts later, on the first switch, from images the loader already placed in Linux's RAM.

Why this split: Windows cannot boot without UEFI boot services, and the real firmware only runs once. Linux boots fine from its 64-bit entry point with a minimal ACPI table set, so Linux gets the synthetic platform.

1. The firmware boots `hvboot.efi` from the EFI system partition as the default entry. Windows Boot Manager and GRUB stay in the menu as fallbacks.
2. hvboot reads `hv.cfg`: the RAM split, which device belongs to whom, and the Linux kernel, initramfs and command line.
3. hvboot allocates the VMM's memory and all of Linux's RAM as `EfiReservedMemoryType`, so neither the firmware nor Windows ever uses it. Part of Linux's RAM must sit below 4 GiB.
4. hvboot loads `vmm.elf` (higher half, as today), `vmlinuz` and the initramfs into that memory. It then builds the VMM's page tables and `boot_info`.
5. hvboot calls the VMM on the boot CPU through a trampoline that switches to the VMM's CR3, GDT and stack. The VMM runs VMXON and copies the caller's registers into a guest VMCS.
6. The VMM's VMLAUNCH resumes hvboot at the return address. From here on, hvboot and the firmware run as guest 0.
7. hvboot runs the same entry on every other core with `EFI_MP_SERVICES_PROTOCOL.StartupAllAPs`. Each core returns to the firmware's idle loop, now in VMX non-root mode.
8. hvboot chain-loads `\EFI\Microsoft\Boot\bootmgfw.efi` with LoadImage and StartImage. Windows calls ExitBootServices and starts its cores with INIT-SIPI-SIPI, which the VMM emulates.
9. On the first switch to guest 1, the VMM enters Linux's 64-bit entry point on vCPU 0. It first builds the identity page table and GDT that the boot protocol requires, inside Linux's RAM.
10. Linux receives a filled `boot_params`: e820 map, command line, initramfs location, and `acpi_rsdp_addr` pointing at the synthetic tables. Its other vCPUs wait for SIPI until Linux starts them.

`boot_info` v2 (M1) carries the VMM pool, and v3 adds the debug log ring (see Debugging and testing): the one contiguous block hvboot reserves for the VMM, which the frame allocator manages. Later versions add the per-CPU list (processor number to APIC ID), the reserved regions for Linux, the parsed config, and where the Linux images were loaded. hvboot allocates every block it hands over (kernel, page tables, `boot_info`, stack, pool, ring) as `EfiReservedMemoryType`, and `boot_info`'s memory map names each one by address, so `boot_info` is the only record of what each block is. UEFI reserves the OS-defined memory types (0x80000000 and up) for loaders, but hvboot can't use them. In `ExitBootServices()`, EDK2's DXE core indexes a per-type table with each map entry's type, behind a `Type < EfiMaxMemoryType` check. Firmware built for the Microsoft ABI makes that a signed comparison, so these types pass as negative numbers and the read page-faults. The target board's firmware does this, and so does an OVMF built with EDK2's `CLANGPDB` toolchain, which reproduces it in QEMU.

Steps 5 to 7 are the well-trodden part: [MiniVisor](https://github.com/tandasat/MiniVisorPkg) and [SimpleVisor](https://github.com/ionescu007/SimpleVisor) both run as UEFI code and virtualize every processor before the OS boots. Read their per-core launch and INIT/SIPI handling before writing this one.

## CPU virtualization

Each guest has its own VMCS on every thread (2 × 20 = 40 in total), and vCPU n always runs on hardware thread n. There is no scheduler. The only CPU decision the VMM makes is which guest the whole machine runs.

Why pin 1:1: both guests see the real topology, including which cores are P-cores and which are E-cores. The hybrid schedulers in Windows and Linux then work unmodified. A vCPU never migrates, so per-core facts such as CPUID leaf 0x1A stay true.

### World switch

1. A trigger (an `hvctl` hypercall now, an in-VMM hotkey later) sets the target guest and sends a switch IPI to all 20 threads. External-interrupt exiting forces an exit even when the guest has interrupts off.
2. Each thread saves the state the VMCS doesn't hold: the XSAVE area (x87, SSE, AVX), XCR0, the syscall MSRs (STAR, LSTAR, CSTAR, FMASK, KERNEL_GS_BASE), TSC_AUX, SPEC_CTRL, CR2, DR0–DR3, DR6 and HWP_REQUEST.
3. Each thread records the TSC at freeze, loads the other guest's VMCS with VMPTRLD and restores that guest's saved state.
4. The incoming guest's TSC offset grows by the time it spent frozen, so its clock looks continuous.
5. All threads meet at a barrier, issue IBPB, then VMRESUME together.

All threads freeze and resume together on purpose. A partly frozen guest trips IPI and watchdog timeouts; Windows bugchecks with CLOCK_WATCHDOG_TIMEOUT when one processor stops responding. Each guest has its own VPID, so the TLB needs no flush.

The VMM itself never uses x87, SSE or AVX registers (the build passes `-mgeneral-regs-only`). Exit handlers run on top of the guest's live FPU/SIMD state, and only the world switch saves and restores it.

### Exits the VMM handles

| Exit | Why it happens | Handling |
| --- | --- | --- |
| CPUID | Hide VMX, add hypervisor leaf 0x40000000, hide Thread Director from Linux | Pass through with masks |
| MSR access (bitmap) | MTRRs, TSC_DEADLINE, x2APIC ICR, feature control, VMX capability MSRs, package power MSRs, microcode load | Virtualize; every other MSR passes through |
| I/O port (bitmap) | PCI ports CF8/CFC, ACPI PM1 control, PM timer, reset ports 0xCF9 and 0x64, debug UART | Filter or emulate |
| EPT violation | Hidden devices' config pages, VMM memory, emulated device registers | Emulate or deny |
| INIT, SIPI | Core startup in both guests | Emulate reset and real-mode entry; needs unrestricted guest |
| Triple fault | A guest crashed | Restart that guest only |
| VMCALL | `hvctl` and the guest agents | Hypercall API |
| External interrupt | Device interrupts, switch IPIs | Route to the right guest |
| XSETBV | Always exits | Validate, then execute |
| Preemption timer | Background slices (v2 option) | Drives the duty cycle |

HLT does not exit. An idle guest halts the real core, and its interrupts wake it as usual.

### CPU state shared across threads

- **Thread Director (HFI).** Its feedback table pointer is package-wide. Give it to Windows, whose scheduler leans on it, and clear CPUID.06H:EAX bit 19 for Linux.
- **Package power and thermal MSRs** (RAPL limits, package thermal interrupt). Windows writes them; Linux reads them.
- **Microcode.** Keep it current through BIOS updates or load it in hvboot. Ignore guest load attempts (MSR 0x79), including Arch's early initramfs microcode.

### Background guest (v2 option)

A fully frozen guest stops its downloads and servers. The fix that keeps the all-or-nothing rule: run the background guest on every core for a short slice at a low duty cycle, timed by the preemption timer. Timers and networking keep crawling, and the foreground loses the same share of CPU time.

## Memory

RAM is split statically, and each guest's guest-physical addresses equal host-physical addresses across its own share. That identity mapping keeps device DMA addresses correct with no translation. It also makes the boot-time takeover trivial, since the firmware was already using real addresses.

| Region | Owner | Where it comes from |
| --- | --- | --- |
| VMM image, heap, VMCSs, EPT and VT-d tables | VMM | Reserved by hvboot; mapped in neither guest's EPT nor any IOMMU domain |
| Linux RAM below 4 GiB | Linux | Reserved by hvboot; DMA32 buffers and boot structures need it |
| Linux RAM above 4 GiB | Linux | Reserved by hvboot; the bulk of Linux's share |
| Everything else the firmware reports as usable | Windows | Left in the firmware's memory map |
| First 1 MiB of guest 1 | Linux, remapped | Both OSes put real-mode core-startup code there, so Linux's first 1 MiB maps to private pages instead of identity |

EPT design:

- Four-level EPT, one per guest. Use 1 GiB pages where a range is uniform, and split down to 2 MiB and 4 KiB only at region edges and trapped pages.
- Memory types come from the firmware's MTRRs, read at boot: write-back for RAM, uncached for MMIO. With EPT on, the guest's PAT combines with the EPT type, so a guest's write-combining framebuffer still works.
- Guest writes to MTRRs are recorded, not applied.
- Each guest's IOMMU domain is built from the same region list as its EPT, so the CPU's view and the devices' DMA view always match.
- No overcommit, no ballooning, accessed and dirty flags off.

The split itself is an open question until the RAM size is known (see Risks and open questions).

## Platform virtualization

Windows is the platform owner: it runs the firmware's ACPI code and drives power, thermals and the TPM. Linux gets a synthetic platform with nothing in it that could disturb the real one.

### ACPI

- **Windows** sees the real tables, minus DMAR and HPET, which the VMM removes from the XSDT. Without DMAR, Windows never tries to drive the IOMMU. Devices it doesn't own are simply absent from PCI.
- **Linux** sees tables the VMM generates. FADT has the HW_REDUCED_ACPI flag, so there are no PM1 registers and no SCI. MADT lists all 20 x2APICs, and MCFG points at the filtered config window.
- Linux's DSDT holds one PCI root bridge whose `_CRS` windows cover the BARs of Linux's devices and the dGPU. [cloud-hypervisor](https://github.com/cloud-hypervisor/cloud-hypervisor) generates the same minimal set, and its ACPI code is a good reference.
- Another route to know about: Linux can run as a Jailhouse guest with no ACPI at all, configured from a setup_data block (`arch/x86/kernel/jailhouse.c`). It's worth reading even if it goes unused.

### PCI configuration space

In the ECAM window, each PCI function's config space is exactly one 4 KiB page, so EPT can filter it per function:

- **Owned function:** mapped read-only. Reads cost nothing; writes exit so the VMM can rewrite MSI programming and check BAR changes.
- **Hidden function:** not mapped. Reads return all ones (no device), and writes are dropped.
- **Shared bridge** (the dGPU's root port): fully trapped and shadowed per guest.

The legacy CF8/CFC ports go through the I/O bitmap with the same rules. Each passed-through device's MSI-X table page is trapped too.

### Interrupts

- The VMM owns the physical local APICs. Each guest gets a virtual x2APIC with APIC virtualization, so interrupt delivery and EOIs don't exit.
- IPIs exit on the ICR write and become posted interrupts on the target thread. With 1:1 pinning, vCPU m always lives on thread m, so this is a table lookup.
- Device MSIs go through VT-d interrupt remapping, and compatibility-format interrupts are blocked. An interrupt for the frozen guest is posted into its descriptor without a notification and delivered when it resumes.
- Windows' IOAPIC is virtualized. Its redirection entries become remapped interrupts; the IOAPIC carries the ACPI SCI and a few legacy lines. Linux has no IOAPIC: MSI and MSI-X only.
- VMX root runs with interrupts disabled; external interrupts arrive as VM exits.

### Time

- **TSC:** each guest sees host TSC plus its own offset, and the offset absorbs frozen time. Both guests use the TSC as their clock; Linux gets `tsc=reliable`.
- **LAPIC timer:** writes to TSC_DEADLINE exit, get translated through the offset, and arm the physical timer. A frozen guest's deadline is kept in software.
- **HPET:** hidden from both guests.
- **ACPI PM timer:** Windows' port is trapped and emulated from the TSC so it agrees with the offset. Linux has none.
- **Wall clock:** after a resume it lags by the frozen time. chrony on Arch and Windows Time correct it, and `hvctl` can ask for an immediate resync.

### Power and reset

- **Windows shutdown:** the VMM traps the PM1 control write. On an S5 request it asks Linux to shut down, waits, then performs the real power-off.
- **Linux shutdown or reboot:** parks or restarts guest 1 only.
- **Resets** through 0xCF9, the keyboard controller (0xFE written to port 0x64) and the FADT reset register are trapped for both guests.
- **Sleep and hibernation** are refused in v1. Turn off hibernation and Fast Startup in Windows; Fast Startup is a hibernation in disguise.
- **SMM:** firmware SMIs still run whichever guest is active, and the VMM can't see or stop them.

## Devices and VT-d

`hv.cfg` gives every PCI function exactly one owner, and VT-d enforces it. Each guest's devices sit in an IOMMU domain that maps only that guest's RAM.

| Device | Owner | Notes |
| --- | --- | --- |
| NVIDIA dGPU, all its functions | Windows by default; Linux on loan | Moves as one unit; see dGPU handoff |
| CPU root port above the dGPU | VMM, shadowed to both | Only the VMM resets the link |
| NVMe drive with Windows | Windows | |
| NVMe drive with Arch | Linux | Kernel and initramfs are also copied to the EFI partition |
| UHD 770 iGPU | Linux | Drives monitor 2; its stolen memory and OpRegion must be mapped (below) |
| PCH USB controller | Windows in v1, VMM in v2 | In v2 it becomes the VMM's keyboard and mouse source |
| Add-in PCIe USB card | Linux | Needed so each OS has its own USB controller |
| Ethernet | Linux | Can be swapped with Wi-Fi |
| Wi-Fi | Windows | |
| PCH HD Audio | Windows | Linux uses a USB audio device on its own card |
| TPM, SMBus, SPI, eSPI, PMC, thermal | Windows | The platform owner; Windows 11 needs the TPM |
| VT-d remapping units | VMM | Hidden from both guests |
| Debug serial port or USB debug port | VMM | See Debugging and testing |

The iGPU needs three things to work under Linux:

1. Its stolen memory (the BDSM register in config space) is mapped identity in Linux's EPT and listed as reserved in its e820.
2. The IGD OpRegion (the ASLS register) is mapped the same way; i915 reads its video tables from there.
3. In the BIOS, primary display is the dGPU and iGPU multi-monitor is on. The iGPU stays alive, but the firmware boots Windows on the dGPU.

VT-d setup:

- Use legacy mode (root table, context tables, second-level page tables); scalable mode buys nothing here. Program every remapping unit, including the iGPU's dedicated one.
- Domain 1 is Windows, domain 2 is Linux. The dGPU's context entry points at whichever domain owns it now.
- Interrupt remapping is on, with compatibility-format interrupts blocked.
- The VMM handles fault events and logs device, address and reason. An unexpected fault is the first sign of a wrong ownership map.

While a guest is frozen, its devices keep running. Its NVMe drive finishes queued commands, its NIC fills its receive rings and then drops packets, and their interrupts queue until it resumes.

IOMMU groups: devices behind a bridge without ACS can DMA to each other without the IOMMU seeing it. Between two cooperating OSes that's acceptable, but check the groups under Arch (`/sys/kernel/iommu_groups`) to know where the boundaries are.

## Display and input

Each monitor belongs to one OS, so a focus switch moves only the CPUs and the keyboard and mouse. No display ever changes hands. The frozen OS's monitor keeps showing its last frame, because scanout continues in hardware.

Wiring:

- Monitor 1: dGPU output, driven by Windows.
- Monitor 2: motherboard video output, iGPU, driven by Niri on Arch.
- BIOS: primary display set to the dGPU (PEG), iGPU multi-monitor enabled.
- While Linux borrows the dGPU, monitor 1 goes dark unless Niri extends onto it.

### Focus switch v1: no input code in the VMM

- Keyboard and mouse go through a two-port USB switch. One port goes to the PCH USB (Windows), the other to the add-in card (Linux).
- A global shortcut in each OS runs `hvctl focus`: a Niri keybind on Arch, and a small tray tool or AutoHotkey script on Windows.
- `hvctl` executes VMCALL directly from user mode. VMCALL always exits in a guest, and the VMM accepts the focus call from ring 3 because it's harmless.
- The user presses the shortcut, then the switch button. Crude, but it proves the whole CPU path before any USB work.

### Focus switch v2: the VMM owns input

- The VMM takes one USB controller and runs a minimal xHCI and HID driver for one keyboard and one mouse, polled at the mouse's own rate.
- It watches for a reserved key chord and forwards everything else to the focused guest through an emulated virtio-input device.
- Linux has virtio-input built in. Windows uses the vioinput driver from virtio-win.
- Cost: an xHCI driver plus one emulated virtio-pci device in the VMM.
- Catch: v2 needs one more USB controller than v1, because the VMM's controller can't also serve a guest. Count the controllers (`lspci | grep -i xhci`) and free PCIe slots first.

## dGPU handoff

Windows owns the dGPU; Linux borrows it with an explicit command, and nothing may be using it on the giving side. A handoff takes seconds, because the GPU is reset and the receiving driver starts it from scratch.

Why it can't be instant: the GPU's state (VRAM, firmware, command queues, GPU page tables) is opaque to the VMM. It can't be saved and restored like registers. Keeping both OSes live on one card needs NVIDIA vGPU, which only runs on data-center GPUs under hypervisors NVIDIA supports.

### Reset and restore

- At boot, before any driver touches it, the VMM snapshots the config space of every dGPU function and of its root port.
- Each handoff resets the card with a secondary bus reset from the root port's Bridge Control register. The VMM then waits for the link and for config space to answer.
- A reset clears BARs, the command register and Resizable BAR sizes. The VMM restores all three from the snapshot before the new owner sees the device.

### v1: guest agents remove and rescan

Lend to Linux (`hvctl gpu lend`, run on Windows):

1. The Windows agent checks that nothing is using the GPU, then removes every GPU function with `pnputil /remove-device`.
2. The agent makes a `GPU_RELEASE` hypercall. The VMM disables bus mastering, hides the functions from Windows, resets the card and restores its config.
3. The VMM points the dGPU's IOMMU context entry at Linux's domain and maps the BARs into Linux's EPT.
4. Focus moves to Linux, and the Linux agent writes 1 to `/sys/bus/pci/rescan`. The NVIDIA driver binds, and CUDA works.

Return to Windows (`hvctl gpu return`, run on Linux):

1. The Linux agent checks that no process holds `/dev/nvidia*` and stops nvidia-persistenced. It then writes 1 to each function's `remove` file in sysfs.
2. The agent makes the release hypercall. The VMM resets, restores, and moves the card back to Windows' domain and view.
3. Focus moves to Windows, and its agent runs `pnputil /scan-devices`. The driver loads, and monitor 1 comes back.

While the GPU is on loan, switching focus to Windows is refused, since Windows would come up with no display. `hvctl focus --force` overrides.

### v2: an emulated hot-plug slot

- In each guest's shadow of the root port, the VMM advertises hot-plug support: an attention button, a power controller and presence detection.
- Lending becomes an attention-button press on Windows' side, which runs Windows' own eject flow. On Linux's side it's a presence-detect event, and pciehp enumerates the card.
- This is the path Thunderbolt external GPUs take, so the drivers already expect it.
- Caveat: Windows only drives native PCIe hot-plug if the firmware's `_OSC` grants it control. Check this before building v2.

## Roadmap

Each gate leaves something usable on its own: a hardware report, a one-OS hypervisor, then the full two-OS system. Milestones are ordered, not dated.

### Phase A · Foundations

- **M1 · Kernel foundations** (done). Scope: IDT and exception handlers (#DF, NMI, #MC on the existing IST stacks), polled 16550 UART, physical frame allocator over the VMM pool in `boot_info`, VMM page tables, heap, panic path. Done so far: `kstatus_t`, KASAN/UBSAN, CMake presets, `-mgeneral-regs-only`, host tests, the EDK2 loader imported as `loader/HvBootPkg` (`make loader`), the IDT with serial exception reports (#DF, NMI and #MC on IST1–3), the polled 16550 UART on COM1 (115200 8N1, FIFOs on, interrupts masked), the panic path, HHDM conversion helpers, and the physical frame allocator: a first-fit bitmap over a 64 MiB VMM pool that hvboot reserves (`boot_info` v2), with a host stress test and a boot-time self-test; the VMM's four-level page tables (the same shape the EPT will take, in `src/mm/pagetable.[ch]`), which map the HHDM window (physical memory up to the top of the memory map or the framebuffer, with 1 GiB pages where CPUID reports them) and the kernel image, and replace the loader's identity map at boot, leaving page 0 unmapped; and a first-fit kernel heap (`src/mm/heap.[ch]`) carved out of the pool with a self-test. Exit test: a deliberate #PF prints decoded state on serial; the allocator survives a stress test.
- **M2 · Discovery and per-CPU state** (code complete). Scope: CPUID and VMX capability MSRs, ACPI parser (MADT, DMAR, MCFG, FADT), per-CPU GDT, TSS and stacks. Done: the VMX check and report on the boot CPU (`src/vmx/`). It checks the CPUID vendor and VMX bit, reads `IA32_FEATURE_CONTROL` without locking it, and reads each VMX capability MSR the CPU has (the TRUE ones when `IA32_VMX_BASIC` bit 55 says they exist). It then lists every VMX feature the design relies on as required or optional and fails the boot if a required one is missing. The decoder, including `vmx_ctl_value()`, which M3 uses to build each control field, is host-tested. The ACPI table walk (`src/acpi/`) reads the RSDP and the XSDT, or the RSDT on ACPI 1.0 firmware, checks their checksums and finds tables by signature. Four parsers read what the VMM needs: the MADT's usable processors, IOAPICs and local APIC address; the FADT's PM1 control blocks, PM timer, reset register, SCI and flags; the MCFG's ECAM windows; and the DMAR's remapping units, reserved memory regions and device scopes. The FADT parser handles every revision the same way. When an X_ field's address is nonzero, it ignores the 32-bit field the X_ field replaces, as ACPI requires. All four parsers are host-tested. The MADT test also runs against the target's real table. The kernel copies the parsed results into its heap and prints them on serial. It copies them because Windows may reuse the memory that holds the ACPI tables once it boots. A missing or malformed MADT or FADT fails the boot. A missing MCFG or DMAR is a warning, and a malformed one fails the boot. Per-CPU state is in `src/arch/percpu.[ch]`. Every usable processor gets a page-aligned area with its own GDT, TSS and IST stacks. The kernel numbers the areas in MADT order, and each CPU's GS base points at its own area. The kernel loads the boot CPU's area before it installs the IDT, then reads back GS base, the GDTR base and TR to check that the CPU uses that area. It also prepares the other processors' areas, which the APs load when they start in M3. If the MADT does not list the boot CPU, the boot fails. Exit test: the serial report lists 20 threads, the DMAR units and every VMX feature the design needs. The test passes in QEMU and has not run on the target yet.

**Gate 1 · the hardware can run this design.**

### Phase B · One guest

- **M3 · Boot-time takeover, one guest.** Scope: reserved memory, VMXON on every core via MP Services, identity EPT, INIT/SIPI. Exit test: Arch boots through GRUB under the VMM, then Windows boots and runs a game.
- **M4 · Protect the VMM.** Scope: VT-d DMA and interrupt remapping, DMAR hidden from the guest, VMM memory absent from EPT and IOMMU. Exit test: guest writes and device DMA into VMM memory fault and get logged; boots are unchanged.

**Gate 2 · one guest is stable for a week of daily use.**

### Phase C · Two guests

- **M5 · Second guest and world switch.** Scope: RAM split, PCI filter, synthetic ACPI, Linux direct boot, APIC and time virtualization, gang switch. Exit test: `hvctl` switches in under 1 ms; 1,000 switches with no crash and no time jump.
- **M6 · Devices for guest 1.** Scope: Arch's NVMe, iGPU, Ethernet and USB card passed through; one IOMMU domain per guest; queued interrupts for the frozen guest. Exit test: the Arch desktop on monitor 2 survives switches under disk and network load.
- **M7 · dGPU handoff v1.** Scope: agent-driven PCI remove and rescan, secondary bus reset, config restore, shadowed root port. Exit test: 50 round trips of a CUDA job on Arch and a game on Windows, with no reboot.

**Gate 3 · dual boot retired.**

### Phase D · Polish

- **M8 · v2 polish.** Scope: VMM-owned USB input with virtio-input and an in-VMM hotkey, emulated hot-plug slot, shutdown flow. Exit test: focus switches with no USB switch and no guest agent; background slices optional.

## Debugging and testing

Test each milestone in up to four places, in this order: host unit tests for pure logic, QEMU with KVM for fast iteration, Bochs for exact VM-entry diagnostics, then the real machine.

- **Host unit tests.** Hardware-independent code (parsers, allocators, page-table builders) is compiled into `tests/` with the system compiler and run under ASan and UBSan by `make test`.
- **QEMU with KVM, nested.** Run with `-enable-kvm -cpu host` and check `/sys/module/kvm_intel/parameters/nested`. For VT-d, add `-device intel-iommu,intremap=on` with `-machine q35,kernel-irqchip=split`. The README's `-cpu max` command uses QEMU's software CPU, which has no VMX at all.
- **Bochs.** It emulates VMX including EPT and says which VM-entry check failed. That's the fastest way past "VM entry failed: invalid guest state".
- **An in-tree entry checker.** Before VMLAUNCH, walk the SDM's guest-state and host-state checks in code and print the first one that fails. It pays for itself in M3.
- **Real machine.** Boot `hvboot.efi` from a USB stick first, so a broken VMM never blocks a normal boot.
- **Debug output.** The target board has no COM header, so serial reaches nobody there (it still works in QEMU). Every serial byte is also written to a log ring in RAM, which another PC reads live over PCIe DMA with a PCILeech FPGA in a free slot: `tools/hvlog_tail.py`. hvboot sends each of its messages (`LogPrint()`) to serial, the ring and the screen; the screen stops at `ExitBootServices()`, and the kernel paints over it. It needs nothing from the target, so the log stays readable after a hang. Fallbacks: the board's undocumented `COM_DEBUG` header may carry COM1's TX line, and the xHCI Debug Capability works over a USB 3 A-to-A debug cable.
- **Where a hung target is.** `hvlog_tail.py --nmi` sends the target's boot processor an NMI as an MSI write. Once the kernel has loaded its IDT, its NMI handler prints the exception report (RIP and the registers) to serial, and so to the ring, then halts. Before that, the firmware's own handler takes the NMI, writes nothing to the ring and may stop the boot. Firmware bugs are better reproduced in QEMU, with an OVMF built for the Microsoft ABI like vendor firmware (see Boot and bring-up).
- **Crash log that survives reset.** hvboot reserves the ring (1 MiB of text, at physical 8 GiB when it can) and passes it in `boot_info` v3; the kernel attaches and appends (`src/log/hvlog.[ch]`). A ring found intact at boot is kept, and its header marks where the new boot starts, so the previous run's tail stays readable (`hvlog_tail.py --prev`). Still to do: the VMM printing that tail before anything else.
- **Fatal exits.** On an unexpected exit, dump exit reason, qualification, guest RIP, CR3 and the instruction bytes to serial, then halt every core with an NMI.
- **Regression runs.** Script a switch storm (1,000 switches with disk, network and GPU load in both guests) and a GPU round-trip test. Run both after every change to the world switch or interrupt code.

For M3 to M5, use Arch as guest 0 through GRUB before trying Windows. A Linux guest 0 gives dmesg and a serial console while the CPU and memory paths settle.

## Risks and open questions

The biggest risk is interrupt virtualization: it is the largest body of code here, and its bugs show up as hangs rather than crashes.

| Risk | Why it hurts | Mitigation |
| --- | --- | --- |
| Interrupt virtualization (virtual APIC, IOAPIC, MSI and MSI-X rewriting) | Most code, hardest to debug | Build it with Arch as guest 0 first; log every remapping-table write |
| APIC virtualization features missing on the 12700K | Every interrupt and EOI exits; slower, but still correct | Read the VMX capability MSRs in M2; keep a plain event-injection fallback |
| VT-d posted interrupts missing on this client chipset, confirmed on the target (see open questions) | Device interrupts exit to the VMM before delivery | Remap to VMM vectors and post in software; measure the cost |
| Windows reacts badly to the dGPU disappearing | v1 handoff fails | Fall back to v2 hot-plug; last resort, lend only at boot |
| Firmware AML or SMM handlers assume one OS | Rare, hard-to-reproduce platform glitches | Linux never runs firmware AML; keep platform devices with Windows |
| Scope | This is a multi-year solo project | Each gate leaves something usable on its own |

Open questions to answer on the target machine (most take one command under Arch):

- [x] Does the board have a COM header? No: ASUS lists none for the TUF B760M-PLUS WIFI II. The manual's layout shows an undocumented `COM_DEBUG` header, which on other ASUS boards carries COM1's TX line. Logging uses the RAM ring over PCIe DMA instead (see Debugging and testing).
- [ ] VMX capabilities: unrestricted guest, VPID, 1 GiB EPT pages, virtual-interrupt delivery, posted interrupts, preemption timer. Read with `rdmsr` from msr-tools (0x480–0x48C, 0x491).
- [x] Does VT-d support posted interrupts (PI bit in the DMAR capability register)? No. On 2026-12-19, with VT-d enabled in firmware setup, Linux's log on the target showed two remapping units: `0xFED90000` for the iGPU (CAP `0x01C0000C40660462`, ECAP `0x29A00F0505E`) and `0xFED91000` for everything else (CAP `0x00D2008C40660462`, ECAP `0xF050DA`). CAP bit 59 (PI) is clear on both. Both have interrupt remapping with x2APIC (ECAP IR, EIM), queued invalidation, 2 MiB and 1 GiB second-level pages, 4-level tables (SAGAW) and a 39-bit address width.
- [ ] How much RAM is installed, and how should it split between the two OSes?
- [ ] How many USB controllers are there, and how many free PCIe slots for add-in cards?
- [ ] What do the IOMMU groups look like?
- [ ] Which NVIDIA card is it, how many PCI functions does it expose, and is Resizable BAR on?
- [ ] Does the firmware's `_OSC` grant native PCIe hot-plug to the OS (needed for v2 handoff)?