#include "guest/interrupt.h"
#include "arch/apic.h"
#include "arch/clock.h"
#include "arch/cr.h"
#include "arch/idt.h"
#include "arch/msr.h"
#include "arch/pic.h"
#include "console.h"
#include "guest/ioapic.h"
#include "guest/irq.h"
#include "guest/watch.h"
#include "serial.h"
#include "vmx/instr.h"
#include "vmx/vmcs.h"

// Local sources that guest 0 owns, and the vector each one gets while its LVT
// entry asks for a fixed one. LINT0 and LINT1 only ever carry ExtINT and NMI.
static const struct {
    uint32_t reg;
    uint8_t  host_vector;
} local_sources[] = {
    {APIC_LVT_CMCI, HOST_VECTOR_CMCI}, {APIC_LVT_THERMAL, HOST_VECTOR_THERMAL}, {APIC_LVT_PMI, HOST_VECTOR_PMI},
    {APIC_LVT_LINT0, 0},               {APIC_LVT_LINT1, 0},
};
#define LOCAL_SOURCE_COUNT (sizeof local_sources / sizeof local_sources[0])

static uint32_t max_lvt(const vcpu_t *vcpu) {
    return (vapic_get(vcpu->apic, APIC_VERSION) >> APIC_VERSION_MAX_LVT_SHIFT) & APIC_VERSION_MAX_LVT_MASK;
}

static void set_local_source(const vcpu_t *vcpu, uint32_t i) {
    uint32_t reg = local_sources[i].reg;
    if (reg == APIC_LVT_CMCI && max_lvt(vcpu) < APIC_VERSION_LVT_CMCI) {
        return;
    }
    // While one interrupt of the 8259 waits, the next has to wait in the 8259.
    bool closed = reg == APIC_LVT_LINT0 && (vcpu->extint_pending || vcpu->extint_held);
    uint32_t mask = closed ? APIC_LVT_MASKED : 0;
    apic_set_local_source(reg, vapic_get(vcpu->apic, reg) | mask, local_sources[i].host_vector);
}

static void set_local_source_at(const vcpu_t *vcpu, uint32_t reg) {
    for (uint32_t i = 0; i < LOCAL_SOURCE_COUNT; i++) {
        if (local_sources[i].reg == reg) {
            set_local_source(vcpu, i);
        }
    }
}

void interrupt_set_local_sources(const vcpu_t *vcpu) {
    for (uint32_t i = 0; i < LOCAL_SOURCE_COUNT; i++) {
        set_local_source(vcpu, i);
    }
}

void interrupt_request(vcpu_t *vcpu, uint8_t vector, bool level) {
    vapic_request(vcpu->apic, vector, level);
    vcpu->requests_changed = true;
    // Only the EOI of a level-triggered interrupt has to reach the IOAPIC.
    uint64_t bit = 1ull << (vector % 64);
    uint64_t *word = &vcpu->eoi_exits[vector / 64];
    if (level != ((*word & bit) != 0)) {
        *word ^= bit;
        vcpu->eoi_exits_changed = true;
    }
}

static void local_source_exit(vcpu_t *vcpu, uint32_t reg) {
    uint32_t lvt = vapic_get(vcpu->apic, reg);
    interrupt_request(vcpu, (uint8_t)(lvt & APIC_LVT_VECTOR_MASK), false);
    // A PMI masks its own entry. SDM Vol. 3A, "Local Vector Table"
    if (reg == APIC_LVT_PMI) {
        vapic_set(vcpu->apic, reg, lvt | APIC_LVT_MASKED);
    }
}

static void device_interrupt(uint8_t vector) {
    percpu_t *cpu = this_cpu();
    if (!apic_in_service(vector)) {
        vcpu_t *owner = cpu->vcpus[GUEST_0]; // the 8259 is guest 0's
        owner->extint_vector = vector;
        owner->extint_pending = true;
        set_local_source_at(owner, APIC_LVT_LINT0);
        return;
    }
    irq_route_t route = irq_route(cpu->index, vector);
    if (!route.known) {
        // The firmware's, and on its way since before the VMM took over.
        route = (irq_route_t){.guest = GUEST_0, .vector = vector};
    }
    if (route.level) {
        ioapic_mask_until_eoi(route.pin); // or the EOI below would raise it again
    }
    apic_eoi();
    if (cpu->vcpus[route.guest]) {
        interrupt_request(cpu->vcpus[route.guest], route.vector, route.level);
    }
}

