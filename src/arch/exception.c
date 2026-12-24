#include "arch/exception.h"
#include "arch/apic.h"
#include "arch/cr.h"
#include "arch/idt.h"
#include "arch/mmu.h"
#include "arch/msr.h"
#include "arch/percpu.h"
#include "console.h"
#include "panic.h"
#include "serial.h"

static idt_gate_t idt[IDT_ENTRIES] __attribute__((aligned(16)));

extern const uint64_t exception_stubs[EXCEPTION_VECTORS];

static const char *const exception_names[EXCEPTION_VECTORS] = {
    [VECTOR_DE]  = "#DE divide error",
    [VECTOR_DB]  = "#DB debug",
    [VECTOR_NMI] = "NMI",
    [VECTOR_BP]  = "#BP breakpoint",
    [VECTOR_OF]  = "#OF overflow",
    [VECTOR_BR]  = "#BR BOUND range exceeded",
    [VECTOR_UD]  = "#UD invalid opcode",
    [VECTOR_NM]  = "#NM device not available",
    [VECTOR_DF]  = "#DF double fault",
    [VECTOR_CSO] = "coprocessor segment overrun",
    [VECTOR_TS]  = "#TS invalid TSS",
    [VECTOR_NP]  = "#NP segment not present",
    [VECTOR_SS]  = "#SS stack-segment fault",
    [VECTOR_GP]  = "#GP general protection",
    [VECTOR_PF]  = "#PF page fault",
    [VECTOR_MF]  = "#MF x87 floating-point error",
    [VECTOR_AC]  = "#AC alignment check",
    [VECTOR_MC]  = "#MC machine check",
    [VECTOR_XM]  = "#XM SIMD floating-point",
    [VECTOR_VE]  = "#VE virtualization exception",
    [VECTOR_CP]  = "#CP control protection",
};

kstatus_t exception_init(uint16_t code_selector) {
    kstatus_t status = idt_build(idt, exception_stubs, code_selector);
    if (kstatus_failed(status)) {
        return status;
    }

    exception_load();
    return KSTATUS_SUCCESS;
}

void exception_load(void) {
    idt_ptr_t idt_ptr = {
        .limit = sizeof(idt) - 1,
        .base  = (uint64_t)idt,
    };
    __asm__ volatile("lidt %0" : : "m"(idt_ptr) : "memory", "cc");
}

static void report_page_fault(uint64_t error_code, uint64_t cr2) {
    puts("[exception] ");
    puts(error_code & PF_ERR_PRESENT ? "protection violation" : "page not present");
    if (error_code & PF_ERR_FETCH) {
        puts(", instruction fetch");
    } else {
        puts(error_code & PF_ERR_WRITE ? ", write" : ", read");
    }
    puts(error_code & PF_ERR_USER ? ", user mode" : ", supervisor mode");
    if (error_code & PF_ERR_RSVD) {
        puts(", reserved bit set in a paging entry");
    }
    if (error_code & PF_ERR_PK) {
        puts(", protection key");
    }
    if (error_code & PF_ERR_SS) {
        puts(", shadow stack");
    }
    if (error_code & PF_ERR_HLAT) {
        puts(", HLAT paging");
    }
    if (error_code & PF_ERR_SGX) {
        puts(", SGX");
    }
    puts("\n[exception] address ");
    puthex(cr2);
    puts("\n");
}

static void report_selector_error(uint64_t error_code) {
    if (error_code == 0) {
        return; // #GP(0) or #SS(0): no selector involved
    }

    uint64_t index = error_code & SEL_ERR_INDEX_MASK;
    puts("[exception] ");
    if (error_code & SEL_ERR_IDT) {
        // Typically a vector above 31, which has no gate.
        puts("IDT gate for vector ");
        puthex(index >> 3);
    } else {
        puts(error_code & SEL_ERR_TI ? "LDT selector " : "GDT selector ");
        puthex(index);
    }
    if (error_code & SEL_ERR_EXT) {
        puts(", while delivering an external event");
    }
    puts("\n");
}

