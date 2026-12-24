#include "vmx/vapic.h"
#include "lib/muldiv.h"
#include "mem.h"

#define VECTOR_FIRST_VALID 16u // the APIC reports lower ones as errors

// Bits software may set in each LVT entry.
// SDM Vol. 3A, "Local Vector Table" (Figure 11-8)
#define LVT_TIMER_BITS  (APIC_LVT_VECTOR_MASK | APIC_LVT_MASKED | APIC_LVT_TIMER_MODE_MASK)
#define LVT_SOURCE_BITS (APIC_LVT_VECTOR_MASK | APIC_LVT_DELIVERY_MASK | APIC_LVT_MASKED)
#define LVT_LINT_BITS   (LVT_SOURCE_BITS | APIC_LVT_POLARITY_LOW | APIC_LVT_TRIGGER_LEVEL)
#define LVT_ERROR_BITS  (APIC_LVT_VECTOR_MASK | APIC_LVT_MASKED)

static const struct {
    uint32_t reg;
    uint32_t bits;
} lvt_entries[] = {
    {APIC_LVT_CMCI, LVT_SOURCE_BITS},  {APIC_LVT_TIMER, LVT_TIMER_BITS}, {APIC_LVT_THERMAL, LVT_SOURCE_BITS},
    {APIC_LVT_PMI, LVT_SOURCE_BITS},   {APIC_LVT_LINT0, LVT_LINT_BITS},  {APIC_LVT_LINT1, LVT_LINT_BITS},
    {APIC_LVT_ERROR, LVT_ERROR_BITS},
};
#define LVT_ENTRY_COUNT (sizeof lvt_entries / sizeof lvt_entries[0])

void vapic_reset(uint32_t *page, uint8_t apic_id) {
    uint32_t version = vapic_get(page, APIC_VERSION);
    memset(page, 0, XAPIC_SIZE);
    vapic_set(page, APIC_ID, (uint32_t)apic_id << APIC_ID_SHIFT);
    vapic_set(page, APIC_VERSION, version);
    vapic_set(page, APIC_DFR, APIC_DFR_RESET_VALUE);
    vapic_set(page, APIC_SVR, APIC_SVR_RESET_VALUE);
    for (uint32_t i = 0; i < LVT_ENTRY_COUNT; i++) {
        vapic_set(page, lvt_entries[i].reg, APIC_LVT_MASKED);
    }
}

// Without the EOI-suppression bit no guest turns off EOI broadcasts, which the
// virtual IOAPIC counts on.
void vapic_adopt(uint32_t *page) {
    vapic_set(page, APIC_VERSION, vapic_get(page, APIC_VERSION) & ~APIC_VERSION_EOI_SUPPRESSION);
    vapic_set(page, APIC_ICR_LOW, vapic_get(page, APIC_ICR_LOW) & ~ICR_SEND_PENDING);
}

static void normalize_lvt(uint32_t *page, uint32_t reg, uint32_t bits) {
    uint32_t value = vapic_get(page, reg) & bits;
    if (!vapic_enabled(page)) {
        value |= APIC_LVT_MASKED;
    }
    vapic_set(page, reg, value);
}

void vapic_normalize(uint32_t *page, uint32_t reg, uint8_t apic_id) {
    for (uint32_t i = 0; i < LVT_ENTRY_COUNT; i++) {
        // Turning the APIC off masks every entry.
        if (reg == lvt_entries[i].reg || (reg == APIC_SVR && !vapic_enabled(page))) {
            normalize_lvt(page, lvt_entries[i].reg, lvt_entries[i].bits);
        }
    }
    switch (reg) {
    case APIC_ID:
        vapic_set(page, reg, (uint32_t)apic_id << APIC_ID_SHIFT);
        break;
    case APIC_LDR:
        vapic_set(page, reg, vapic_get(page, reg) & 0xFFu << APIC_ID_SHIFT);
        break;
    case APIC_DFR:
        vapic_set(page, reg, vapic_get(page, reg) | APIC_DFR_RESERVED);
        break;
    case APIC_ESR:
        vapic_set(page, reg, 0); // the virtual APIC has no errors to report
        break;
    case APIC_ICR_LOW:
        vapic_set(page, reg, vapic_get(page, reg) & ~ICR_SEND_PENDING);
        break;
    default:
        break;
    }
}

