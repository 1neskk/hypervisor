#include "vmx/exit.h"
#include "arch/apic.h"
#include "arch/cpuid.h"
#include "arch/cr.h"
#include "arch/idt.h"
#include "arch/msr.h"
#include "arch/percpu.h"
#include "arch/reset.h"
#include "arch/tsc.h"
#include "boot_info.h"
#include "console.h"
#include "panic.h"
#include "serial.h"
#include "vmx/caps.h"
#include "vmx/emulate.h"
#include "vmx/instr.h"
#include "vmx/startup.h"
#include "vmx/vmcs.h"
#include "vmx/vmm.h"

// Guest 0's exit handlers. Guest 0 owns every device and most of the CPU, so
// only what VMX makes exit, or what the VMM must hide, reaches here:
//
//   CPUID          hide VMX and SMX, report the guest's own CR4.OSXSAVE and
//                  CR4.PKE, answer the VMM's signature leaf
//   MOV to CR0/CR4 the bits the VMM owns (CR0.NE, CR4.VMXE and the CR4 bits
//                  VMX operation forbids)
//   XSETBV         always exits; checked and executed for the guest
//   WRMSR          the x2APIC ICR, to see the guest start its APs
//   RDMSR/WRMSR    MSRs outside the MSR bitmap's ranges
//   INIT, SIPI     emulated: startup.h says how
//   triple fault   resets the machine
//   INVD, GETSEC, VMX instructions
//
// Everything else is a VMM bug or a guest the VMM can't run, and halts with a
// report. Nothing here prints on a path a running guest takes often: only
// INIT, SIPI and the fatal reports print.

typedef void exit_handler_fn(guest_regs_t *regs);

static uint64_t guest_gpr(const guest_regs_t *regs, uint32_t gpr) {
    return gpr == GPR_RSP ? vmcs_read(VMCS_GUEST_RSP) : regs->gpr[gpr];
}

// Moves the guest past the instruction that exited. Blocking by STI or by
// MOV SS lasts until the end of the next instruction, which this was (SDM Vol.
// 3C, "Guest Non-Register State").
static void skip_instruction(void) {
    vmcs_write(VMCS_GUEST_RIP, vmcs_read(VMCS_GUEST_RIP) + vmcs_read(VMCS_EXIT_INSTR_LENGTH));
    uint64_t blocking = vmcs_read(VMCS_GUEST_INTERRUPTIBILITY);
    if (blocking & (VMX_INTERRUPTIBILITY_STI | VMX_INTERRUPTIBILITY_MOV_SS)) {
        vmcs_write(VMCS_GUEST_INTERRUPTIBILITY,
                   blocking & ~(uint64_t)(VMX_INTERRUPTIBILITY_STI | VMX_INTERRUPTIBILITY_MOV_SS));
    }
}

// Makes the next VM entry deliver a hardware exception to the guest, as if the
// instruction that exited had raised it. RIP stays on the instruction, which is
// what a fault does (SDM Vol. 3C, "Event Injection").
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

// Halts this CPU after a report on an exit the VMM can't handle.
[[noreturn]] static void fatal_exit(const char *what, uint32_t reason) {
    console_lock();
    puts("[vmx] ERROR: ");
    put_this_cpu();
    puts(what);
    puts("\n");
    kv("[vmx] exit reason  ", reason);
    kv("[vmx] qualification", vmcs_read(VMCS_EXIT_QUALIFICATION));
    report_guest();
    panic("[vmx] unhandled VM exit");
}

// CPUID. The guest sees the CPU's own answers as guest_cpuid() changes them,
// except for the leaves 40000000H-4FFFFFFFH, which no Intel CPU defines and are
// the VMM's. Without the hypervisor-present bit, CPUID.1:ECX[31], no OS reads
// them; hvboot does. SDM Vol. 2A, "CPUID—CPU Identification".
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
    }

    // A 32-bit result written to a 64-bit register clears its upper half.
    regs->gpr[GPR_RAX] = out.eax;
    regs->gpr[GPR_RBX] = out.ebx;
    regs->gpr[GPR_RCX] = out.ecx;
    regs->gpr[GPR_RDX] = out.edx;
    skip_instruction();
}

