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
#include "mem.h"
#include "mm/hhdm.h"
#include "mm/pagetable.h"
#include "panic.h"
#include "serial.h"
#include "vmx/caps.h"
#include "vmx/emulate.h"
#include "vmx/insn.h"
#include "vmx/instr.h"
#include "vmx/startup.h"
#include "vmx/vmcs.h"
#include "vmx/vmm.h"
#include "vtd/vtd.h"

// Guest 0's exit handlers. It owns nearly the whole machine, so only what VMX
// always makes exit, or what the VMM must hide, gets here. Any other exit is a
// bug and halts. Print only on paths a running guest rarely takes.

typedef void exit_handler_fn(guest_regs_t *regs);

static uint64_t guest_gpr(const guest_regs_t *regs, uint32_t gpr) {
    return gpr == GPR_RSP ? vmcs_read(VMCS_GUEST_RSP) : regs->gpr[gpr];
}

static void set_guest_gpr(guest_regs_t *regs, uint32_t gpr, uint64_t value) {
    if (gpr == GPR_RSP) {
        vmcs_write(VMCS_GUEST_RSP, value);
    } else {
        regs->gpr[gpr] = value;
    }
}

// Blocking by STI or MOV SS ends with the instruction this skips.
// SDM Vol. 3C, "Guest Non-Register State"
static void skip_bytes(uint64_t length) {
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

static void put_byte(uint8_t byte) {
    static const char digits[] = "0123456789ABCDEF";
    putc(digits[byte >> 4]);
    putc(digits[byte & 0xF]);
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

// The CPU checked CPL and CR4.OSXSAVE before the exit. The guest's XCR0 stays
// loaded, because the VMM uses no x87 or SIMD state.
// SDM Vol. 3C, "Instructions That Cause VM Exits Unconditionally"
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

// Only for MSRs outside the bitmap's two ranges, which always exit. The target
// has none there, so bare metal raises #GP. SDM Vol. 3C, "MSR-Bitmap Address"
static void exit_rdmsr(guest_regs_t *regs) {
    (void)regs;
    inject_gp();
}

// Never waits for a processor, because two of them may start each other.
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
            // Not under the VMM yet, so it needs the real INIT or SIPI. The
            // firmware starts the APs for hvboot this way.
            send = true;
        } else if (kind == ICR_INIT) {
            __atomic_store_n(&cpu->init_x2apic, apic_in_x2apic_mode(), __ATOMIC_RELAXED);
            __atomic_store_n(&cpu->init_tsc, rdtsc(), __ATOMIC_RELAXED);
            send = startup_post_init(&cpu->startup);
        } else {
            send = startup_post_sipi(&cpu->startup, vector);
        }
        if (send && kstatus_failed(apic_send_ipi(cpu->apic_id, command))) {
            fatal_exit("could not send the INIT or SIPI of a guest", (uint32_t)vmcs_read(VMCS_EXIT_REASON));
        }
    }
}

// Every IPI a guest sends in x2APIC mode comes through here. All but INIT and
// SIPI go straight to the CPU, which also decides whether the value is valid.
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

// INVD would drop dirty cache lines, the VMM's among them, so write them back.
// SDM Vol. 2A, "INVD—Invalidate Internal Caches"
static void exit_invd(guest_regs_t *regs) {
    (void)regs;
    wbinvd();
    skip_instruction();
}

// GETSEC, VMCALL, VMFUNC and the VMX instructions are undefined opcodes to a
// guest whose CPUID has neither VMX nor SMX.
static void exit_undefined(guest_regs_t *regs) {
    (void)regs;
    inject_ud();
}

// INIT drops pending events, and wait-for-SIPI allows none.
// SDM Vol. 3C, "Checks on Guest Non-Register State"
static void drop_pending_events(void) {
    vmcs_write(VMCS_ENTRY_INTR_INFO, 0);
    vmcs_write(VMCS_GUEST_INTERRUPTIBILITY, 0);
    __atomic_store_n(&this_cpu()->nmi_pending, false, __ATOMIC_RELAXED);
}

static void set_segment(uint32_t selector_field, uint16_t selector, uint64_t base, uint32_t limit,
                        uint32_t access_rights) {
    // These fields sit at fixed distances from the selector's.
    // SDM Vol. 3D, "Field Encoding in VMCS"
    uint32_t index = selector_field - VMCS_GUEST_ES_SEL;
    vmcs_write(selector_field, selector);
    vmcs_write(VMCS_GUEST_ES_BASE + index, base);
    vmcs_write(VMCS_GUEST_ES_LIMIT + index, limit);
    vmcs_write(VMCS_GUEST_ES_AR + index, access_rights);
}