// Shows which IRQs wait in the 8259, masked or not, before ICW1 unmasks them all.
static void report_pic(const vcpu_t *vcpu, uint16_t command_port) {
    outb(command_port, PIC_OCW3_READ_IRR);
    uint8_t irr = inb(command_port);
    console_lock();
    puts("[interrupt] processor ");
    putdec(vcpu->cpu->index);
    puts(": guest 0 initializes the 8259 at port 0x");
    puthex_byte((uint8_t)command_port);
    puts(", IRR 0x");
    puthex_byte(irr);
    puts(", ELCR 0x");
    puthex_byte(inb(command_port == PIC_MASTER_COMMAND ? PIC_MASTER_ELCR : PIC_SLAVE_ELCR));
    puts(", LINT0 ");
    puthex(vapic_get(vcpu->apic, APIC_LVT_LINT0));
    if (vcpu->extint_pending) {
        puts(", took back vector 0x");
        puthex_byte(vcpu->extint_vector);
    }
    puts("\n");
    console_unlock();
}

// ICW1 unmasks every IRQ, and until ICW2 the 8259 may answer with an exception's vector.
// A bare CPU with interrupts off doesn't ask, but an exit acknowledges the interrupt.
// SDM Vol. 3C, "VM-Exit Controls"
void interrupt_hold_pic(vcpu_t *vcpu, uint16_t command_port) {
    report_pic(vcpu, command_port);
    if (vcpu->extint_pending) {
        // The guest hasn't seen it, so it won't end it.
        outb(PIC_SLAVE_COMMAND, PIC_OCW2_EOI);
        outb(PIC_MASTER_COMMAND, PIC_OCW2_EOI);
        vcpu->extint_pending = false;
    }
    vcpu->extint_held = true;
    set_local_source_at(vcpu, APIC_LVT_LINT0);
}

void interrupt_exit(void) {
    uint8_t vector = (uint8_t)(vmcs_read(VMCS_EXIT_INTR_INFO) & VMX_INTR_INFO_VECTOR_MASK);
    percpu_t *cpu = this_cpu();
    switch (vector) {
    case HOST_VECTOR_SPURIOUS: // sets no in-service bit
        return;
    case HOST_VECTOR_TIMER:
        cpu->current->timer_changed = true;
        watch_check();
        break;
    case HOST_VECTOR_KICK:
    case HOST_VECTOR_POSTED: // interrupt_prepare_entry() looks at both
        break;
    case HOST_VECTOR_PMI:
        local_source_exit(cpu->vcpus[GUEST_0], APIC_LVT_PMI);
        break;
    case HOST_VECTOR_THERMAL:
        local_source_exit(cpu->vcpus[GUEST_0], APIC_LVT_THERMAL);
        break;
    case HOST_VECTOR_CMCI:
        local_source_exit(cpu->vcpus[GUEST_0], APIC_LVT_CMCI);
        break;
    default:
        device_interrupt(vector);
        return;
    }
    apic_eoi();
}

// The flag goes down at the start of every exit, and a processor that has raised it
// looks for work once more before it enters. So either this sees it up, or that
// processor sees what the caller stored first.
static bool in_guest(const percpu_t *cpu) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return __atomic_load_n(&cpu->in_guest, __ATOMIC_ACQUIRE);
}

void interrupt_kick(percpu_t *cpu) {
    if (cpu != this_cpu() && in_guest(cpu)) {
        apic_send_ipi(cpu->apic_id, HOST_VECTOR_KICK);
    }
}

static void post(vcpu_t *vcpu, uint8_t vector) {
    __atomic_fetch_or(&vcpu->posted.requests[vector / 64], 1ull << (vector % 64), __ATOMIC_RELEASE);
    if (!(__atomic_fetch_or(&vcpu->posted.on, 1, __ATOMIC_SEQ_CST) & 1) && vcpu->cpu != this_cpu()
        && in_guest(vcpu->cpu)) {
        apic_send_ipi(vcpu->cpu->apic_id, HOST_VECTOR_POSTED);
    }
}

static void take_posted(vcpu_t *vcpu) {
    if (!__atomic_load_n(&vcpu->posted.on, __ATOMIC_ACQUIRE)) {
        return;
    }
    __atomic_store_n(&vcpu->posted.on, 0, __ATOMIC_SEQ_CST); // first, so a later post notifies again
    for (uint32_t i = 0; i < PI_REQUEST_WORDS; i++) {
        uint64_t word = __atomic_exchange_n(&vcpu->posted.requests[i], 0, __ATOMIC_ACQ_REL);
        while (word) {
            uint32_t bit = (uint32_t)__builtin_ctzll(word);
            word &= word - 1;
            interrupt_request(vcpu, (uint8_t)(i * 64 + bit), false);
        }
    }
}