// A MOV to CR0 that exited, which a change to CR0.NE does: the VMM owns NE,
// since VMX operation needs it set, and the guest reads its own value of it from
// the read shadow. guest_write_cr0() decides what the write does.
//
// Returns false after injecting #GP.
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
    }

    uint64_t entry = vmcs_read(VMCS_ENTRY_CONTROLS) & ~(uint64_t)VMX_ENTRY_IA32E_MODE_GUEST;
    if (after.efer & IA32_EFER_LMA) {
        entry |= VMX_ENTRY_IA32E_MODE_GUEST;
    }

    // PE and PG are the guest's under unrestricted guest; every other bit
    // VMX fixes is forced, and the guest sees its own value of it.
    uint64_t fixed0 = caps->cr0_fixed0 & ~(CR0_PE | CR0_PG);
    vmcs_write(VMCS_GUEST_CR0, vmx_cr_value(after.cr0, fixed0, caps->cr0_fixed1));
    vmcs_write(VMCS_CR0_READ_SHADOW, after.cr0);
    vmcs_write(VMCS_GUEST_EFER, after.efer);
    vmcs_write(VMCS_ENTRY_CONTROLS, entry);
    if (after.flush_tlb) {
        vmm_flush_guest_tlb();
    }
    return true;
}

// MOV to CR0 or CR4 that changed a bit the VMM owns. CR0: NE. CR4: VMXE, which
// the guest can't set since CPUID says there is no VMX, and the bits VMX
// operation forbids. Either CR4 change raises #GP on bare metal too. CLTS,
// LMSW and MOV from CR never exit: the VMM owns neither TS nor the low CR0
// bits, and reads come from the read shadows.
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

// XSETBV always exits (SDM Vol. 3C, "Instructions That Cause VM Exits
// Unconditionally"). The CPU has checked CPL and CR4.OSXSAVE before the exit;
// the VMM checks the rest and runs it for the guest. XCR0 is never the VMM's:
// it uses no x87 or SIMD state, so the guest's XCR0 stays loaded.
static void exit_xsetbv(guest_regs_t *regs) {
    uint32_t xcr = (uint32_t)regs->gpr[GPR_RCX];
    uint64_t value = (regs->gpr[GPR_RDX] << 32) | (uint32_t)regs->gpr[GPR_RAX];
    cpuid_regs_t xsave = cpuid(CPUID_LEAF_XSAVE, 0);
    uint64_t supported = ((uint64_t)xsave.edx << 32) | xsave.eax;

    if (xcr != XCR_XFEATURE_ENABLED_MASK || !xcr0_valid(value, supported)) {
        inject_gp();
        return;
    }
    xsetbv(xcr, value);
    skip_instruction();
}

// RDMSR of an MSR outside the two ranges the MSR bitmap covers, which always
// exits (SDM Vol. 3C, "MSR-Bitmap Address"). The target has no MSR there; on
// bare metal the access raises #GP.
static void exit_rdmsr(guest_regs_t *regs) {
    (void)regs;
    inject_gp();
}

// Carries out the INIT or SIPI in a guest's ICR value for every processor it
// names. Never waits for one: two processors may start each other.
static void start_processors(uint64_t icr, icr_kind_t kind) {
    uint8_t vector = (uint8_t)(icr & ICR_VECTOR_MASK);
    uint32_t command = kind == ICR_INIT ? ICR_DELIVERY_INIT : (uint32_t)ICR_DELIVERY_STARTUP | vector;

    for (uint32_t i = 0; i < percpu_count(); i++) {
        percpu_t *cpu = percpu_get(i);
        if (!icr_targets(icr, this_cpu()->apic_id, cpu->apic_id)) {
            continue;
        }

        bool send;
        if (!__atomic_load_n(&cpu->guest_launched, __ATOMIC_ACQUIRE)) {
            // Not under the VMM yet, so on bare metal as far as INIT and SIPI
            // go. The firmware starts the APs for hvboot this way.
            send = true;
        } else if (kind == ICR_INIT) {
            __atomic_store_n(&cpu->init_tsc, rdtsc(), __ATOMIC_RELAXED);
            send = startup_post_init(&cpu->startup);
        } else {
            send = startup_post_sipi(&cpu->startup, vector);
        }
        if (send && kstatus_failed(apic_send_ipi(cpu->apic_id, command))) {
            fatal_exit("could not send the INIT or SIPI of a guest", VMX_EXIT_WRMSR);
        }
    }
}

