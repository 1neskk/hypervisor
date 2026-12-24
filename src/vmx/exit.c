#include "vmx/exit.h"
#include "arch/apic.h"
#include "arch/clock.h"
#include "arch/cpuid.h"
#include "arch/cr.h"
#include "arch/idt.h"
#include "arch/msr.h"
#include "arch/percpu.h"
#include "arch/reset.h"
#include "arch/tsc.h"
#include "boot_info.h"
#include "console.h"
#include "guest/guest1.h"
#include "guest/guest1_policy.h"
#include "guest/hypercall.h"
#include "guest/interrupt.h"
#include "guest/ioapic.h"
#include "guest/mmio.h"
#include "guest/ports.h"
#include "guest/switch.h"
#include "guest/trap.h"
#include "guest/vcpu.h"
#include "guest/watch.h"
#include "mm/hhdm.h"
#include "pci/filter.h"
#include "panic.h"
#include "serial.h"
#include "vmx/caps.h"
#include "vmx/emulate.h"
#include "vmx/instr.h"
#include "vmx/startup.h"
#include "vmx/vmcs.h"
#include "vmx/vmm.h"
#include "vtd/vtd.h"

// Any exit without a handler is a bug and halts. Print only on paths a running
// guest rarely takes.

typedef void exit_handler_fn(guest_regs_t *regs);

uint64_t guest_gpr(const guest_regs_t *regs, uint32_t gpr) {
    return gpr == GPR_RSP ? vmcs_read(VMCS_GUEST_RSP) : regs->gpr[gpr];
}

void set_guest_gpr(guest_regs_t *regs, uint32_t gpr, uint64_t value) {
    if (gpr == GPR_RSP) {
        vmcs_write(VMCS_GUEST_RSP, value);
    } else {
        regs->gpr[gpr] = value;
    }
}

// Blocking by STI or MOV SS ends with the instruction this skips.
// SDM Vol. 3C, "Guest Non-Register State"
void skip_bytes(uint64_t length) {
    vmcs_write(VMCS_GUEST_RIP, vmcs_read(VMCS_GUEST_RIP) + length);
    uint64_t blocking = vmcs_read(VMCS_GUEST_INTERRUPTIBILITY);
    if (blocking & (VMX_INTERRUPTIBILITY_STI | VMX_INTERRUPTIBILITY_MOV_SS)) {
        vmcs_write(VMCS_GUEST_INTERRUPTIBILITY,
                   blocking & ~(uint64_t)(VMX_INTERRUPTIBILITY_STI | VMX_INTERRUPTIBILITY_MOV_SS));
    }
}

// Not for EPT violations, which don't report a length.
static void skip_instruction(void) {
    skip_bytes(vmcs_read(VMCS_EXIT_INSTR_LENGTH));
}

// The next VM entry delivers the exception as if the instruction had raised it,
// so RIP stays on the instruction. SDM Vol. 3C, "Event Injection"
static void inject_exception(uint8_t vector, bool has_error, uint32_t error) {
    uint32_t info = hw_exception_info(vector, has_error, vmcs_read(VMCS_GUEST_CR0));
    if (info & VMX_INTR_INFO_ERROR_CODE) {
        vmcs_write(VMCS_ENTRY_EXCEPTION_ERROR, error);
    }
    vmcs_write(VMCS_ENTRY_INTR_INFO, info);
}

static void inject_gp(void) {
    inject_exception(VECTOR_GP, true, 0);
}

static void inject_ud(void) {
    inject_exception(VECTOR_UD, false, 0);
}

static void put_this_cpu(void) {
    puts("[vmx] processor ");
    putdec(this_cpu()->index);
    puts(": ");
}