// INIT resets the registers, but not MSRs, MTRRs, x87 or SIMD state, apart from
// EFER and XCR0. SDM Vol. 3A, "Processor State After Reset" (INIT column) and
// "MP Initialization Protocol Algorithm for MP Systems"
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

    // Real mode: data segments of 64 KiB at 0, and CS at the SIPI's page.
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

// An AP whose INIT was trapped waits here for the vector, and any other parks in
// the CPU's wait-for-SIPI state. A SIPI before VMRESUME is lost, so that path
// prints nothing. SDM Vol. 3C, "Other Causes of VM Exits"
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
        puts(__atomic_load_n(&cpu->init_x2apic, __ATOMIC_RELAXED) ? ". The x2APIC INIT took " : ". The xAPIC INIT took ");
        putdec(arrived - __atomic_load_n(&cpu->init_tsc, __ATOMIC_RELAXED));
        puts(" TSC ticks to arrive.\n");
        console_unlock();
        return;
    }
}

// Exits only in the CPU's wait-for-SIPI state, so the INIT before it was not
// trapped.
static void exit_sipi(guest_regs_t *regs) {
    uint8_t vector = (uint8_t)vmcs_read(VMCS_EXIT_QUALIFICATION);
    startup_on_sipi_exit(&this_cpu()->startup);
    start_vcpu(regs, vector);
    console_lock();
    put_start(vector);
    puts(", after an INIT from an xAPIC sender.\n");
    console_unlock();
}