// WRMSR to the x2APIC ICR, the one MSR whose bitmap bit is set, or to an MSR
// outside the bitmap's ranges, as for RDMSR. Every IPI a guest sends in x2APIC
// mode comes through here, so all but INIT and SIPI go straight to the CPU,
// which also decides whether the value is valid.
static void exit_wrmsr(guest_regs_t *regs) {
    if ((uint32_t)regs->gpr[GPR_RCX] != IA32_X2APIC_ICR) {
        inject_gp();
        return;
    }

    uint64_t icr = (regs->gpr[GPR_RDX] << 32) | (uint32_t)regs->gpr[GPR_RAX];
    icr_kind_t kind = icr_kind(icr);
    if (kind == ICR_OTHER) {
        if (!apic_write_guest_icr(icr)) {
            inject_gp();
            return;
        }
    } else if (!apic_in_x2apic_mode()) {
        inject_gp(); // the MSR doesn't exist in xAPIC mode
        return;
    } else if (kind != ICR_INIT_DEASSERT) {
        start_processors(icr, kind);
    }
    skip_instruction();
}

// INVD would drop dirty cache lines, the VMM's among them. WBINVD writes them
// back first, which is a valid INVD too (SDM Vol. 2A, "INVD—Invalidate
// Internal Caches").
static void exit_invd(guest_regs_t *regs) {
    (void)regs;
    wbinvd();
    skip_instruction();
}

// GETSEC with CR4.SMXE set, VMCALL, VMFUNC and the VMX instructions: CPUID
// says this CPU has neither VMX nor SMX, so they are undefined opcodes.
static void exit_undefined(guest_regs_t *regs) {
    (void)regs;
    inject_ud();
}

// Drops the events a vCPU still had to take, which INIT does. SDM Vol. 3C,
// "Checks on Guest Non-Register State", allows none in wait-for-SIPI.
static void drop_pending_events(void) {
    vmcs_write(VMCS_ENTRY_INTR_INFO, 0);
    vmcs_write(VMCS_GUEST_INTERRUPTIBILITY, 0);
    __atomic_store_n(&this_cpu()->nmi_pending, false, __ATOMIC_RELAXED);
}

static void set_segment(uint32_t selector_field, uint16_t selector, uint64_t base, uint32_t limit,
                        uint32_t access_rights) {
    // The guest-state fields of one segment are at fixed distances from its
    // selector field: SDM Vol. 3D, "Field Encoding in VMCS".
    uint32_t index = selector_field - VMCS_GUEST_ES_SEL;
    vmcs_write(selector_field, selector);
    vmcs_write(VMCS_GUEST_ES_BASE + index, base);
    vmcs_write(VMCS_GUEST_ES_LIMIT + index, limit);
    vmcs_write(VMCS_GUEST_ES_AR + index, access_rights);
}