static void report_guest(void) {
    kv("[vmx] guest RIP    ", vmcs_read(VMCS_GUEST_RIP));
    kv("[vmx] guest RSP    ", vmcs_read(VMCS_GUEST_RSP));
    kv("[vmx] guest RFLAGS ", vmcs_read(VMCS_GUEST_RFLAGS));
    kv("[vmx] guest CR0    ", vmcs_read(VMCS_GUEST_CR0));
    kv("[vmx] guest CR3    ", vmcs_read(VMCS_GUEST_CR3));
    kv("[vmx] guest CR4    ", vmcs_read(VMCS_GUEST_CR4));
    kv("[vmx] guest EFER   ", vmcs_read(VMCS_GUEST_EFER));
    kv("[vmx] guest CS     ", vmcs_read(VMCS_GUEST_CS_SEL));
    kv("[vmx] guest CS base", vmcs_read(VMCS_GUEST_CS_BASE));
    kv("[vmx] activity     ", vmcs_read(VMCS_GUEST_ACTIVITY));
}

// Ends the guest. Guest 0's end is the whole machine's.
static void end_guest(const char *what) {
    if (this_vcpu()->guest->id != GUEST_1) {
        panic(what);
    }
    console_unlock();
    guest1_stop(what);
}

// For what only a bug in the VMM or a broken guest causes.
static void fatal_exit(const char *what, uint32_t reason) {
    console_lock();
    puts("[vmx] ERROR: ");
    put_this_cpu();
    puts(what);
    puts("\n");
    kv("[vmx] exit reason  ", reason);
    kv("[vmx] qualification", vmcs_read(VMCS_EXIT_QUALIFICATION));
    report_guest();
    end_guest("unhandled VM exit");
}

// The CPU's answers as guest_cpuid() changes them, except the VMM's own leaves,
// 40000000H-4FFFFFFFH, which no Intel CPU defines. hvboot reads those.
// SDM Vol. 2A, "CPUID—CPU Identification"
static void exit_cpuid(guest_regs_t *regs) {
    uint32_t leaf = (uint32_t)regs->gpr[GPR_RAX];
    uint32_t subleaf = (uint32_t)regs->gpr[GPR_RCX];
    cpuid_regs_t out;

    if (leaf == VMM_CPUID_LEAF) {
        out = (cpuid_regs_t){
            .eax = VMM_CPUID_LEAF,
            .ebx = VMM_CPUID_SIGNATURE_EBX,
            .ecx = VMM_CPUID_SIGNATURE_ECX,
            .edx = VMM_CPUID_SIGNATURE_EDX,
        };
    } else if (leaf >= CPUID_LEAF_HYPERVISOR_FIRST && leaf <= CPUID_LEAF_HYPERVISOR_LAST) {
        out = (cpuid_regs_t){0};
    } else {
        out = guest_cpuid(leaf, subleaf, vmcs_read(VMCS_GUEST_CR4), cpuid(leaf, subleaf));
        if (this_vcpu()->guest->id == GUEST_1) {
            out = guest1_cpuid(leaf, subleaf, out, clock_rates()->tsc_hz);
        }
    }

    // A 32-bit result written to a 64-bit register clears its upper half.
    regs->gpr[GPR_RAX] = out.eax;
    regs->gpr[GPR_RBX] = out.ebx;
    regs->gpr[GPR_RCX] = out.ecx;
    regs->gpr[GPR_RDX] = out.edx;
    skip_instruction();
}