// SDM Vol. 3A, "The Local APIC Block Diagram" (Table 11-1)
bool vapic_writable(uint32_t reg) {
    static const uint32_t regs[] = {APIC_ID, APIC_TPR, APIC_EOI, APIC_LDR, APIC_DFR, APIC_SVR, APIC_ESR,
                                    APIC_ICR_LOW, APIC_ICR_HIGH, APIC_TIMER_INITIAL, APIC_TIMER_DIVIDE};
    for (uint32_t i = 0; i < sizeof regs / sizeof regs[0]; i++) {
        if (reg == regs[i]) {
            return true;
        }
    }
    for (uint32_t i = 0; i < LVT_ENTRY_COUNT; i++) {
        if (reg == lvt_entries[i].reg) {
            return true;
        }
    }
    return false;
}

static uint32_t vector_reg(uint32_t first_reg, uint8_t vector) {
    return first_reg + vector / 32 * APIC_REG_STRIDE;
}

void vapic_request(uint32_t *page, uint8_t vector, bool level) {
    if (!vapic_enabled(page) || vector < VECTOR_FIRST_VALID) {
        return;
    }
    uint32_t bit = 1u << (vector % 32);
    uint32_t tmr = vapic_get(page, vector_reg(APIC_TMR, vector));
    vapic_set(page, vector_reg(APIC_TMR, vector), level ? tmr | bit : tmr & ~bit);
    vapic_set(page, vector_reg(APIC_IRR, vector), vapic_get(page, vector_reg(APIC_IRR, vector)) | bit);
}

uint8_t vapic_highest_request(const uint32_t *page) {
    for (uint32_t i = APIC_VECTOR_REGS; i-- > 0;) {
        uint32_t bits = vapic_get(page, APIC_IRR + i * APIC_REG_STRIDE);
        if (bits) {
            return (uint8_t)(i * 32 + 31 - (uint32_t)__builtin_clz(bits));
        }
    }
    return 0;
}

bool vapic_is_destination(const uint32_t *page, uint8_t destination, bool logical) {
    if (destination == APIC_BROADCAST) {
        return true;
    }
    if (!logical) {
        return vapic_get(page, APIC_ID) >> APIC_ID_SHIFT == destination;
    }
    uint8_t logical_id = (uint8_t)(vapic_get(page, APIC_LDR) >> APIC_ID_SHIFT);
    if (vapic_get(page, APIC_DFR) >> APIC_DFR_MODEL_SHIFT == APIC_DFR_MODEL_FLAT) {
        return (logical_id & destination) != 0;
    }
    // Cluster model: a cluster number, or all ones for each, and four members.
    uint8_t cluster = destination >> 4;
    return (cluster == 0xF || cluster == logical_id >> 4) && (logical_id & destination & 0xF) != 0;
}

bool vapic_is_ipi_target(const uint32_t *sender, const uint32_t *target, bool self) {
    uint32_t low = vapic_get(sender, APIC_ICR_LOW);
    switch (low & ICR_SHORTHAND_MASK) {
    case ICR_SHORTHAND_SELF:
        return self;
    case ICR_SHORTHAND_ALL:
        return true;
    case ICR_SHORTHAND_OTHERS:
        return !self;
    default:
        return vapic_is_destination(target, (uint8_t)(vapic_get(sender, APIC_ICR_HIGH) >> APIC_ID_SHIFT),
                                    (low & ICR_LOGICAL) != 0);
    }
}

// The divisor is 2 to the power of bits 3, 1 and 0, plus 1, and wraps to 1 at 111B.
// SDM Vol. 3A, "APIC Timer" (Figure 11-10)
static uint32_t timer_divisor(const uint32_t *page) {
    uint32_t value = vapic_get(page, APIC_TIMER_DIVIDE);
    uint32_t power = (value & 3) | (value >> 1 & 4);
    return 1u << ((power + 1) & 7);
}

static uint32_t timer_mode(uint32_t lvt) {
    return lvt & APIC_LVT_TIMER_MODE_MASK;
}

// The initial count in TSC ticks.
static uint64_t initial_ticks(const uint32_t *page, const clock_rates_t *rates) {
    uint64_t count = (uint64_t)vapic_get(page, APIC_TIMER_INITIAL) * timer_divisor(page);
    uint64_t ticks = mul_div(count, rates->tsc_hz, rates->apic_hz);
    return count && !ticks ? 1 : ticks;
}