// Starts this vCPU after INIT and SIPI. INIT resets the registers to the state
// of SDM Vol. 3A, "Processor State After Reset" (INIT column). MSRs, MTRRs and
// the x87 and SIMD state survive INIT on bare metal too, apart from EFER and
// XCR0. Then SIPI starts the AP in real mode at vector * 4 KiB: CS selector
// vector << 8, base vector << 12, IP 0 (SDM Vol. 3A, "MP Initialization
// Protocol Algorithm for MP Systems").
static void start_vcpu(guest_regs_t *regs, uint8_t vector) {
    const vmx_caps_t *caps = vmm_caps();

    drop_pending_events();

    uint64_t cr0_fixed0 = caps->cr0_fixed0 & ~(CR0_PE | CR0_PG);
    vmcs_write(VMCS_GUEST_CR0, vmx_cr_value(CR0_RESET_VALUE, cr0_fixed0, caps->cr0_fixed1));
    vmcs_write(VMCS_CR0_READ_SHADOW, CR0_RESET_VALUE);
    vmcs_write(VMCS_GUEST_CR3, 0);
    vmcs_write(VMCS_GUEST_CR4, vmx_cr_value(0, caps->cr4_fixed0, caps->cr4_fixed1));
    vmcs_write(VMCS_CR4_READ_SHADOW, 0);
    vmcs_write(VMCS_GUEST_DR7, DR7_RESET_VALUE);
    vmcs_write(VMCS_GUEST_DEBUGCTL, 0);
    vmcs_write(VMCS_GUEST_EFER, 0);
    vmcs_write(VMCS_ENTRY_CONTROLS, vmcs_read(VMCS_ENTRY_CONTROLS) & ~(uint64_t)VMX_ENTRY_IA32E_MODE_GUEST);

    vmcs_write(VMCS_GUEST_RSP, 0);
    vmcs_write(VMCS_GUEST_RFLAGS, RFLAGS_RESET_VALUE);
    for (uint32_t gpr = 0; gpr < GPR_COUNT; gpr++) {
        regs->gpr[gpr] = 0;
    }
    regs->gpr[GPR_RDX] = cpuid(CPUID_LEAF_FEATURES, 0).eax; // the processor signature

    // Real mode, every data segment 64 KiB at 0, access rights as VMX writes
    // them, and CS at the SIPI's page.
    const uint32_t data = VMX_AR_P | VMX_AR_S | VMX_AR_TYPE_WRITABLE | VMX_AR_TYPE_ACCESSED;
    const uint32_t code = VMX_AR_P | VMX_AR_S | VMX_AR_TYPE_CODE | VMX_AR_TYPE_WRITABLE | VMX_AR_TYPE_ACCESSED;
    set_segment(VMCS_GUEST_CS_SEL, (uint16_t)(vector << SIPI_VECTOR_SELECTOR_SHIFT),
                (uint64_t)vector << SIPI_VECTOR_BASE_SHIFT, RESET_SEGMENT_LIMIT, code);
    set_segment(VMCS_GUEST_SS_SEL, 0, 0, RESET_SEGMENT_LIMIT, data);
    set_segment(VMCS_GUEST_DS_SEL, 0, 0, RESET_SEGMENT_LIMIT, data);
    set_segment(VMCS_GUEST_ES_SEL, 0, 0, RESET_SEGMENT_LIMIT, data);
    set_segment(VMCS_GUEST_FS_SEL, 0, 0, RESET_SEGMENT_LIMIT, data);
    set_segment(VMCS_GUEST_GS_SEL, 0, 0, RESET_SEGMENT_LIMIT, data);
    set_segment(VMCS_GUEST_LDTR_SEL, 0, 0, RESET_SEGMENT_LIMIT, VMX_AR_P | VMX_AR_TYPE_LDT);
    set_segment(VMCS_GUEST_TR_SEL, 0, 0, RESET_SEGMENT_LIMIT, VMX_AR_P | VMX_AR_TYPE_TSS_BUSY);
    vmcs_write(VMCS_GUEST_GDTR_BASE, 0);
    vmcs_write(VMCS_GUEST_GDTR_LIMIT, RESET_SEGMENT_LIMIT);
    vmcs_write(VMCS_GUEST_IDTR_BASE, 0);
    vmcs_write(VMCS_GUEST_IDTR_LIMIT, RESET_SEGMENT_LIMIT);
    vmcs_write(VMCS_GUEST_PENDING_DBG, 0);
    vmcs_write(VMCS_GUEST_RIP, 0);
    vmcs_write(VMCS_GUEST_ACTIVITY, VMX_ACTIVITY_ACTIVE);

    // XCR0 and CR2 are live registers that VM exits leave alone.
    if (cpuid(CPUID_LEAF_FEATURES, 0).ecx & CPUID_FEATURES_ECX_XSAVE) {
        xsetbv(XCR_XFEATURE_ENABLED_MASK, XCR0_X87);
    }
    write_cr2(0);
    vmm_flush_guest_tlb();
}

static void put_start(uint8_t vector) {
    put_this_cpu();
    puts("INIT-SIPI, starting at ");
    puthex((uint64_t)vector << SIPI_VECTOR_BASE_SHIFT);
}