// Exits on a change to CR0.NE, which VMX operation needs set, so the VMM owns it.
// The guest reads its own NE from the read shadow. False after injecting #GP.
static bool write_guest_cr0(uint64_t operand) {
    const vmx_caps_t *caps = vmm_caps();
    guest_mode_t guest = {
        .cr0 = vmcs_read(VMCS_GUEST_CR0),
        .cr4 = vmcs_read(VMCS_GUEST_CR4),
        .efer = vmcs_read(VMCS_GUEST_EFER),
        .cs_ar = (uint32_t)vmcs_read(VMCS_GUEST_CS_AR),
    };
    guest_cr0_t after;

    switch (guest_write_cr0(&guest, operand, &after)) {
    case CR0_WRITE_DONE:
        break;
    case CR0_WRITE_GP:
        inject_gp();
        return false;
    case CR0_WRITE_PAE_PAGING:
        fatal_exit("a MOV to CR0 that exited turned on 32-bit PAE paging, which the VMM does not emulate",
                   VMX_EXIT_CR_ACCESS);
        return false;
    }

    uint64_t entry = vmcs_read(VMCS_ENTRY_CONTROLS) & ~(uint64_t)VMX_ENTRY_IA32E_MODE_GUEST;
    if (after.efer & IA32_EFER_LMA) {
        entry |= VMX_ENTRY_IA32E_MODE_GUEST;
    }

    // PE and PG are the guest's under unrestricted guest. Every other bit VMX
    // fixes is forced, and the guest sees its own value of it.
    uint64_t fixed0 = caps->cr0_fixed0 & ~(CR0_PE | CR0_PG);
    vmcs_write(VMCS_GUEST_CR0, vmx_cr_value(after.cr0, fixed0, caps->cr0_fixed1));
    vmcs_write(VMCS_CR0_READ_SHADOW, after.cr0);
    load_cr0_cache_bits(after.cr0);
    vmcs_write(VMCS_GUEST_EFER, after.efer);
    vmcs_write(VMCS_ENTRY_CONTROLS, entry);
    if (after.flush_tlb) {
        vmm_flush_guest_tlb();
    }
    return true;
}

// Only a write that changes a bit the VMM owns exits: CR0.NE, CR4.VMXE and the
// CR4 bits VMX operation forbids. The CR4 changes raise #GP on bare metal too.
static void exit_cr_access(guest_regs_t *regs) {
    uint64_t qualification = vmcs_read(VMCS_EXIT_QUALIFICATION);
    uint32_t cr = qualification & VMX_CR_QUAL_CR_MASK;
    uint32_t type = (qualification & VMX_CR_QUAL_TYPE_MASK) >> VMX_CR_QUAL_TYPE_SHIFT;
    uint32_t gpr = (qualification & VMX_CR_QUAL_GPR_MASK) >> VMX_CR_QUAL_GPR_SHIFT;

    if (type == VMX_CR_ACCESS_MOV_TO && cr == 0) {
        if (write_guest_cr0(guest_gpr(regs, gpr))) {
            skip_instruction();
        }
        return;
    }
    if (type == VMX_CR_ACCESS_MOV_TO && cr == 4) {
        inject_gp();
        return;
    }
    fatal_exit("unexpected control-register access", VMX_EXIT_CR_ACCESS);
}

// EDX:EAX, for WRMSR and XSETBV.
static uint64_t msr_operand(const guest_regs_t *regs) {
    return (regs->gpr[GPR_RDX] << 32) | (uint32_t)regs->gpr[GPR_RAX];
}

// The CPU checked CPL and CR4.OSXSAVE before the exit. The guest's XCR0 stays
// loaded, because the VMM uses no x87 or SIMD state.
// SDM Vol. 3C, "Instructions That Cause VM Exits Unconditionally"
static void exit_xsetbv(guest_regs_t *regs) {
    uint32_t xcr = (uint32_t)regs->gpr[GPR_RCX];
    uint64_t value = msr_operand(regs);
    cpuid_regs_t xsave = cpuid(CPUID_LEAF_XSAVE, 0);
    uint64_t supported = ((uint64_t)xsave.edx << 32) | xsave.eax;

    if (xcr != XCR_XFEATURE_ENABLED_MASK || !xcr0_valid(value, supported)) {
        inject_gp();
        return;
    }
    xsetbv(xcr, value);
    skip_instruction();
}

// The APIC never moves, and x2APIC mode doesn't exist, so a guest may only write
// back what it read. SDM Vol. 3A, "Local APIC Status and Location"
static uint64_t apic_base(const vcpu_t *vcpu) {
    return XAPIC_DEFAULT_PHYS | IA32_APIC_BASE_ENABLE | (vcpu->boot ? IA32_APIC_BASE_BSP : 0);
}

static bool has_tsc_adjust(void) {
    return cpuid(CPUID_LEAF_STRUCTURED_EXT, 0).ebx & CPUID_STRUCTURED_EXT_EBX_TSC_ADJUST;
}