// On bare metal the CPU shuts down and the platform resets.
static void exit_triple_fault(guest_regs_t *regs) {
    (void)regs;
    console_lock();
    put_this_cpu();
    puts("the guest triple-faulted: resetting the machine.\n");
    report_guest();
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
[[noreturn]] static void fatal_ept(void) {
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
    panic("[vmx] EPT exit");
}

static void exit_ept_misconfig(guest_regs_t *regs) {
    (void)regs;
    fatal_ept();
}

// Copies the bytes at the guest's RIP, up to the first one its page tables or its
// EPT don't map, and returns how many. None outside 64-bit mode, which ignores the
// CS base. SDM Vol. 3A, "Segmentation in IA-32e Mode"
static size_t fetch_instruction(uint8_t bytes[static X86_MAX_INSTRUCTION_LENGTH]) {
    if (!(vmcs_read(VMCS_GUEST_EFER) & IA32_EFER_LMA) || !(vmcs_read(VMCS_GUEST_CS_AR) & VMX_AR_L)
        || (vmcs_read(VMCS_GUEST_CR4) & CR4_LA57)) {
        return 0;
    }
    uint64_t root_phys = vmcs_read(VMCS_GUEST_CR3) & PTE_ADDR_MASK;
    const pagetable_t tables = {
        .root_phys = root_phys,
        .root = vmm_guest_page(root_phys),
        .format = &pt_format_paging,
        .to_virt = vmm_guest_page,
    };
    uint64_t rip = vmcs_read(VMCS_GUEST_RIP);
    size_t count = 0;
    while (count < X86_MAX_INSTRUCTION_LENGTH) {
        uint64_t phys, page_size;
        if (kstatus_failed(pagetable_translate(&tables, rip + count, &phys, &page_size))) {
            break;
        }
        const uint8_t *page = vmm_guest_page(phys & ~PAGE_MASK);
        if (!page) {
            break;
        }
        size_t offset = phys & PAGE_MASK;
        size_t size = X86_MAX_INSTRUCTION_LENGTH - count;
        size = size < PAGE_SIZE - offset ? size : PAGE_SIZE - offset;
        memcpy(&bytes[count], &page[offset], size);
        count += size;
    }
    return count;
}

// An INIT or SIPI takes the same path as one sent through the x2APIC ICR. The
// guest may rely on the high register, where start_processors() can leave another
// destination.
static void write_xapic_icr(volatile uint32_t *low, volatile uint32_t *high, uint32_t value) {
    uint32_t guest_high = *high;
    uint64_t icr;
    if (icr_from_xapic(guest_high, value, &icr)) {
        icr_kind_t kind = icr_kind(icr);
        if (kind == ICR_INIT || kind == ICR_SIPI) {
            start_processors(icr, kind);
            *high = guest_high;
            return;
        }
    }
    *low = value;
}

// Does the guest's MOV on this CPU's own APIC. Fails if the access came from any
// other instruction, or from a walk of the guest's page tables.
static kstatus_t access_xapic(guest_regs_t *regs, uint64_t phys, uint64_t qualification, const uint8_t *bytes,
                              size_t count) {
    mov32_t mov;
    kstatus_t status = insn_decode_mov32(bytes, count, &mov);
    if (kstatus_failed(status)) {
        return status;
    }
    uint64_t access = mov.kind == MOV32_LOAD ? VMX_EPT_QUAL_READ : VMX_EPT_QUAL_WRITE;
    if (!(qualification & access) || !(qualification & VMX_EPT_QUAL_TRANSLATED) || phys % sizeof(uint32_t) != 0) {
        return KSTATUS_NOT_SUPPORTED;
    }

    // In x2APIC mode the page is no APIC's, and the access goes to the bus.
    volatile uint32_t *reg = phys_to_virt(phys);
    if (mov.kind == MOV32_LOAD) {
        set_guest_gpr(regs, mov.gpr, *reg);
    } else {
        uint32_t value = mov.kind == MOV32_STORE_IMM ? mov.imm : (uint32_t)guest_gpr(regs, mov.gpr);
        if ((phys & PAGE_MASK) == XAPIC_ICR_LOW && !apic_in_x2apic_mode()) {
            write_xapic_icr(reg, phys_to_virt(phys - XAPIC_ICR_LOW + XAPIC_ICR_HIGH), value);
        } else {
            *reg = value;
        }
    }
    skip_bytes(mov.length);
    return KSTATUS_SUCCESS;
}

// Without the trap, SIPIs can get lost (startup.h), but the guest runs.
static void exit_xapic(guest_regs_t *regs, uint64_t phys, uint64_t qualification) {
    uint8_t bytes[X86_MAX_INSTRUCTION_LENGTH];
    size_t count = fetch_instruction(bytes);
    if (kstatus_succeeded(access_xapic(regs, phys, qualification, bytes, count)) || !vmm_untrap_xapic()) {
        return;
    }
    console_lock();
    puts("[vmx] WARNING: ");
    put_this_cpu();
    puts("can't decode an xAPIC access, so the page is untrapped for good. RIP ");
    puthex(vmcs_read(VMCS_GUEST_RIP));
    puts(", bytes");
    for (size_t i = 0; i < count; i++) {
        putc(' ');
        put_byte(bytes[i]);
    }
    puts("\n");
    console_unlock();
}

// Guest 0's EPT leaves out the xAPIC page and memory it may not touch (invariant
// 6). An address past the EPT's limit counts as such memory too.
static void exit_ept_violation(guest_regs_t *regs) {
    uint64_t qualification = vmcs_read(VMCS_EXIT_QUALIFICATION);
    uint64_t phys = vmcs_read(VMCS_GUEST_PHYS_ADDR);
    if (vmcs_read(VMCS_IDT_VECTORING_INFO) & VMX_INTR_INFO_VALID) {
        fatal_ept();
    }
    if (vmm_traps_xapic(phys)) {
        exit_xapic(regs, phys, qualification);
        return;
    }

    console_lock();
    put_this_cpu();
    puts("EPT violation, denied with #GP:");
    put_access(qualification);
    puts(" at guest-physical ");
    puthex(phys);
    puts(", RIP ");
    puthex(vmcs_read(VMCS_GUEST_RIP));
    puts("\n");
    console_unlock();
    inject_gp();
}

// Only the boot CPU sets the timer, so only it polls the VT-d units.
static void exit_preemption_timer(guest_regs_t *regs) {
    (void)regs;
    vtd_report_faults();
    vmm_restart_fault_poll();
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
    [VMX_EXIT_EPT_VIOLATION]  = exit_ept_violation,
    [VMX_EXIT_EPT_MISCONFIG]  = exit_ept_misconfig,
    [VMX_EXIT_INVEPT]         = exit_undefined,
    [VMX_EXIT_PREEMPTION_TIMER] = exit_preemption_timer,
    [VMX_EXIT_INVVPID]        = exit_undefined,
    [VMX_EXIT_XSETBV]         = exit_xsetbv,
    [VMX_EXIT_VMFUNC]         = exit_undefined,
};

// Waits for a later exit if another event is being injected, or the guest is in
// its NMI handler or right after STI or MOV SS. A vCPU waiting for SIPI ignores
// NMIs. SDM Vol. 3C, "Checks on Guest Non-Register State"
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

// Reports whether the INIT from send_init_probe() was held until VM entry. The
// dispatch after this handles the exit itself.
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