// INIT. VMX non-root operation turns it into this exit instead of a reset
// (SDM Vol. 3C, "Other Causes of VM Exits"). An AP that gets INIT waits for a
// SIPI (SDM Vol. 3A, "Local APIC State After an INIT Reset ("Wait-for-SIPI"
// State)"). If the sender's ICR write was trapped, the AP waits right here in
// the VMM, and the sender leaves the vector in this CPU's startup_t. NMIs that
// arrive meanwhile are dropped, as start_vcpu() does, and other interrupts stay
// pending in the local APIC.
//
// Otherwise the sender's SIPI is a real one, and only the CPU's own
// wait-for-SIPI state takes it. One that arrives before the VMRESUME into that
// state is lost, so that path prints nothing and leaves the reset to the SIPI
// exit.
//
// INIT on the boot processor resets the machine: the boot processor doesn't
// wait for a SIPI, and the platform resets on INIT# anyway.
static void exit_init(guest_regs_t *regs) {
    uint64_t arrived = rdtsc();
    percpu_t *cpu = this_cpu();
    if (cpu->boot_cpu) {
        console_lock();
        put_this_cpu();
        puts("INIT on the boot processor: resetting the machine.\n");
        console_release();
        platform_reset();
    }

    uint8_t vector = 0;
    startup_step_t step;
    while ((step = startup_on_init_exit(&cpu->startup, &vector)) == STARTUP_WAIT) {
        __builtin_ia32_pause();
    }

    switch (step) {
    case STARTUP_WAIT:
    case STARTUP_RESUME:
        return;
    case STARTUP_PARK:
        drop_pending_events();
        vmcs_write(VMCS_GUEST_ACTIVITY, VMX_ACTIVITY_WAIT_FOR_SIPI);
        return;
    case STARTUP_START:
        start_vcpu(regs, vector);
        console_lock();
        put_start(vector);
        puts(". The INIT took ");
        putdec(arrived - __atomic_load_n(&cpu->init_tsc, __ATOMIC_RELAXED));
        puts(" TSC ticks to arrive.\n");
        console_unlock();
        return;
    }
}

// SIPI, which exits only in the CPU's wait-for-SIPI state: the INIT before it
// was not trapped.
static void exit_sipi(guest_regs_t *regs) {
    uint8_t vector = (uint8_t)vmcs_read(VMCS_EXIT_QUALIFICATION);
    startup_on_sipi_exit(&this_cpu()->startup);
    start_vcpu(regs, vector);
    console_lock();
    put_start(vector);
    puts(", after an INIT from an xAPIC sender.\n");
    console_unlock();
}

// A triple fault in the guest: on bare metal the CPU shuts down and the
// platform resets. Guest 0 is the machine's only guest so far, so reset.
static void exit_triple_fault(guest_regs_t *regs) {
    (void)regs;
    console_lock();
    put_this_cpu();
    puts("the guest triple-faulted: resetting the machine.\n");
    report_guest();
    console_release();
    platform_reset();
}

// An EPT violation means the guest touched VMM memory, which its EPT leaves
// out (invariant 6), or a guest-physical address past the EPT's limit. A
// misconfiguration is an EPT builder bug.
static void exit_ept(guest_regs_t *regs) {
    (void)regs;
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
        puts(qualification & VMX_EPT_QUAL_READ ? " read" : "");
        puts(qualification & VMX_EPT_QUAL_WRITE ? " write" : "");
        puts(qualification & VMX_EPT_QUAL_FETCH ? " fetch" : "");
        puts(", EPT allows:");
        puts(qualification & VMX_EPT_QUAL_READABLE ? " read" : "");
        puts(qualification & VMX_EPT_QUAL_WRITABLE ? " write" : "");
        puts(qualification & VMX_EPT_QUAL_EXECUTABLE ? " execute" : "");
        puts((qualification & (VMX_EPT_QUAL_READABLE | VMX_EPT_QUAL_WRITABLE | VMX_EPT_QUAL_EXECUTABLE)) ? "\n"
                                                                                                          : " nothing\n");
        if (qualification & VMX_EPT_QUAL_LINEAR_VALID) {
            kv("[vmx] guest linear ", vmcs_read(VMCS_GUEST_LINEAR_ADDR));
        }
    }
    kv("[vmx] qualification", qualification);
    report_guest();
    panic("[vmx] EPT exit");
}

static exit_handler_fn *const exit_handlers[VMX_EXIT_REASON_COUNT] = {
    [VMX_EXIT_TRIPLE_FAULT]   = exit_triple_fault,
    [VMX_EXIT_INIT]           = exit_init,
    [VMX_EXIT_SIPI]           = exit_sipi,
    [VMX_EXIT_CPUID]          = exit_cpuid,
    [VMX_EXIT_GETSEC]         = exit_undefined,
    [VMX_EXIT_INVD]           = exit_invd,
    [VMX_EXIT_VMCALL]         = exit_undefined,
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
    [VMX_EXIT_EPT_VIOLATION]  = exit_ept,
    [VMX_EXIT_EPT_MISCONFIG]  = exit_ept,
    [VMX_EXIT_INVEPT]         = exit_undefined,
    [VMX_EXIT_INVVPID]        = exit_undefined,
    [VMX_EXIT_XSETBV]         = exit_xsetbv,
    [VMX_EXIT_VMFUNC]         = exit_undefined,
};