// Any other MSR that gets here is one of x2APIC mode's, or outside the bitmap's
// two ranges, where the target has none. SDM Vol. 3C, "MSR-Bitmap Address"
static void exit_rdmsr(guest_regs_t *regs) {
    const vcpu_t *vcpu = this_vcpu();
    uint32_t msr = (uint32_t)regs->gpr[GPR_RCX];
    uint64_t value;
    if (msr == IA32_APIC_BASE) {
        value = apic_base(vcpu);
    } else if (msr == IA32_TSC_DEADLINE) {
        value = vapic_timer_deadline(&vcpu->timer);
    } else if (msr == IA32_TSC_ADJUST && has_tsc_adjust()) {
        value = vcpu->tsc_adjust;
    } else if (vcpu->guest->id != GUEST_1 || !guest1_rdmsr(msr, rdmsr_checked, &value)) {
        inject_gp();
        return;
    }
    regs->gpr[GPR_RAX] = (uint32_t)value;
    regs->gpr[GPR_RDX] = value >> 32;
    skip_instruction();
}

static void exit_wrmsr(guest_regs_t *regs) {
    vcpu_t *vcpu = this_vcpu();
    uint32_t msr = (uint32_t)regs->gpr[GPR_RCX];
    uint64_t value = msr_operand(regs);
    if (msr == IA32_TSC_DEADLINE) {
        vapic_timer_set_deadline(&vcpu->timer, vcpu->apic, value);
        vcpu->timer_changed = true;
    } else if (msr == IA32_TSC) {
        vcpu_move_tsc(vcpu, value - vcpu_tsc(vcpu));
    } else if (msr == IA32_TSC_ADJUST && has_tsc_adjust()) {
        vcpu_move_tsc(vcpu, value - vcpu->tsc_adjust);
    } else if (!(msr == IA32_APIC_BASE && value == apic_base(vcpu))
               && !(vcpu->guest->id == GUEST_1 && guest1_wrmsr(msr, value))) {
        inject_gp();
        return;
    }
    skip_instruction();
}

// INVD would drop dirty cache lines, the VMM's among them, so write them back.
// SDM Vol. 2A, "INVD—Invalidate Internal Caches"
static void exit_invd(guest_regs_t *regs) {
    (void)regs;
    wbinvd();
    skip_instruction();
}

static void exit_vmcall(guest_regs_t *regs) {
    if (hypercall(this_vcpu(), regs)) {
        skip_instruction();
    } else {
        inject_ud();
    }
}

// GETSEC, VMFUNC and the VMX instructions are undefined opcodes to a guest whose
// CPUID has neither VMX nor SMX.
static void exit_undefined(guest_regs_t *regs) {
    (void)regs;
    inject_ud();
}

// Takes the INITs and SIPIs that other vCPUs sent, or this one sent itself. A SIPI
// to a processor that isn't waiting for one does nothing.
// SDM Vol. 3A, "MP Initialization Protocol Algorithm for MP Systems"
static void take_events(vcpu_t *vcpu, guest_regs_t *regs) {
    vcpu_events_taken_t taken = events_take(&vcpu->events);
    if (taken.init) {
        if (vcpu->boot && vcpu->guest->id == GUEST_1) {
            guest1_stop("INIT on the boot processor");
            return;
        }
        if (vcpu->boot) {
            console_lock();
            put_this_cpu();
            puts("INIT on the boot processor: resetting the machine.\n");
            console_release();
            platform_reset();
        }
        vcpu_init(vcpu, regs);
        if (vcpu->guest->id == GUEST_0) {
            interrupt_set_local_sources(vcpu);
        }
    }
    if (taken.sipi && vcpu->parked) {
        vcpu_start(vcpu, taken.vector);
        console_lock();
        put_this_cpu();
        puts("INIT-SIPI, starting at ");
        puthex((uint64_t)taken.vector << SIPI_VECTOR_BASE_SHIFT);
        puts("\n");
        console_unlock();
        if (vcpu->guest->id == GUEST_0) {
            watch_end();
        }
    }
    if (taken.nmi && !vcpu->parked) {
        vcpu->nmi_pending = true;
    }
}

