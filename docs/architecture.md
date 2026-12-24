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
| `tools/` | Host-side helpers; `hvlog_tail.py` reads the log ring over PCIe DMA |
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
2. hvboot reads `hv.cfg`: the RAM split, which device belongs to whom, and the Linux kernel, initramfs and command line.
3. hvboot allocates the VMM's memory and all of Linux's RAM as `EfiReservedMemoryType`, so neither the firmware nor Windows ever uses it. Part of Linux's RAM must sit below 4 GiB.
4. hvboot loads `vmm.elf`, linked in the higher half as today, along with `vmlinuz` and the initramfs, into that memory. It then builds the VMM's page tables and `boot_info`.
5. hvboot calls the VMM on the boot CPU through a trampoline that saves the caller's control registers, descriptor tables, selectors and segment bases, then switches to the VMM's CR3 and stack. The VMM runs VMXON and copies the saved state into a guest VMCS.
6. The VMM's VMLAUNCH resumes hvboot at the trampoline's resume label. From here on, hvboot and the firmware run as guest 0.
7. hvboot runs the same entry on every other core with `EFI_MP_SERVICES_PROTOCOL.StartupAllAPs`. Each core returns to the firmware's idle loop, now in VMX non-root mode.
8. hvboot returns `EFI_NOT_STARTED` to the boot manager, which then starts the next boot option, as UEFI 2.10 "Boot Manager Programming" says it does after a failed one. With hvboot first in BootOrder, the next option is Windows Boot Manager, or GRUB while M3 to M5 test with Arch. The OS calls ExitBootServices and starts its cores with INIT-SIPI-SIPI, which the VMM emulates.
9. On the first switch to guest 1, the VMM enters Linux's 64-bit entry point on vCPU 0. It first builds, inside Linux's RAM, the identity page table and GDT that the boot protocol requires.
10. Linux receives a filled `boot_params`: the e820 map, the command line, the initramfs location, and `acpi_rsdp_addr` pointing at the synthetic tables. Its other vCPUs wait for SIPI until Linux starts them.

`boot_info` v2, from M1, carries the VMM pool. The pool is the one contiguous block that hvboot reserves for the VMM, and the frame allocator manages it. Version 3 adds the debug log ring, which Debugging and testing describes. Version 4 keeps the layout and changes the entry contract. hvboot no longer calls `ExitBootServices()`. It calls the kernel on the boot CPU, then on each AP through MP Services, one CPU at a time on one shared stack. Version 5 keeps the layout again and changes the contract again. The kernel never returns. Its second argument is the physical address of `boot_caller_state_t`, the state the trampoline saved, and the kernel resumes the caller from it as guest 0. Once hvboot runs as guest 0 it stops writing the log ring, which guest 0's EPT leaves out with the rest of the VMM's memory. Later versions add the per-CPU list that maps processor numbers to APIC IDs, the reserved regions for Linux, the parsed config, and where the Linux images were loaded. hvboot allocates every block it hands over as `EfiReservedMemoryType`: the kernel, the page tables, `boot_info`, the stack, the pool and the ring. `boot_info`'s memory map names each block by address, so `boot_info` is the only record of what each block is. UEFI reserves the OS-defined memory types, 0x80000000 and up, for loaders, but hvboot can't use them. In `ExitBootServices()`, EDK2's DXE core indexes a per-type table with each map entry's type, behind a `Type < EfiMaxMemoryType` check. Firmware built for the Microsoft ABI makes that a signed comparison, so these types pass as negative numbers and the read page-faults. The target board's firmware does this. So does an OVMF built with EDK2's `CLANGPDB` toolchain, which reproduces the fault in QEMU.