void exception_dispatch(exception_frame_t *frame) {
    uint64_t cr2 = read_cr2();
    uint64_t vector = frame->vector;

    uint64_t asked = NMI_ASKS_RIP;
    if (vector == VECTOR_NMI
        && __atomic_compare_exchange_n(&this_cpu()->nmi_rip, &asked, frame->rip, false, __ATOMIC_ACQ_REL,
                                       __ATOMIC_RELAXED)) {
        return;
    }

    // After launch every other NMI is guest 0's, whether it hit an exit handler or
    // exit_nmi() replays one that made the guest exit. The next entry of guest 0
    // injects it. Before launch, an NMI is a debug request and gets the report.
    if (vector == VECTOR_NMI && __atomic_load_n(&this_cpu()->guest_launched, __ATOMIC_RELAXED)) {
        __atomic_store_n(&this_cpu()->nmi_pending, true, __ATOMIC_RELAXED);
        // The VMM may have made its last check before VM entry already, and this
        // makes the guest exit again.
        apic_send_ipi(this_cpu()->apic_id, HOST_VECTOR_KICK);
        return;
    }

    // The checked MSR accesses expect these and report them to their callers.
    if (vector == VECTOR_GP && frame->rip == (uint64_t)wrmsr_checked_insn) {
        frame->rip = (uint64_t)wrmsr_checked_fault;
        return;
    }
    if (vector == VECTOR_GP && frame->rip == (uint64_t)rdmsr_checked_insn) {
        frame->rip = (uint64_t)rdmsr_checked_fault;
        return;
    }

    console_lock();

    puts("\n[exception] ");
    puts(vector < EXCEPTION_VECTORS && exception_names[vector] ? exception_names[vector]
                                                               : "reserved vector");
    puts(", vector ");
    puthex(vector);
    puts(", error code ");
    puthex(frame->error_code);
    puts("\n");

    switch (vector) {
    case VECTOR_PF:
        report_page_fault(frame->error_code, cr2);
        break;
    case VECTOR_TS:
    case VECTOR_NP:
    case VECTOR_SS:
    case VECTOR_GP:
        report_selector_error(frame->error_code);
        break;
    case VECTOR_DF:
        puts("[exception] cs:rip are undefined after a double fault; cr2 is the last #PF address\n");
        break;
    case VECTOR_MC:
        puts("[exception] rip may not be the instruction that caused the machine check\n");
        break;
    default:
        break;
    }

    const struct {
        const char *name;
        uint64_t value;
    } regs[] = {
        {"rip", frame->rip}, {"rsp", frame->rsp}, {"rfl", frame->rflags},
        {"rax", frame->rax}, {"rbx", frame->rbx}, {"rcx", frame->rcx},
        {"rdx", frame->rdx}, {"rsi", frame->rsi}, {"rdi", frame->rdi},
        {"rbp", frame->rbp}, {"r8 ", frame->r8},  {"r9 ", frame->r9},
        {"r10", frame->r10}, {"r11", frame->r11}, {"r12", frame->r12},
        {"r13", frame->r13}, {"r14", frame->r14}, {"r15", frame->r15},
        {"cs ", frame->cs},  {"ss ", frame->ss},  {"cr2", cr2},
        {"cr0", read_cr0()}, {"cr3", read_cr3()}, {"cr4", read_cr4()},
    };
    constexpr size_t regs_per_line = 3;
    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        if (i % regs_per_line == 0) {
            puts("[exception]");
        }
        puts(" ");
        puts(regs[i].name);
        puts("=");
        puthex(regs[i].value);
        if (i % regs_per_line == regs_per_line - 1) {
            puts("\n");
        }
    }

    puts("[exception] halting\n");
    console_release();
    halt_forever();
}