// On bare metal the CPU shuts down and the platform resets.
static void exit_triple_fault(guest_regs_t *regs) {
    (void)regs;
    console_lock();
    put_this_cpu();
    puts("the guest triple-faulted.\n");
    report_guest();
    if (this_vcpu()->guest->id == GUEST_1) {
        end_guest("triple fault");
        return;
    }
    puts("[vmx] resetting the machine.\n");
    console_release();
    platform_reset();
}

static void put_access(uint64_t qualification) {
    puts(qualification & VMX_EPT_QUAL_READ ? " read" : "");
    puts(qualification & VMX_EPT_QUAL_WRITE ? " write" : "");
    puts(qualification & VMX_EPT_QUAL_FETCH ? " fetch" : "");
}

// For a misconfiguration, which is an EPT builder bug, and for a violation in the
// middle of delivering an event, which an injected #GP would lose.
static void fatal_ept(void) {
    uint32_t reason = (uint32_t)vmcs_read(VMCS_EXIT_REASON) & VMX_EXIT_REASON_BASIC_MASK;
    uint64_t qualification = vmcs_read(VMCS_EXIT_QUALIFICATION);
    console_lock();
    puts("[vmx] ERROR: ");
    put_this_cpu();
    puts(reason == VMX_EXIT_EPT_VIOLATION ? "EPT violation" : "EPT misconfiguration");
    puts(" at guest-physical ");
    puthex(vmcs_read(VMCS_GUEST_PHYS_ADDR));
    puts("\n");
    if (reason == VMX_EXIT_EPT_VIOLATION) {
        puts("[vmx] access:");
        put_access(qualification);
        puts(", EPT allows:");
        puts(qualification & VMX_EPT_QUAL_READABLE ? " read" : "");
        puts(qualification & VMX_EPT_QUAL_WRITABLE ? " write" : "");
        puts(qualification & VMX_EPT_QUAL_EXECUTABLE ? " execute" : "");
        puts((qualification & (VMX_EPT_QUAL_READABLE | VMX_EPT_QUAL_WRITABLE | VMX_EPT_QUAL_EXECUTABLE)) ? "\n"
                                                                                                          : " nothing\n");
        if (qualification & VMX_EPT_QUAL_LINEAR_VALID) {
            kv("[vmx] guest linear ", vmcs_read(VMCS_GUEST_LINEAR_ADDR));
        }
        kv("[vmx] while delivering event", vmcs_read(VMCS_IDT_VECTORING_INFO));
    }
    kv("[vmx] qualification", qualification);
    report_guest();
    end_guest("EPT exit");
}

static void exit_ept_misconfig(guest_regs_t *regs) {
    (void)regs;
    fatal_ept();
}

// What an access the VMM can't do for the guest gets, as #GP has no hardware
// equivalent here. The log has what it takes to add the missing case.
static void deny_access(const char *what, uint64_t phys, uint64_t qualification) {
    uint8_t bytes[X86_MAX_INSTRUCTION_LENGTH];
    size_t count = mmio_fetch_instruction(bytes, sizeof bytes);
    console_lock();
    put_this_cpu();
    puts(what);
    puts(", denied with #GP:");
    put_access(qualification);
    puts(" at guest-physical ");
    puthex(phys);
    puts(", RIP ");
    puthex(vmcs_read(VMCS_GUEST_RIP));
    puts(", bytes");
    for (size_t i = 0; i < count; i++) {
        putc(' ');
        puthex_byte(bytes[i]);
    }
    puts("\n");
    console_unlock();
    inject_gp();
}

