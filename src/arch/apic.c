#include "arch/apic.h"
#include "arch/tsc.h"
#include "mm/hhdm.h"

static uint64_t read_reg(uint32_t reg) {
    return rdmsr(X2APIC_MSR(reg));
}

static void write_reg(uint32_t reg, uint64_t value) {
    wrmsr(X2APIC_MSR(reg), value);
}

kstatus_t apic_read_firmware(uint32_t *page) {
    uint64_t base = rdmsr(IA32_APIC_BASE);
    uint64_t phys = base & IA32_APIC_BASE_ADDR_MASK;
    if (!(base & IA32_APIC_BASE_ENABLE) || (base & IA32_APIC_BASE_EXTD) || !hhdm_covers(phys, XAPIC_SIZE)) {
        return KSTATUS_NOT_SUPPORTED;
    }
    // The MTRRs make this page UC, which wins over the HHDM's write-back mapping.
    const volatile uint32_t *apic = phys_to_virt(phys);
    static const uint32_t regs[] = {
        APIC_ID, APIC_VERSION, APIC_TPR, APIC_LDR, APIC_DFR, APIC_SVR, APIC_ICR_LOW, APIC_ICR_HIGH,
        APIC_LVT_TIMER, APIC_LVT_THERMAL, APIC_LVT_PMI, APIC_LVT_LINT0, APIC_LVT_LINT1, APIC_LVT_ERROR,
        APIC_TIMER_INITIAL, APIC_TIMER_CURRENT, APIC_TIMER_DIVIDE,
    };
    for (uint32_t i = 0; i < sizeof regs / sizeof regs[0]; i++) {
        page[regs[i] / sizeof(uint32_t)] = apic[regs[i] / sizeof(uint32_t)];
    }
    uint32_t max_lvt = (apic[APIC_VERSION / sizeof(uint32_t)] >> APIC_VERSION_MAX_LVT_SHIFT) & APIC_VERSION_MAX_LVT_MASK;
    page[APIC_LVT_CMCI / sizeof(uint32_t)] = max_lvt >= APIC_VERSION_LVT_CMCI
                                                 ? apic[APIC_LVT_CMCI / sizeof(uint32_t)]
                                                 : APIC_LVT_MASKED;
    return KSTATUS_SUCCESS;
}

// An LVT entry can only be unmasked while the APIC is software-enabled.
// SDM Vol. 3A, "Local APIC State After It Has Been Software Disabled"
void apic_take_over(void) {
    wrmsr(IA32_APIC_BASE, rdmsr(IA32_APIC_BASE) | IA32_APIC_BASE_EXTD);
    write_reg(APIC_SVR, APIC_SVR_ENABLE | HOST_VECTOR_SPURIOUS);
    write_reg(APIC_TPR, 0);
    write_reg(APIC_LVT_ERROR, APIC_LVT_MASKED);
    write_reg(APIC_LVT_TIMER, APIC_LVT_MASKED);
    write_reg(APIC_TIMER_INITIAL, 0);
}

// Divide configuration 1011B: the timer counts once per input clock.
// SDM Vol. 3A, "APIC Timer"
#define TIMER_DIVIDE_BY_1 0xBu

uint64_t apic_measure_timer(uint64_t tsc_ticks) {
    write_reg(APIC_TIMER_DIVIDE, TIMER_DIVIDE_BY_1);
    write_reg(APIC_TIMER_INITIAL, UINT32_MAX);
    uint64_t start = rdtsc();
    uint64_t first = read_reg(APIC_TIMER_CURRENT);
    while (rdtsc() - start < tsc_ticks) {
        __builtin_ia32_pause();
    }
    uint64_t last = read_reg(APIC_TIMER_CURRENT);
    write_reg(APIC_TIMER_INITIAL, 0);
    return first - last;
}

// Unlike other WRMSRs, those to the APIC and to IA32_TSC_DEADLINE may complete
// before earlier stores are visible. SDM Vol. 3A, "MSR Access in x2APIC Mode"
static void order_stores(void) {
    __asm__ volatile("mfence; lfence" : : : "memory");
}

void apic_arm_timer(uint64_t tsc_deadline) {
    if (read_reg(APIC_LVT_TIMER) & APIC_LVT_MASKED) {
        write_reg(APIC_LVT_TIMER, APIC_LVT_TIMER_TSC_DEADLINE | HOST_VECTOR_TIMER);
        order_stores(); // the mode must be set before the deadline
    }
    wrmsr(IA32_TSC_DEADLINE, tsc_deadline);
}

void apic_set_local_source(uint32_t reg, uint32_t guest_lvt, uint8_t host_vector) {
    uint32_t delivery = (guest_lvt & APIC_LVT_DELIVERY_MASK) >> APIC_LVT_DELIVERY_SHIFT;
    uint32_t value = guest_lvt & ~APIC_LVT_VECTOR_MASK;
    if (delivery == APIC_DELIVERY_FIXED && host_vector) {
        value |= host_vector;
    } else if (delivery != APIC_DELIVERY_NMI && delivery != APIC_DELIVERY_EXTINT) {
        value = APIC_LVT_MASKED;
    }
    write_reg(reg, value);
}

static bool vector_bit(uint32_t first_reg, uint8_t vector) {
    return (read_reg(first_reg + vector / 32 * APIC_REG_STRIDE) >> (vector % 32)) & 1;
}

bool apic_in_service(uint8_t vector) {
    return vector_bit(APIC_ISR, vector);
}

bool apic_level_triggered(uint8_t vector) {
    return vector_bit(APIC_TMR, vector);
}

void apic_eoi(void) {
    write_reg(APIC_EOI, 0);
}

void apic_send_ipi(uint32_t apic_id, uint32_t command) {
    order_stores();
    write_reg(APIC_ICR_LOW, (uint64_t)apic_id << ICR_X2APIC_DEST_SHIFT | command | ICR_LEVEL_ASSERT);
}