// A processor that isn't under the VMM yet needs the real IPI. The firmware starts
// the others for hvboot this way.
static void forward_ipi(const percpu_t *cpu, uint32_t low) {
    apic_send_ipi(cpu->apic_id, low & (ICR_VECTOR_MASK | ICR_DELIVERY_MASK));
}

void interrupt_send_ipi(vcpu_t *sender) {
    uint32_t low = vapic_get(sender->apic, APIC_ICR_LOW);
    uint32_t delivery = (low & ICR_DELIVERY_MASK) >> ICR_DELIVERY_SHIFT;
    uint8_t vector = (uint8_t)(low & ICR_VECTOR_MASK);
    if (delivery == APIC_DELIVERY_INIT && (low & ICR_TRIGGER_LEVEL) && !(low & ICR_LEVEL_ASSERT)) {
        return; // INIT de-assert, which only ever changed arbitration IDs
    }

    for (uint32_t i = 0; i < percpu_count(); i++) {
        percpu_t *cpu = percpu_get(i);
        vcpu_t *target = cpu->vcpus[sender->guest->id];
        if (!__atomic_load_n(&cpu->guest_launched, __ATOMIC_ACQUIRE)) {
            uint32_t shorthand = low & ICR_SHORTHAND_MASK;
            uint32_t dest = vapic_get(sender->apic, APIC_ICR_HIGH) >> APIC_ID_SHIFT;
            if (shorthand == ICR_SHORTHAND_ALL || shorthand == ICR_SHORTHAND_OTHERS
                || (shorthand == ICR_SHORTHAND_NONE && !(low & ICR_LOGICAL)
                    && (dest == APIC_BROADCAST || dest == cpu->apic_id))) {
                forward_ipi(cpu, low);
            }
            continue;
        }
        if (!target || !vapic_is_ipi_target(sender->apic, target->apic, target == sender)) {
            continue;
        }
        switch (delivery) {
        case APIC_DELIVERY_FIXED:
            post(target, vector);
            break;
        case APIC_DELIVERY_LOWEST:
            post(target, vector);
            return;
        case APIC_DELIVERY_NMI:
            events_post_nmi(&target->events);
            interrupt_kick(cpu);
            break;
        case APIC_DELIVERY_INIT:
            events_post_init(&target->events);
            interrupt_kick(cpu);
            break;
        case APIC_DELIVERY_STARTUP:
            events_post_sipi(&target->events, vector);
            interrupt_kick(cpu);
            break;
        default: // an SMI, which no guest may send, or a reserved mode
            return;
        }
    }
}

static void check_timer(vcpu_t *vcpu) {
    uint8_t vector = vapic_timer_expire(&vcpu->timer, vcpu_tsc(vcpu));
    if (vector) {
        interrupt_request(vcpu, vector, false);
    }
}

void interrupt_apic_written(vcpu_t *vcpu, uint32_t reg) {
    vapic_normalize(vcpu->apic, reg, (uint8_t)vcpu->cpu->apic_id);

    switch (reg) {
    case APIC_ICR_LOW:
        interrupt_send_ipi(vcpu);
        break;
    case APIC_TIMER_INITIAL:
        vapic_timer_start(&vcpu->timer, vcpu->apic, clock_rates(), vcpu_tsc(vcpu));
        vcpu->timer_changed = true;
        break;
    case APIC_TIMER_DIVIDE:
        check_timer(vcpu);
        vapic_timer_divide_written(&vcpu->timer, vcpu->apic, clock_rates(), vcpu_tsc(vcpu));
        vcpu->timer_changed = true;
        break;
    case APIC_LVT_TIMER:
        check_timer(vcpu);
        vapic_timer_lvt_written(&vcpu->timer, vcpu->apic, clock_rates());
        vcpu->timer_changed = true;
        break;
    case APIC_SVR: // may have masked every LVT entry
        check_timer(vcpu);
        vapic_timer_lvt_written(&vcpu->timer, vcpu->apic, clock_rates());
        vcpu->timer_changed = true;
        if (vcpu->guest->id == GUEST_0) {
            interrupt_set_local_sources(vcpu);
        }
        break;
    default:
        if (vcpu->guest->id == GUEST_0) {
            set_local_source_at(vcpu, reg);
        }
        break;
    }
}