// A guest's EPT leaves out the registers the VMM emulates and memory it may not
// touch. An address past the EPT's limit counts as such memory too.
static void exit_ept_violation(guest_regs_t *regs) {
    uint64_t qualification = vmcs_read(VMCS_EXIT_QUALIFICATION);
    uint64_t phys = vmcs_read(VMCS_GUEST_PHYS_ADDR);
    vcpu_t *vcpu = this_vcpu();
    if (vmcs_read(VMCS_IDT_VECTORING_INFO) & VMX_INTR_INFO_VALID) {
        fatal_ept();
        return;
    }

    const mmio_region_t *region = mmio_find(vcpu->guest, phys);
    region = region ? region : pci_trapped_region(vcpu->guest, phys);
    uint64_t mapped_phys, size;
    if (!region) {
        // Another CPU may have let go of the page since. The access then runs again.
        if (kstatus_succeeded(pagetable_translate(&vcpu->guest->ept, phys, &mapped_phys, &size))) {
            return;
        }
        deny_access("EPT violation", phys, qualification);
    } else if (!(qualification & VMX_EPT_QUAL_TRANSLATED)
               || kstatus_failed(mmio_emulate(vcpu, regs, region, phys, qualification & VMX_EPT_QUAL_WRITE))) {
        deny_access("emulated register, unknown instruction", phys, qualification);
    }
}

static uint64_t read_apic(vcpu_t *vcpu, uint64_t phys, uint32_t size) {
    uint32_t offset = phys & PAGE_MASK;
    uint32_t shift = offset % sizeof(uint32_t) * 8;
    return interrupt_apic_read(vcpu, offset & ~(uint32_t)(sizeof(uint32_t) - 1)) >> shift;
}

// Software must write whole registers. SDM Vol. 3A, "The Local APIC Block Diagram"
static void write_apic(vcpu_t *vcpu, uint64_t phys, uint32_t size, uint64_t value) {
    uint32_t reg = phys & PAGE_MASK;
    if (size == sizeof(uint32_t) && vapic_writable(reg)) {
        vapic_set(vcpu->apic, reg, (uint32_t)value);
        interrupt_apic_written(vcpu, reg);
    }
}

static const mmio_region_t apic_region = {
    .base = XAPIC_DEFAULT_PHYS,
    .size = XAPIC_SIZE,
    .read = read_apic,
    .write = write_apic,
};

static void exit_io(guest_regs_t *regs) {
    uint64_t qualification = vmcs_read(VMCS_EXIT_QUALIFICATION);
    if (ports_exit(this_vcpu()->guest, regs, qualification)) {
        skip_instruction();
    } else {
        deny_access("string I/O to a trapped port", qualification >> VMX_IO_QUAL_PORT_SHIFT,
                    qualification & VMX_IO_QUAL_IN ? VMX_EPT_QUAL_READ : VMX_EPT_QUAL_WRITE);
    }
}

// The accesses the CPU can't complete in the virtual-APIC page, such as reads of
// the timer's current count. SDM Vol. 3C, "Exit Qualification for APIC-Access VM
// Exits from Linear Accesses and Guest-Physical Accesses"
static void exit_apic_access(guest_regs_t *regs) {
    uint64_t qualification = vmcs_read(VMCS_EXIT_QUALIFICATION);
    uint64_t type = (qualification & VMX_APIC_QUAL_TYPE_MASK) >> VMX_APIC_QUAL_TYPE_SHIFT;
    uint64_t phys = XAPIC_DEFAULT_PHYS + (qualification & VMX_APIC_QUAL_OFFSET_MASK);
    bool write = type == VMX_APIC_ACCESS_WRITE;
    if ((type != VMX_APIC_ACCESS_READ && !write)
        || kstatus_failed(mmio_emulate(this_vcpu(), regs, &apic_region, phys, write))) {
        deny_access("local APIC access", phys, write ? VMX_EPT_QUAL_WRITE : VMX_EPT_QUAL_READ);
    }
}

// The write is done and RIP is past it. SDM Vol. 3C, "APIC-Write Emulation"
static void exit_apic_write(guest_regs_t *regs) {
    (void)regs;
    interrupt_apic_written(this_vcpu(), (uint32_t)(vmcs_read(VMCS_EXIT_QUALIFICATION) & VMX_APIC_QUAL_OFFSET_MASK));
}

// The guest ended a level-triggered interrupt.
static void exit_virtualized_eoi(guest_regs_t *regs) {
    (void)regs;
    ioapic_guest_eoi(this_vcpu()->guest, (uint8_t)vmcs_read(VMCS_EXIT_QUALIFICATION));
}

static void exit_external_interrupt(guest_regs_t *regs) {
    (void)regs;
    interrupt_exit();
}