Other projects have done steps 5 to 7 before. [MiniVisor](https://github.com/tandasat/MiniVisorPkg) and [SimpleVisor](https://github.com/ionescu007/SimpleVisor) both run as UEFI code and virtualize every processor before the OS boots. Read their per-core launch and INIT/SIPI handling before writing this one.

### Kernel entry contract

`src/boot_info.h` and the loader's `Include/BootInfo.h` hold the layouts. This is what the two sides agree on besides them:

- **Signature:** `kmain(boot_info, caller_phys)` in the System V AMD64 ABI. RDI holds the HHDM virtual address of `boot_info`. RSI holds the physical address of a `boot_caller_state_t`, which the firmware's identity map also maps.
- **Calls:** hvboot calls the entry on the boot CPU first, then on each AP through `EFI_MP_SERVICES_PROTOCOL.StartupAllAPs()`, with the same `boot_info`. Calls never overlap.
- **Return:** the kernel never returns. It puts the CPU in VMX root operation and resumes the caller as guest 0. VM entry loads the caller state, and the guest starts at `resume_rip` with RSP = `resume_rsp`, in `EnterKernel()`, which pops what it pushed and returns to hvboot. A kernel that fails halts that CPU instead.
- **Boot services** are still running. Nothing calls `ExitBootServices()` until the OS that the firmware boots next does, as guest 0.
- **CPU state:** interrupts are disabled, and the firmware's GDT and IDT are loaded. Every call runs on the same kernel stack, from its top, with RSP + 8 16-byte aligned.
- **CR3** points at the loader's page tables. They map `[0, MaxPhys)` both to itself and at `hhdm_offset`, and the kernel's PT_LOAD segments at their `p_vaddr`.
- **Addresses** stored in `boot_info` are physical.
- **The memory map** is the firmware's, taken before the first call. The firmware and hvboot still use what it lists as usable and bootloader-reclaimable.
- **Handed-over blocks** are the kernel, its page tables, `boot_info` and its memory map, the stack, the VMM pool and the log ring. All are `EfiReservedMemoryType` in the firmware's own map, and guest 0's EPT leaves them out.
- **The VMM pool** is the only memory the kernel allocates from.
- **The log ring** is already initialized, and the kernel keeps appending to it. Its address is 0 if the loader couldn't reserve one.
- **The kernel image** is ET_EXEC for EM_X86_64, linked at or above 0xFFFFFFFF80000000 (`-mcmodel=kernel`), with no relocations.

## CPU virtualization

Each guest has its own VMCS on every thread, 40 in total, and vCPU n always runs on hardware thread n. There is no scheduler. The only CPU decision the VMM makes is which guest the whole machine runs.

Pinning vCPU n to thread n lets both guests see the real topology, including which cores are P-cores and which are E-cores. The hybrid schedulers in Windows and Linux then work unmodified. A vCPU never migrates, so per-core facts such as CPUID leaf 0x1A stay true.

### World switch

1. A trigger sets the target guest and sends a switch IPI to all 20 threads. The trigger is an `hvctl` hypercall now and an in-VMM hotkey later. External-interrupt exiting forces an exit even when the guest has interrupts off.
2. Each thread saves the state the VMCS doesn't hold: the XSAVE area (x87, SSE, AVX), XCR0, the syscall MSRs (STAR, LSTAR, CSTAR, FMASK, KERNEL_GS_BASE), TSC_AUX, SPEC_CTRL, CR2, DR0 to DR3, DR6 and HWP_REQUEST.
3. Each thread records the TSC at freeze, loads the other guest's VMCS with VMPTRLD and restores that guest's saved state.
4. The incoming guest's TSC offset grows by the time it spent frozen, so its clock looks continuous.
5. All threads meet at a barrier, issue IBPB, then VMRESUME together.

All threads freeze and resume together on purpose. A partly frozen guest hits IPI and watchdog timeouts. Windows bugchecks with CLOCK_WATCHDOG_TIMEOUT when one processor stops responding. Each guest has its own VPID, so the TLB needs no flush.

The VMM itself never uses x87, SSE or AVX registers, because the build passes `-mgeneral-regs-only`. Exit handlers run on top of the guest's live FPU and SIMD state, and only the world switch saves and restores it.

### Exits the VMM handles

| Exit | Why it happens | Handling |
| --- | --- | --- |
| CPUID | Hide VMX, add hypervisor leaf 0x40000000, hide Thread Director from Linux | Pass through with masks |
| MSR access (bitmap) | MTRRs, TSC_DEADLINE, x2APIC ICR, feature control, VMX capability MSRs, package power MSRs | Virtualize; every other MSR passes through |
| I/O port (bitmap) | PCI ports CF8/CFC, ACPI PM1 control, PM timer, reset ports 0xCF9 and 0x64, debug UART | Filter or emulate |
| EPT violation | Hidden devices' config pages, VMM memory, emulated device registers | Emulate or deny |
| INIT, SIPI | Core startup in both guests | Emulate reset and real-mode entry; needs unrestricted guest |
| Triple fault | A guest crashed | Restart that guest only |
| VMCALL | `hvctl` and the guest agents | Hypercall API |
| External interrupt | Device interrupts, switch IPIs | Route to the right guest |
| XSETBV | Always exits | Validate, then execute |
| Preemption timer | Background slices, a v2 option | Drives the duty cycle |

HLT does not exit. An idle guest halts the real core, and its interrupts wake it as usual.

M3 and M4 handle the exits one guest needs, in `src/vmx/exit.c`. Everything else is fatal.

- **CPUID** passes through with VMX and SMX hidden. OSXSAVE and OSPKE follow the guest's CR4. Leaf 0x40000000 returns the signature `ElfKernelVMM`, and the rest of 0x40000000 to 0x4FFFFFFF returns zeros. The hypervisor-present bit, CPUID.1:ECX[31], stays clear, so guest 0 looks like bare metal and no OS reads those leaves. Tools that check the bit first, such as `systemd-detect-virt`, therefore report no hypervisor. `cpuid -1 -l 0x40000000` asks for the leaf directly and shows the signature. hvboot reads leaf 0x40000000 to refuse to start twice.
- **MOV to CR0** exits only when it changes a bit VMX fixes, such as NE. The VMM emulates the write, including entering and leaving IA-32e mode when PG changes, and the guest reads its own value from the read shadow. `src/vmx/emulate.c` decides what the write does, including when it raises #GP, and `tests/test_vmx_emulate.c` tests it. Turning on 32-bit PAE paging this way is fatal, since the VMM does not load PDPTEs. **MOV to CR4** exits only for VMXE or a bit the CPU doesn't support, and gets #GP, as on a CPU without VMX.
- **XSETBV** is checked against the XCR0 rules and CPUID leaf 0xD, then executed. **INVD** runs as WBINVD. **GETSEC**, the VMX instructions and VMFUNC get #UD.
- **WRMSR to the x2APIC ICR** exits, so every IPI a guest sends in x2APIC mode costs one exit. The VMM runs the write for the guest, and a value the CPU refuses gives the guest its #GP. INIT and SIPI are the exception, and the reason for the trap.
- **INIT and SIPI.** The CPU discards a SIPI unless its target already waits for one (SDM Vol. 3C, "Other Causes of VM Exits"). Under a VMM the target gets there only by handling the INIT exit and resuming, and on Intel CPUs Linux sends both SIPIs within about 20 µs of the INIT (`smp_set_init_udelay()` in `arch/x86/kernel/smpboot.c`). No handler can promise to be that fast. So the sender's exit posts the INIT and then the vector in the target's per-CPU area, and sends only the INIT for real, as a doorbell. The target takes the INIT exit, waits in the VMM until the vector is there, applies the INIT reset state and starts in real mode at the vector's page. The start line in the log says which APIC mode the sender was in and how many TSC ticks the INIT took to arrive. `src/vmx/startup.c` holds the states, and `tests/test_vmx_startup.c` runs them through every order of the two processors' steps.
  - The doorbell relies on the CPU holding an INIT that arrives in VMX root operation until the next VM entry. The SDM only says such an INIT is blocked. So each AP sends itself one before VMLAUNCH, and its first exit reports whether it was held. All 19 APs of the target held it.
  - A processor that isn't under the VMM yet, or that an INIT the VMM didn't trap left in the CPU's wait-for-SIPI state, gets a real SIPI.
  - In xAPIC mode the ICR is memory, so M4 traps the whole xAPIC page. "EPT violation on the xAPIC page" below describes how. An INIT or SIPI from there takes the same path as one from the x2APIC ICR. One with a logical destination is the exception and goes straight to the hardware.
  - INIT does not reset the target's local APIC, as it would on bare metal.
  - INIT on the boot processor, and a guest triple fault, reset the machine through the FADT reset register or port 0xCF9.
- **EPT violation on the xAPIC page.** Without a DMAR, Linux and Windows both use xAPIC mode, so guest 0's EPT leaves this page out and every access to it exits. The VMM reads the instruction through the guest's own page tables, does the read or write on this processor's real APIC, and skips the instruction. `src/vmx/insn.c` decodes only 32-bit MOVs, the way an OS reads and writes APIC registers. At the first access it can't decode, the VMM maps the page for good and prints a WARNING with the bytes. The guest then runs as it did under M3, where a SIPI that follows its INIT too soon is lost. Each EOI and IPI in xAPIC mode costs an exit until M5 virtualizes the APIC.
- **Any other EPT violation** is guest 0 touching memory it may not: the VMM's blocks, a VT-d unit's registers, or an address past the EPT's limit. The VMM logs the processor, the access, the guest-physical address and RIP, and injects #GP. It stays fatal if the access came from delivering an event, which the #GP would lose. An EPT misconfiguration is a bug in the EPT builder and is fatal too.
- **The VMX-preemption timer** runs on the boot processor only. Its exit polls the VT-d units for blocked DMA, as Devices and VT-d describes.
- **NMIs** do not exit. One that arrives while the CPU is in VMX root operation goes to the VMM's handler, which marks it pending, and the exit injects it on the way back to the guest. If the guest blocks NMIs at that moment, or the NMI arrives after that last check and before the VMRESUME, it waits until a later exit, which is a known gap.
- The MSR bitmap has one bit set, for writes to the x2APIC ICR, and there is no I/O bitmap. Every other MSR and every port passes through, MTRR writes and resets included. The table above is the plan for M5 and later.

### CPU state shared across threads

- **Thread Director, or HFI.** Its feedback table pointer is package-wide. Give it to Windows, whose scheduler uses it, and clear CPUID.06H:EAX bit 19 for Linux.
- **Package power and thermal MSRs.** These hold the RAPL limits and the package thermal interrupt. Windows writes them, and Linux reads them.
- **Microcode.** Keep it current through BIOS updates or load it in hvboot. In VMX non-root operation the CPU ignores writes to the microcode load MSR, 0x79, so no guest can load microcode, Arch's early initramfs microcode included (SDM Vol. 3C, "Changes to Instruction Behavior in VMX Non-Root Operation").

### Background guest, a v2 option

A fully frozen guest stops its downloads and servers. To keep the all-or-nothing rule, the VMM can run the background guest on every core for a short slice at a low duty cycle, timed by the preemption timer. Timers and networking keep running slowly, and the foreground loses the same share of CPU time.

## Memory

RAM is split statically, and each guest's guest-physical addresses equal host-physical addresses across its own share. That identity mapping keeps device DMA addresses correct with no translation. It also means the boot-time takeover needs no remapping, since the firmware already uses real addresses.

| Region | Owner | Where it comes from |
| --- | --- | --- |
| VMM image, heap, VMCSs, EPT and VT-d tables | VMM | Reserved by hvboot; mapped in neither guest's EPT nor any IOMMU domain |
| Log ring | VMM | Reserved by hvboot; in neither guest's EPT. The log reader's IOMMU domain maps it read-only, and no other domain maps it |
| Linux RAM below 4 GiB | Linux | Reserved by hvboot; DMA32 buffers and boot structures need it |
| Linux RAM above 4 GiB | Linux | Reserved by hvboot; the bulk of Linux's share |
| Everything else the firmware reports as usable | Windows | Left in the firmware's memory map |
| First 1 MiB of guest 1 | Linux, remapped | Both OSes put real-mode core-startup code there, so Linux's first 1 MiB maps to private pages instead of identity |

EPT design:

- Four-level EPT, one per guest. Use 1 GiB pages where a range is uniform, and split down to 2 MiB and 4 KiB only at region edges and trapped pages.
- Memory types come from the firmware's MTRRs, read at boot: write-back for RAM, uncached for MMIO. With EPT on, the guest's PAT combines with the EPT type, so a guest's write-combining framebuffer still works.
- The VMM records guest writes to MTRRs and does not apply them. In M3 they still reach the hardware. With EPT on, the EPT memory type takes the MTRR type's place for guest accesses, so such a write changes only the VMM's own accesses.
- The VMM builds each guest's IOMMU domain from the same region list as its EPT, so the CPU's view and the devices' DMA view always match. For guest 0 that list is `phys_holes_t` in `src/mm/holes.h`: the blocks hvboot handed over and every VT-d unit's registers. The domain also leaves out the interrupt range at `0xFEE00000`, which VT-d entries must not map.
- There is no overcommit and no ballooning, and the accessed and dirty flags are off.

The split stays undecided until the RAM size is known. Risks and open questions tracks it.

## Platform virtualization

Windows is the platform owner. It runs the firmware's ACPI code and drives power, thermals and the TPM. Linux gets a synthetic platform that gives it no access to the real ACPI hardware.

### ACPI

- **Windows** sees the real tables, minus DMAR and HPET. Without DMAR, Windows never tries to drive the IOMMU. Devices it doesn't own are absent from PCI.
  - The VMM hides the DMAR by renaming it to `XMAR` in place and correcting its checksum, as Xen does. Removing its XSDT entry would move the other entries, and the firmware may still add to that list. The HPET stays visible until time virtualization needs it hidden.
- **Linux** sees tables the VMM generates. The FADT has the HW_REDUCED_ACPI flag, so there are no PM1 registers and no SCI. The MADT lists all 20 x2APICs, and the MCFG points at the filtered config window.
- Linux's DSDT holds one PCI root bridge whose `_CRS` windows cover the BARs of Linux's devices and the dGPU. [cloud-hypervisor](https://github.com/cloud-hypervisor/cloud-hypervisor) generates the same minimal set, and its ACPI code is a good reference.
- Linux can also run as a Jailhouse guest with no ACPI at all, configured from a setup_data block in `arch/x86/kernel/jailhouse.c`. Read that code even if the design doesn't use it.

### PCI configuration space

In the ECAM window, each PCI function's config space is exactly one 4 KiB page, so EPT can filter it per function:

- **Owned function:** mapped read-only. Reads don't exit. Writes exit, so the VMM can rewrite MSI programming and check BAR changes.
- **Hidden function:** not mapped. Reads return all ones, which means no device, and the VMM drops writes.
- **Shared bridge:** the dGPU's root port. The VMM traps every access to it and shadows it per guest.

The legacy CF8/CFC ports go through the I/O bitmap with the same rules. The VMM also traps each passed-through device's MSI-X table page.

### Interrupts

- The VMM owns the physical local APICs. Each guest gets a virtual x2APIC with APIC virtualization, so interrupt delivery and EOIs don't exit.
- IPIs exit on the ICR write and become posted interrupts on the target thread. With 1:1 pinning, vCPU m always runs on thread m, so this is a table lookup. M3 already traps the write and forwards it, and INIT and SIPI already go through memory instead of the hardware, as Exits the VMM handles describes.
- Device MSIs go through VT-d interrupt remapping, and the VMM blocks compatibility-format interrupts. The VMM posts an interrupt for the frozen guest into its descriptor without a notification, and the guest receives it when it resumes.
- The VMM virtualizes Windows' IOAPIC. Its redirection entries become remapped interrupts, and the IOAPIC carries the ACPI SCI and a few legacy lines. Linux has no IOAPIC and uses only MSI and MSI-X.
- VMX root runs with interrupts disabled, and external interrupts arrive as VM exits.

### Time

- **TSC:** each guest sees the host TSC plus its own offset, and the offset grows by the time the guest spent frozen. Both guests use the TSC as their clock, and Linux gets `tsc=reliable`.
- **LAPIC timer:** writes to TSC_DEADLINE exit, and the VMM translates them through the offset and arms the physical timer. The VMM keeps a frozen guest's deadline in software.
- **HPET:** the VMM hides it from both guests.
- **ACPI PM timer:** the VMM traps Windows' port and emulates it from the TSC, so it agrees with the offset. Linux has no PM timer.
- **Wall clock:** after a resume it lags by the frozen time. chrony on Arch and Windows Time correct it, and `hvctl` can ask for an immediate resync.

### Power and reset

- **Windows shutdown:** the VMM traps the PM1 control write. On an S5 request it asks Linux to shut down, waits, then performs the real power-off.
- **Linux shutdown or reboot:** the VMM parks or restarts guest 1 only.
- **Resets.** The VMM traps resets from both guests through 0xCF9, through the keyboard controller when a guest writes 0xFE to port 0x64, and through the FADT reset register.
- **Sleep and hibernation.** The VMM refuses both in v1. Turn off hibernation and Fast Startup in Windows, because Fast Startup hibernates the Windows kernel at shutdown.
- **SMM:** firmware SMIs still run while either guest is active, and the VMM can't see or stop them.

## Devices and VT-d

`hv.cfg` gives every PCI function exactly one owner, and VT-d enforces it. Each guest's devices are in an IOMMU domain that maps only that guest's RAM.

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
| PCILeech FPGA, the log reader, at `07:00.0` | VMM | Hidden from both guests by M5's PCI filter. Its own domain lets it read the log ring, as described below. `hv.cfg` can give it to a guest later |
| Debug serial port or USB debug port | VMM | See Debugging and testing |

The iGPU needs three things to work under Linux:

1. The VMM identity-maps the iGPU's stolen memory, which the BDSM config register locates, in Linux's EPT, and lists it as reserved in Linux's e820.
2. The VMM maps the IGD OpRegion, which the ASLS register locates, the same way. i915 reads its video tables from there.
3. In the BIOS, the primary display is the dGPU and iGPU multi-monitor is on. The iGPU stays enabled, but the firmware boots Windows on the dGPU.

VT-d setup:

- Use legacy mode, with a root table, context tables and second-level page tables. Scalable mode adds nothing this design needs. Program every remapping unit, including the iGPU's dedicated one.
- M4 puts every function of every bus in domain 1, guest 0's, except the log reader. All units share one root table. Every bus shares one context table, except the log reader's bus, which has its own. The tables never change after boot, so M4 invalidates through registers and leaves queued invalidation off. The target's units don't look in the CPU's caches when they read the tables, so the VMM runs WBINVD once after it builds them.
- The VMM turns on each unit before it launches guest 0. The log shows the GSTS register each unit was found with. If firmware left DMA remapping, interrupt remapping or queued invalidation on, the VMM turns it off and prints a warning. Such firmware may also access the unit later, and the VMM denies that access. If the warning appears on the target, turn off the IOMMU's pre-boot protection in firmware setup.
- Domain 1 is Windows, domain 2 is the log reader, and domain 3 is Linux. The dGPU's context entry points at whichever domain owns it now.
- The log reader is the one device that may reach VMM memory, and only the log ring, and only to read it. So the second PC can follow the log while a guest runs, and a fault in the card or a wrong command on that PC can't write to the VMM. The CMake setting `LOG_READER` holds the card's PCI address, `07:00.0` by default, until `hv.cfg` exists. Check it after you add or move a card, because PCI bus numbers can change. If it names the wrong device, that device can read the log, and the card's reads are blocked and logged.
- Until M5's PCI filter hides the card, guest 0 loads its NVMe driver for it, so domain 2 also maps what domain 1 maps. Guest 0 could then have the card copy the log into its own memory, but not change the log. After M5 the domain holds only the ring, and the VMM has to turn on the card's bus mastering itself.
- Interrupt remapping is on, and the VMM blocks compatibility-format interrupts. M5 builds this, since every MSI, MSI-X and IOAPIC entry has to be rewritten first, with M5's traps. Until then a device can still send any interrupt message, an NMI or INIT included, to any processor.
- The VMM logs the device, address and reason of each blocked DMA. An unexpected fault is the first sign of a wrong ownership map. The boot processor polls the units from a VMX-preemption timer exit, and the fault interrupt stays masked. The timer fires after about 0.3 s, not counting the time that processor spends in a deep idle state. On the target an idle CPU 0 spends most of its time in C8 and C10, so a report can come seconds late. A target unit has one fault record, so of several faults between two polls it keeps the first, and the log says when others were lost. A repeat of the last source and reason is printed only when its count reaches a power of two, so a device that faults forever can't fill the log ring.

While a guest is frozen, its devices keep running. Its NVMe drive finishes queued commands, and its NIC fills its receive rings and then drops packets. Their interrupts queue until the guest resumes.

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
- A global shortcut in each OS runs `hvctl focus`: a Niri keybind on Arch, and a small tray tool or AutoHotkey script on Windows.
- `hvctl` executes VMCALL from user mode. VMCALL always exits in a guest, and the VMM accepts the focus call from ring 3 because it's harmless.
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

- **M5, second guest and world switch.** Scope: RAM split, PCI filter, synthetic ACPI, Linux direct boot, APIC and time virtualization, VT-d interrupt remapping, gang switch. In the exit test, `hvctl` switches in under 1 ms, and 1,000 switches run with no crash and no time jump.
- **M6, devices for guest 1.** Scope: Arch's NVMe, iGPU, Ethernet and USB card passed through; one IOMMU domain per guest; queued interrupts for the frozen guest. In the exit test, the Arch desktop on monitor 2 keeps working through switches under disk and network load.
- **M7, dGPU handoff v1.** Scope: agent-driven PCI remove and rescan, secondary bus reset, config restore, shadowed root port. In the exit test, a CUDA job on Arch and a game on Windows make 50 round trips with no reboot.

**Gate 3.** The machine no longer needs dual boot.

### Phase D, polish

- **M8, v2 polish.** Scope: VMM-owned USB input with virtio-input and an in-VMM hotkey, the emulated hot-plug slot, the shutdown flow. In the exit test, focus switches with no USB switch and no guest agent. Background slices are optional.

## Debugging and testing

Test each milestone in up to four places, in this order: host unit tests for pure logic, QEMU with KVM for fast iteration, Bochs for exact VM-entry diagnostics, then the real machine.

- **Host unit tests.** Hardware-independent code, such as parsers, allocators and page-table builders, compiles into `tests/` with the system compiler. `make test` runs it under ASan and UBSan.
- **QEMU with KVM, nested.** Run with `-enable-kvm -cpu host` and check `/sys/module/kvm_intel/parameters/nested`. Since M4 every boot needs a DMAR, so add `-device intel-iommu,intremap=on` with `-machine q35,kernel-irqchip=split`. QEMU's software CPU, TCG, has no VMX at all.
- **Bochs.** It emulates VMX, including EPT, and says which VM-entry check failed. That makes it the fastest way to find the cause of "VM entry failed: invalid guest state".
- **An in-tree entry checker.** `src/vmx/entry_check.[ch]` walks the SDM's control, host-state and guest-state checks over the current VMCS and names the first one that fails, with its SDM section, field and value. The VMM runs it before each VMLAUNCH and prints a failure as a warning, and again when VM entry fails. A control it has no rules for counts as a failure, so nothing passes unchecked. It is host-tested against the target's and nested KVM's capability MSRs.
- **Real machine.** Boot `hvboot.efi` from a USB stick first, so a broken VMM never blocks a normal boot.
- **Debug output.** The target board has no COM header, so on the target serial output reaches nobody. It still works in QEMU. hvboot and the kernel also write every serial byte to a log ring in RAM. Another PC reads the ring live over PCIe DMA, with a PCILeech FPGA in a free slot and `tools/hvlog_tail.py`. The FPGA's firmware presents it as an NVMe drive, at `07:00.0` on the target, so don't pick a guest's drive by PCI class. hvboot's `LogPrint()` sends each message to serial, the ring and the screen. hvboot no longer calls `ExitBootServices()`, so its messages stay on screen, and the kernel does not draw. Once hvboot runs as guest 0 its messages go to serial and the screen only. Reading the ring needs nothing from the target's CPUs, but it does need VT-d to let the reads through. The VMM maps the ring read-only for the card that `LOG_READER` names, as Devices and VT-d describes. If the reader stops at the `[vtd]` lines and the log shows its reads as blocked DMA, `LOG_READER` names another address. Until you fix that, leave the reader running and reset the target. The reset turns VT-d off, and the reader then prints what it missed, as long as it gets a read in before the VMM starts again. There are two fallbacks: the board's undocumented `COM_DEBUG` header may carry COM1's TX line, and the xHCI Debug Capability works over a USB 3 A-to-A debug cable.
- **Where a hung target is.** `hvlog_tail.py --nmi` sends the target's boot processor an NMI as an MSI write. Once the kernel has loaded its IDT, its NMI handler prints the exception report, with RIP and the registers, to serial and so to the ring, then halts. Once the boot processor runs guest 0, the VMM no longer sees such an NMI, since NMIs do not exit. The guest's handler takes it, unless it lands while the VMM handles an exit. Before the kernel loads its IDT, the firmware's own handler takes the NMI, writes nothing to the ring and can stop the boot. Reproduce firmware bugs in QEMU instead, with an OVMF built for the Microsoft ABI like vendor firmware. Boot and bring-up explains why.
- **Crash log that survives reset.** hvboot reserves the ring, 1 MiB of text at physical 8 GiB when it can, and passes it in `boot_info` v3. The kernel attaches to the ring and appends to it, in `src/log/hvlog.[ch]`. When hvboot finds an intact ring at boot, it keeps the text and marks in the header where the new boot starts. `hvlog_tail.py --prev` then reads the previous run's tail. The VMM does not yet print that tail before anything else.
- **Fatal exits.** On an unexpected exit, dump the exit reason, the qualification, the guest RIP, CR3 and the instruction bytes to serial, then halt every core with an NMI. M3 dumps the exit reason, the qualification, the guest's RIP, RSP, RFLAGS, CR0, CR3, CR4, EFER and CS, then halts only the core that took the exit.
- **Regression runs.** Script a switch stress test of 1,000 switches with disk, network and GPU load in both guests. Also script a GPU round-trip test. Run both after every change to the world switch or interrupt code.

For M3 to M5, use Arch as guest 0 through GRUB before trying Windows. A Linux guest 0 gives dmesg and a serial console while the CPU and memory code is still unstable.

## Risks and open questions

The biggest risk is interrupt virtualization. It is the largest body of code here, and its bugs show up as hangs rather than crashes.

| Risk | Why it hurts | Mitigation |
| --- | --- | --- |
| Interrupt virtualization: virtual APIC, IOAPIC, MSI and MSI-X rewriting | Most code, hardest to debug | Build it with Arch as guest 0 first; log every remapping-table write |
| VT-d posted interrupts missing on this client chipset, as the open questions confirm for the target | Device interrupts exit to the VMM before delivery | Remap to VMM vectors and post in software; measure the cost |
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
- [ ] How much RAM is installed, and how should it split between the two OSes?
- [ ] How many USB controllers are there, and how many free PCIe slots for add-in cards?
- [x] What do the IOMMU groups look like? Linux without the VMM, on 2026-12-24 with Intel VMD off, gave the iGPU, each NVMe drive and the PCILeech card a group of its own, and put the dGPU's two functions in another. With VMD on, every drive shared VMD's group, which the risk table describes.
- [ ] Which NVIDIA card is it, how many PCI functions does it expose, and is Resizable BAR on?
- [ ] Does the firmware's `_OSC` grant native PCIe hot-plug to the OS, which the v2 handoff needs?