uint32_t interrupt_apic_read(vcpu_t *vcpu, uint32_t reg) {
    if (reg == APIC_TIMER_CURRENT) {
        return vapic_timer_count(&vcpu->timer, vcpu->apic, clock_rates(), vcpu_tsc(vcpu));
    }
    return vapic_get(vcpu->apic, reg);
}

static void update_timer(vcpu_t *vcpu) {
    vcpu->timer_changed = false;
    check_timer(vcpu);
    apic_arm_timer(watch_deadline(vapic_timer_host_deadline(&vcpu->timer, vcpu_tsc_offset(vcpu))));
}

// One event per VM entry. The window exits bring the vCPU back here as soon as it
// can take the next. SDM Vol. 3C, "Event Injection", "Interrupt-Window Exiting and
// Virtual-Interrupt Delivery"
static void inject_waiting(vcpu_t *vcpu) {
    bool busy = vmcs_read(VMCS_ENTRY_INTR_INFO) & VMX_INTR_INFO_VALID;
    uint64_t blocking = vmcs_read(VMCS_GUEST_INTERRUPTIBILITY);
    bool shadow = blocking & (VMX_INTERRUPTIBILITY_STI | VMX_INTERRUPTIBILITY_MOV_SS);
    if (vcpu->nmi_pending && !busy && !shadow && !(blocking & VMX_INTERRUPTIBILITY_NMI)) {
        vmcs_write(VMCS_ENTRY_INTR_INFO,
                   VECTOR_NMI | VMX_INTR_TYPE_NMI << VMX_INTR_INFO_TYPE_SHIFT | VMX_INTR_INFO_VALID);
        vcpu->nmi_pending = false;
        busy = true;
    }
    bool closed = vcpu->extint_pending || vcpu->extint_held;
    if (closed && !busy && !shadow && (vmcs_read(VMCS_GUEST_RFLAGS) & RFLAGS_IF)) {
        if (vcpu->extint_pending) {
            vmcs_write(VMCS_ENTRY_INTR_INFO, vcpu->extint_vector
                                                 | VMX_INTR_TYPE_EXTERNAL << VMX_INTR_INFO_TYPE_SHIFT
                                                 | VMX_INTR_INFO_VALID);
        }
        vcpu->extint_pending = vcpu->extint_held = false;
        set_local_source_at(vcpu, APIC_LVT_LINT0);
    }
}

void interrupt_prepare_entry(vcpu_t *vcpu) {
    percpu_t *cpu = vcpu->cpu;
    if (vcpu->timer_changed) {
        update_timer(vcpu);
    }
    take_posted(vcpu);
    if (vcpu->requests_changed) {
        // The high byte is the vector in service, which only the CPU changes.
        uint64_t in_service = vmcs_read(VMCS_GUEST_INTR_STATUS) & 0xFF00;
        vmcs_write(VMCS_GUEST_INTR_STATUS, in_service | vapic_highest_request(vcpu->apic));
        vcpu->requests_changed = false;
    }
    if (vcpu->eoi_exits_changed) {
        for (uint32_t i = 0; i < EOI_EXIT_WORDS; i++) {
            vmcs_write(VMCS_EOI_EXIT_BITMAP(i), vcpu->eoi_exits[i]);
        }
        vcpu->eoi_exits_changed = false;
    }
    if (vcpu->guest->id == GUEST_0 && __atomic_exchange_n(&cpu->nmi_pending, false, __ATOMIC_RELAXED)) {
        vcpu->nmi_pending = !vcpu->parked;
    }
    if (vcpu->nmi_pending || vcpu->extint_pending || vcpu->extint_held) {
        inject_waiting(vcpu);
    }
    vcpu_set_proc_control(vcpu, VMX_PROC_NMI_WINDOW_EXITING, vcpu->nmi_pending);
    vcpu_set_proc_control(vcpu, VMX_PROC_INTERRUPT_WINDOW_EXITING, vcpu->extint_pending || vcpu->extint_held);
}

bool interrupt_waiting(const vcpu_t *vcpu) {
    return events_pending(&vcpu->events) || __atomic_load_n(&vcpu->posted.on, __ATOMIC_ACQUIRE)
           || (vcpu->guest->id == GUEST_0 && __atomic_load_n(&vcpu->cpu->nmi_pending, __ATOMIC_RELAXED));
}