// The exception bitmap is empty, so this is an NMI. Handling it like one that
// arrives in the VMM also ends the CPU's blocking of NMIs, with the handler's IRET.
// SDM Vol. 3C, "VM Exits Due to Non-Maskable Interrupts"
static void exit_nmi(guest_regs_t *regs) {
    uint64_t info = vmcs_read(VMCS_EXIT_INTR_INFO);
    if ((info & VMX_INTR_INFO_TYPE_MASK) >> VMX_INTR_INFO_TYPE_SHIFT != VMX_INTR_TYPE_NMI) {
        fatal_exit("unexpected exception", VMX_EXIT_EXCEPTION_NMI);
        return;
    }
    __asm__ volatile("int $2" : : : "memory", "cc");
}

// The guest can take an interrupt or NMI again, which interrupt_prepare_entry()
// looks at after every exit.
static void exit_window(guest_regs_t *regs) {
    (void)regs;
}

// Only the boot CPU sets the timer, so only it polls the VT-d units.
static void exit_preemption_timer(guest_regs_t *regs) {
    (void)regs;
    vtd_report_faults();
    watch_report();
    vmm_restart_fault_poll();
    switch_check_limit();
}

static exit_handler_fn *const exit_handlers[VMX_EXIT_REASON_COUNT] = {
    [VMX_EXIT_EXCEPTION_NMI]  = exit_nmi,
    [VMX_EXIT_EXTERNAL_INTERRUPT] = exit_external_interrupt,
    [VMX_EXIT_TRIPLE_FAULT]   = exit_triple_fault,
    [VMX_EXIT_INTERRUPT_WINDOW] = exit_window,
    [VMX_EXIT_NMI_WINDOW]     = exit_window,
    [VMX_EXIT_CPUID]          = exit_cpuid,
    [VMX_EXIT_GETSEC]         = exit_undefined,
    [VMX_EXIT_INVD]           = exit_invd,
    [VMX_EXIT_VMCALL]         = exit_vmcall,
    [VMX_EXIT_VMCLEAR]        = exit_undefined,
    [VMX_EXIT_VMLAUNCH]       = exit_undefined,
    [VMX_EXIT_VMPTRLD]        = exit_undefined,
    [VMX_EXIT_VMPTRST]        = exit_undefined,
    [VMX_EXIT_VMREAD]         = exit_undefined,
    [VMX_EXIT_VMRESUME]       = exit_undefined,
    [VMX_EXIT_VMWRITE]        = exit_undefined,
    [VMX_EXIT_VMXOFF]         = exit_undefined,
    [VMX_EXIT_VMXON]          = exit_undefined,
    [VMX_EXIT_CR_ACCESS]      = exit_cr_access,
    [VMX_EXIT_RDMSR]          = exit_rdmsr,
    [VMX_EXIT_WRMSR]          = exit_wrmsr,
    [VMX_EXIT_IO]             = exit_io,
    [VMX_EXIT_APIC_ACCESS]    = exit_apic_access,
    [VMX_EXIT_VIRTUALIZED_EOI] = exit_virtualized_eoi,
    [VMX_EXIT_APIC_WRITE]     = exit_apic_write,
    [VMX_EXIT_EPT_VIOLATION]  = exit_ept_violation,
    [VMX_EXIT_EPT_MISCONFIG]  = exit_ept_misconfig,
    [VMX_EXIT_INVEPT]         = exit_undefined,
    [VMX_EXIT_PREEMPTION_TIMER] = exit_preemption_timer,
    [VMX_EXIT_INVVPID]        = exit_undefined,
    [VMX_EXIT_XSETBV]         = exit_xsetbv,
    [VMX_EXIT_VMFUNC]         = exit_undefined,
};