// Injects an NMI that arrived in VMX root operation (exception_dispatch()),
// once nothing blocks it: no other event is being injected, and the guest is
// neither in its NMI handler nor right after STI or MOV SS (SDM Vol. 3C,
// "Checks on Guest Non-Register State"). Otherwise it waits for a later exit.
// A vCPU waiting for SIPI ignores NMIs, as an AP does on bare metal.
static void inject_pending_nmi(percpu_t *cpu) {
    if (!__atomic_load_n(&cpu->nmi_pending, __ATOMIC_RELAXED)) {
        return;
    }
    if (vmcs_read(VMCS_GUEST_ACTIVITY) == VMX_ACTIVITY_WAIT_FOR_SIPI) {
        __atomic_store_n(&cpu->nmi_pending, false, __ATOMIC_RELAXED);
        return;
    }
    if ((vmcs_read(VMCS_ENTRY_INTR_INFO) & VMX_INTR_INFO_VALID)
        || (vmcs_read(VMCS_GUEST_INTERRUPTIBILITY)
            & (VMX_INTERRUPTIBILITY_STI | VMX_INTERRUPTIBILITY_MOV_SS | VMX_INTERRUPTIBILITY_NMI))) {
        return;
    }
    __atomic_store_n(&cpu->nmi_pending, false, __ATOMIC_RELAXED);
    vmcs_write(VMCS_ENTRY_INTR_INFO,
               VECTOR_NMI | (VMX_INTR_TYPE_NMI << VMX_INTR_INFO_TYPE_SHIFT) | VMX_INTR_INFO_VALID);
}

// An AP's first exit: whether the INIT that send_init_probe() sent in VMX root
// operation was held until VM entry. The dispatch after this handles the exit
// itself, and the INIT if it still comes later.
static void report_init_probe(uint32_t reason) {
    percpu_t *cpu = this_cpu();
    bool held = reason == VMX_EXIT_INIT && vmcs_read(VMCS_GUEST_RIP) == cpu->probe_rip;
    cpu->probe_rip = 0;
    console_lock();
    if (held) {
        put_this_cpu();
        puts("an INIT sent in VMX root operation was held until VM entry.\n");
    } else {
        puts("[vmx] WARNING: ");
        put_this_cpu();
        puts("an INIT sent in VMX root operation was not held. Starting processors may fail.\n");
        kv("[vmx] first exit reason", reason);
    }
    console_unlock();
}

void vmx_exit_handler(guest_regs_t *regs) {
    uint32_t reason = (uint32_t)vmcs_read(VMCS_EXIT_REASON);
    if (reason & VMX_EXIT_REASON_ENTRY_FAIL) {
        console_lock();
        puts("[vmx] ERROR: ");
        put_this_cpu();
        puts("VM entry failed on the guest state.\n");
        kv("[vmx] exit reason  ", reason);
        kv("[vmx] qualification", vmcs_read(VMCS_EXIT_QUALIFICATION));
        vmm_report_entry_failure();
        report_guest();
        panic("[vmx] VM entry failed");
    }

    uint32_t basic = reason & VMX_EXIT_REASON_BASIC_MASK;
    if (this_cpu()->probe_rip) {
        report_init_probe(basic);
    }
    exit_handler_fn *handler = basic < VMX_EXIT_REASON_COUNT ? exit_handlers[basic] : nullptr;
    if (!handler) {
        fatal_exit("VM exit the VMM does not handle", reason);
    }
    handler(regs);
    inject_pending_nmi(this_cpu());
}

void vmx_resume_failed(bool fail_invalid, bool fail_valid) {
    console_lock();
    puts("[vmx] ERROR: ");
    put_this_cpu();
    puts("VMRESUME failed.\n");
    if (kstatus_failed(vmx_check("VMRESUME", fail_invalid, fail_valid)) && fail_valid) {
        vmm_report_entry_failure();
    }
    report_guest();
    panic("[vmx] VMRESUME failed");
}