void vapic_timer_start(vapic_timer_t *timer, const uint32_t *page, const clock_rates_t *rates, uint64_t now) {
    uint32_t mode = timer_mode(vapic_get(page, APIC_LVT_TIMER));
    if (mode == APIC_LVT_TIMER_TSC_DEADLINE) {
        return;
    }
    uint64_t ticks = initial_ticks(page, rates);
    timer->deadline = ticks ? now + ticks : 0;
    timer->period = mode == APIC_LVT_TIMER_PERIODIC ? ticks : 0;
    timer->divisor = timer_divisor(page);
}

void vapic_timer_set_deadline(vapic_timer_t *timer, const uint32_t *page, uint64_t deadline) {
    if (timer_mode(vapic_get(page, APIC_LVT_TIMER)) == APIC_LVT_TIMER_TSC_DEADLINE) {
        timer->deadline = deadline;
    }
}

uint64_t vapic_timer_deadline(const vapic_timer_t *timer) {
    return timer_mode(timer->lvt) == APIC_LVT_TIMER_TSC_DEADLINE ? timer->deadline : 0;
}

uint32_t vapic_timer_count(const vapic_timer_t *timer, const uint32_t *page, const clock_rates_t *rates, uint64_t now) {
    if (!timer->deadline || timer_mode(vapic_get(page, APIC_LVT_TIMER)) == APIC_LVT_TIMER_TSC_DEADLINE) {
        return 0;
    }
    uint64_t left;
    if (now < timer->deadline) {
        left = timer->deadline - now;
    } else if (timer->period) {
        left = timer->period - (now - timer->deadline) % timer->period;
    } else {
        return 0;
    }
    uint64_t count = mul_div(left, rates->apic_hz, rates->tsc_hz) / timer_divisor(page);
    return count > UINT32_MAX ? UINT32_MAX : (uint32_t)count;
}

uint8_t vapic_timer_expire(vapic_timer_t *timer, uint64_t now) {
    if (!timer->deadline || now < timer->deadline) {
        return 0;
    }
    if (timer->period) {
        timer->deadline += ((now - timer->deadline) / timer->period + 1) * timer->period;
    } else {
        timer->deadline = 0;
    }
    return timer->lvt & APIC_LVT_MASKED ? 0 : (uint8_t)(timer->lvt & APIC_LVT_VECTOR_MASK);
}

// SDM Vol. 3A, "APIC Timer" and "TSC-Deadline Mode"
void vapic_timer_lvt_written(vapic_timer_t *timer, uint32_t *page, const clock_rates_t *rates) {
    uint32_t lvt = vapic_get(page, APIC_LVT_TIMER);
    bool was_deadline = timer_mode(timer->lvt) == APIC_LVT_TIMER_TSC_DEADLINE;
    if ((timer_mode(lvt) == APIC_LVT_TIMER_TSC_DEADLINE) != was_deadline) {
        timer->deadline = 0;
        timer->period = 0;
        vapic_set(page, APIC_TIMER_INITIAL, 0);
    } else {
        bool reloads = timer->deadline && timer_mode(lvt) == APIC_LVT_TIMER_PERIODIC;
        timer->period = reloads ? initial_ticks(page, rates) : 0;
    }
    timer->lvt = lvt;
}

void vapic_timer_divide_written(vapic_timer_t *timer, const uint32_t *page, const clock_rates_t *rates, uint64_t now) {
    uint32_t divisor = timer_divisor(page);
    if (timer->deadline && timer_mode(timer->lvt) != APIC_LVT_TIMER_TSC_DEADLINE) {
        uint64_t left = now < timer->deadline ? timer->deadline - now : 0;
        timer->deadline = now + mul_div(left, divisor, timer->divisor);
        timer->period = timer->period ? initial_ticks(page, rates) : 0;
    }
    timer->divisor = divisor;
}

void vapic_timer_tsc_moves(vapic_timer_t *timer, uint64_t now, uint64_t delta) {
    if (timer->deadline && timer_mode(timer->lvt) != APIC_LVT_TIMER_TSC_DEADLINE) {
        uint64_t left = now < timer->deadline ? timer->deadline - now : 1;
        timer->deadline = now + delta + left;
    }
}

uint64_t vapic_timer_host_deadline(const vapic_timer_t *timer, uint64_t tsc_offset) {
    if (!timer->deadline || (timer->lvt & APIC_LVT_MASKED)) {
        return 0; // a masked timer catches up at the next write to it
    }
    uint64_t host = timer->deadline - tsc_offset;
    // The physical TSC won't get to a deadline beyond its last value.
    bool beyond = (int64_t)tsc_offset < 0 && host < timer->deadline;
    return beyond ? UINT64_MAX : host;
}