// An event whose delivery the exit cut short goes in again with the next entry.
// SDM Vol. 3C, "Information for VM Exits That Occur During Event Delivery"
static void reinject_event(void) {
    uint64_t info = vmcs_read(VMCS_IDT_VECTORING_INFO);
    if (!(info & VMX_INTR_INFO_VALID)) {
        return;
    }
    uint32_t type = (info & VMX_INTR_INFO_TYPE_MASK) >> VMX_INTR_INFO_TYPE_SHIFT;
    if (info & VMX_INTR_INFO_ERROR_CODE) {
        vmcs_write(VMCS_ENTRY_EXCEPTION_ERROR, vmcs_read(VMCS_IDT_VECTORING_ERROR));
    }
    if (type == VMX_INTR_TYPE_NMI) {
        vmcs_write(VMCS_GUEST_INTERRUPTIBILITY,
                   vmcs_read(VMCS_GUEST_INTERRUPTIBILITY) & ~(uint64_t)VMX_INTERRUPTIBILITY_NMI);
    } else if (type == VMX_INTR_TYPE_SW_INTERRUPT || type == VMX_INTR_TYPE_PRIV_SW_EXCEPTION
               || type == VMX_INTR_TYPE_SW_EXCEPTION) {
        vmcs_write(VMCS_ENTRY_INSTR_LENGTH, vmcs_read(VMCS_EXIT_INSTR_LENGTH));
    }
    vmcs_write(VMCS_ENTRY_INTR_INFO, info & ~(uint64_t)VMX_INTR_INFO_RESERVED_MASK);
}

// After in_guest goes up, other processors send an IPI, which makes the guest exit
// right after the entry. Whatever they stored before is seen here.
static void prepare_entry(guest_regs_t *regs) {
    percpu_t *cpu = this_cpu();
    for (;;) {
        if (switch_pending()) {
            switch_join(regs);
        }
        vcpu_t *vcpu = cpu->current;
        if (events_pending(&vcpu->events)) {
            take_events(vcpu, regs);
        }
        if (vcpu->parked) {
            // Under KVM, an interrupt that exits from HLT leaves the guest active.
            vmcs_write(VMCS_GUEST_ACTIVITY, VMX_ACTIVITY_HLT);
        }
        trap_flush_if_stale(vcpu);
        interrupt_prepare_entry(vcpu);
        __atomic_store_n(&cpu->in_guest, true, __ATOMIC_SEQ_CST);
        if (!interrupt_waiting(vcpu) && !trap_is_stale(vcpu) && !switch_pending()) {
            return;
        }
        __atomic_store_n(&cpu->in_guest, false, __ATOMIC_SEQ_CST);
    }
}

bool vmx_exit_handler(guest_regs_t *regs) {
    percpu_t *cpu = this_cpu();
    __atomic_store_n(&cpu->in_guest, false, __ATOMIC_SEQ_CST);

    uint32_t reason = (uint32_t)vmcs_read(VMCS_EXIT_REASON);
    uint32_t basic = reason & VMX_EXIT_REASON_BASIC_MASK;
    exit_handler_fn *handler = basic < VMX_EXIT_REASON_COUNT ? exit_handlers[basic] : nullptr;
    if (reason & VMX_EXIT_REASON_ENTRY_FAIL) {
        console_lock();
        puts("[vmx] ERROR: ");
        put_this_cpu();
        puts("VM entry failed on the guest state.\n");
        kv("[vmx] exit reason  ", reason);
        kv("[vmx] qualification", vmcs_read(VMCS_EXIT_QUALIFICATION));
        vmm_report_entry_failure();
        report_guest();
        end_guest("VM entry failed");
    } else if (!handler) {
        fatal_exit("VM exit the VMM does not handle", reason);
    } else {
        if (cpu->boot_cpu) {
            watch_count_exit(basic);
        }
        reinject_event();
        handler(regs);
    }
    prepare_entry(regs);

    bool launched = cpu->current->launched;
    cpu->current->launched = true;
    return launched;
}

void vmx_resume_failed(bool fail_invalid, bool fail_valid) {
    console_lock();
    puts("[vmx] ERROR: ");
    put_this_cpu();
    puts("VM entry failed.\n");
    if (kstatus_failed(vmx_check("VMLAUNCH or VMRESUME", fail_invalid, fail_valid)) && fail_valid) {
        vmm_report_entry_failure();
    }
    report_guest();
    panic("[vmx] VM entry failed");
}
