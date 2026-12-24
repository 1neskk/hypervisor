#include "vmx/vapic.h"
#include <string.h>
#include "lib/muldiv.h"
#include "test.h"

#define PAGE_WORDS (XAPIC_SIZE / sizeof(uint32_t))

static uint32_t page[PAGE_WORDS];

// The target's version register, without the EOI-suppression bit, and its clocks.
#define VERSION 0x00060015u
static const clock_rates_t rates = {.tsc_hz = 3609600000, .apic_hz = 38400000};

static void reset(uint32_t *apic, uint8_t id, bool enabled) {
    memset(apic, 0xA5, XAPIC_SIZE);
    vapic_set(apic, APIC_VERSION, VERSION);
    vapic_reset(apic, id);
    if (enabled) {
        vapic_set(apic, APIC_SVR, APIC_SVR_ENABLE | 0xFF);
    }
}

// Writes a register the way exit.c does after the CPU stored the value.
static void write_reg(uint32_t *apic, uint32_t reg, uint32_t value) {
    vapic_set(apic, reg, value);
    vapic_normalize(apic, reg, (uint8_t)(vapic_get(apic, APIC_ID) >> APIC_ID_SHIFT));
}

static void test_reset(void) {
    reset(page, 0x48, false);
    for (uint32_t i = 0; i < PAGE_WORDS; i++) {
        uint32_t expected = 0;
        switch (i * sizeof(uint32_t)) {
        case APIC_ID:          expected = 0x48000000; break;
        case APIC_VERSION:     expected = VERSION; break;
        case APIC_DFR:         expected = 0xFFFFFFFF; break;
        case APIC_SVR:         expected = 0xFF; break;
        case APIC_LVT_CMCI:
        case APIC_LVT_TIMER:
        case APIC_LVT_THERMAL:
        case APIC_LVT_PMI:
        case APIC_LVT_LINT0:
        case APIC_LVT_LINT1:
        case APIC_LVT_ERROR:   expected = 0x10000; break;
        }
        CHECK_EQ(page[i], expected);
    }
    CHECK(!vapic_enabled(page));
}

static void test_normalize(void) {
    reset(page, 9, true);
    write_reg(page, APIC_LVT_TIMER, 0xFFFFFFFF);
    CHECK_EQ(vapic_get(page, APIC_LVT_TIMER), 0x000700FF);
    write_reg(page, APIC_LVT_LINT0, 0xFFFFFFFF);
    CHECK_EQ(vapic_get(page, APIC_LVT_LINT0), 0x0001A7FF); // no delivery status or remote IRR
    write_reg(page, APIC_LVT_LINT0, 0x700);
    CHECK_EQ(vapic_get(page, APIC_LVT_LINT0), 0x700);
    write_reg(page, APIC_LDR, 0x12345678);
    CHECK_EQ(vapic_get(page, APIC_LDR), 0x12000000);
    write_reg(page, APIC_DFR, 0);
    CHECK_EQ(vapic_get(page, APIC_DFR), 0x0FFFFFFF);
    write_reg(page, APIC_ESR, 0xFF);
    CHECK_EQ(vapic_get(page, APIC_ESR), 0);
    write_reg(page, APIC_ICR_LOW, 0x000C1000 | 0x41);
    CHECK_EQ(vapic_get(page, APIC_ICR_LOW), 0x000C0041);

    vapic_set(page, APIC_ID, 0xFF000000);
    vapic_normalize(page, APIC_ID, 9);
    CHECK_EQ(vapic_get(page, APIC_ID), 0x09000000);

    // Turning the APIC off masks every entry, and none can be unmasked until it is on.
    write_reg(page, APIC_SVR, 0xFF);
    CHECK_EQ(vapic_get(page, APIC_LVT_LINT0), 0x10700);
    write_reg(page, APIC_LVT_ERROR, 0xFE);
    CHECK_EQ(vapic_get(page, APIC_LVT_ERROR), 0x100FE);
    write_reg(page, APIC_SVR, 0x1FF);
    CHECK_EQ(vapic_get(page, APIC_LVT_LINT0), 0x10700);

    CHECK(vapic_writable(APIC_EOI) && vapic_writable(APIC_LVT_CMCI) && vapic_writable(APIC_TIMER_DIVIDE));
    CHECK(!vapic_writable(APIC_VERSION) && !vapic_writable(APIC_TIMER_CURRENT) && !vapic_writable(APIC_ISR));
    CHECK(!vapic_writable(APIC_EOI + 4) && !vapic_writable(0x90));
}

static void test_requests(void) {
    reset(page, 0, true);
    CHECK_EQ(vapic_highest_request(page), 0);
    vapic_request(page, 0x31, false);
    vapic_request(page, 0xEF, true);
    CHECK_EQ(vapic_highest_request(page), 0xEF);
    CHECK_EQ(vapic_get(page, APIC_IRR + 0x10), 1u << 0x11);
    CHECK_EQ(vapic_get(page, APIC_IRR + 0x70), 1u << 0x0F);
    CHECK_EQ(vapic_get(page, APIC_TMR + 0x10), 0);
    CHECK_EQ(vapic_get(page, APIC_TMR + 0x70), 1u << 0x0F);
    vapic_request(page, 0xEF, false); // the vector now belongs to an edge source
    CHECK_EQ(vapic_get(page, APIC_TMR + 0x70), 0);

    reset(page, 0, true);
    vapic_request(page, 0x0F, false);
    CHECK_EQ(vapic_highest_request(page), 0);
    vapic_request(page, 0x10, false);
    CHECK_EQ(vapic_highest_request(page), 0x10);
    reset(page, 0, false);
    vapic_request(page, 0x31, false);
    CHECK_EQ(vapic_highest_request(page), 0);
}

static void test_destinations(void) {
    reset(page, 9, true);
    CHECK(vapic_is_destination(page, 9, false));
    CHECK(!vapic_is_destination(page, 8, false));
    CHECK(vapic_is_destination(page, 0xFF, false) && vapic_is_destination(page, 0xFF, true));

    // Flat: one bit per processor.
    vapic_set(page, APIC_LDR, 0x04000000);
    CHECK(vapic_is_destination(page, 0x06, true));
    CHECK(!vapic_is_destination(page, 0x03, true));
    CHECK(!vapic_is_destination(page, 0, true));

    // Cluster 2, member 1.
    write_reg(page, APIC_DFR, 0);
    vapic_set(page, APIC_LDR, 0x22000000);
    CHECK(vapic_is_destination(page, 0x23, true));
    CHECK(!vapic_is_destination(page, 0x2D, true));
    CHECK(!vapic_is_destination(page, 0x12, true));
    CHECK(vapic_is_destination(page, 0xF2, true));

    static uint32_t sender[PAGE_WORDS];
    reset(sender, 1, true);
    static const struct {
        uint32_t low;
        bool self, other;
    } shorthands[] = {{ICR_SHORTHAND_SELF, true, false}, {ICR_SHORTHAND_ALL, true, true}, {ICR_SHORTHAND_OTHERS, false, true}};
    for (size_t i = 0; i < sizeof shorthands / sizeof *shorthands; i++) {
        vapic_set(sender, APIC_ICR_LOW, shorthands[i].low | 0x40);
        CHECK_EQ(vapic_is_ipi_target(sender, sender, true), shorthands[i].self);
        CHECK_EQ(vapic_is_ipi_target(sender, page, false), shorthands[i].other);
    }
    vapic_set(sender, APIC_ICR_LOW, 0x40);
    vapic_set(sender, APIC_ICR_HIGH, 0x09000000);
    CHECK(vapic_is_ipi_target(sender, page, false));
    CHECK(!vapic_is_ipi_target(sender, sender, true));
    vapic_set(sender, APIC_ICR_LOW, ICR_LOGICAL | 0x40);
    CHECK(!vapic_is_ipi_target(sender, page, false));
}

static void set_lvt(vapic_timer_t *timer, uint32_t value, uint64_t now) {
    write_reg(page, APIC_LVT_TIMER, value);
    vapic_timer_expire(timer, now);
    vapic_timer_lvt_written(timer, page, &rates);
}

static void test_timer(void) {
    vapic_timer_t timer = {.lvt = APIC_LVT_MASKED};
    reset(page, 0, true);

    // One-shot: 38,400 counts of 16 clocks are 16 ms, or 57,753,600 TSC ticks.
    set_lvt(&timer, 0x40, 1000);
    write_reg(page, APIC_TIMER_DIVIDE, 0x3);
    write_reg(page, APIC_TIMER_INITIAL, 38400);
    vapic_timer_start(&timer, page, &rates, 1000);
    CHECK_EQ(timer.deadline, 1000 + 57753600);
    CHECK_EQ(vapic_timer_count(&timer, page, &rates, 1000), 38400);
    CHECK_EQ(vapic_timer_count(&timer, page, &rates, 1000 + 57753600 / 4), 28800);
    CHECK_EQ(vapic_timer_expire(&timer, timer.deadline - 1), 0);
    CHECK_EQ(vapic_timer_expire(&timer, 1000 + 57753600), 0x40);
    CHECK_EQ(timer.deadline, 0);
    CHECK_EQ(vapic_timer_count(&timer, page, &rates, 99999999), 0);

    // Every divisor.
    static const struct {
        uint32_t value, divisor;
    } divisors[] = {{0x0, 2}, {0x1, 4}, {0x2, 8}, {0x3, 16}, {0x8, 32}, {0x9, 64}, {0xA, 128}, {0xB, 1}};
    for (size_t i = 0; i < sizeof divisors / sizeof *divisors; i++) {
        write_reg(page, APIC_TIMER_DIVIDE, divisors[i].value);
        write_reg(page, APIC_TIMER_INITIAL, 1000);
        vapic_timer_start(&timer, page, &rates, 0);
        CHECK_EQ(timer.deadline, 94000ull * divisors[i].divisor);
    }

    // Periodic: late expiries keep the phase, and a masked one is dropped.
    set_lvt(&timer, APIC_LVT_TIMER_PERIODIC | 0x41, 0);
    vapic_timer_start(&timer, page, &rates, 0);
    CHECK_EQ(timer.period, 94000);
    CHECK_EQ(vapic_timer_expire(&timer, 94000), 0x41);
    CHECK_EQ(timer.deadline, 188000);
    CHECK_EQ(vapic_timer_expire(&timer, 188000 + 94000 * 5 + 7), 0x41);
    CHECK_EQ(timer.deadline, 188000 + 94000 * 6);
    CHECK_EQ(vapic_timer_count(&timer, page, &rates, timer.deadline + 94000 / 2), 500);
    set_lvt(&timer, APIC_LVT_MASKED | APIC_LVT_TIMER_PERIODIC | 0x41, timer.deadline - 5);
    uint64_t missed = timer.deadline + 5;
    CHECK_EQ(vapic_timer_expire(&timer, missed), 0);
    set_lvt(&timer, APIC_LVT_TIMER_PERIODIC | 0x41, missed);
    CHECK_EQ(vapic_timer_expire(&timer, missed), 0);
    CHECK_EQ(vapic_timer_expire(&timer, timer.deadline), 0x41);

    // A count of 0 stops it.
    write_reg(page, APIC_TIMER_INITIAL, 0);
    vapic_timer_start(&timer, page, &rates, 5);
    CHECK_EQ(timer.deadline, 0);

    // TSC-deadline mode has its own trigger, and entering or leaving it disarms.
    write_reg(page, APIC_TIMER_INITIAL, 1000);
    vapic_timer_start(&timer, page, &rates, 5);
    vapic_timer_set_deadline(&timer, page, 77);
    CHECK(timer.deadline != 77);
    CHECK_EQ(vapic_timer_deadline(&timer), 0);
    set_lvt(&timer, APIC_LVT_TIMER_TSC_DEADLINE | 0x42, 6);
    CHECK_EQ(timer.deadline, 0);
    CHECK_EQ(vapic_get(page, APIC_TIMER_INITIAL), 0);
    vapic_timer_set_deadline(&timer, page, 5000);
    vapic_set(page, APIC_TIMER_INITIAL, 1000);
    vapic_timer_start(&timer, page, &rates, 5);
    CHECK_EQ(vapic_timer_deadline(&timer), 5000);
    CHECK_EQ(vapic_timer_count(&timer, page, &rates, 5), 0);
    CHECK_EQ(vapic_timer_expire(&timer, 4999), 0);
    CHECK_EQ(vapic_timer_expire(&timer, 5000), 0x42);
    CHECK_EQ(vapic_timer_deadline(&timer), 0);
    vapic_timer_set_deadline(&timer, page, 5000);
    set_lvt(&timer, 0x42, 6);
    CHECK_EQ(timer.deadline, 0);
}

// Older EDK2 firmware writes the count, then the divider, then periodic mode.
static void test_timer_changes_while_running(void) {
    vapic_timer_t timer = {.lvt = APIC_LVT_MASKED};
    reset(page, 0, true);
    set_lvt(&timer, 0x40, 0);
    write_reg(page, APIC_TIMER_INITIAL, 1000);
    vapic_timer_start(&timer, page, &rates, 0); // the divisor is 2 after a reset
    CHECK_EQ(timer.deadline, 188000);

    // The count goes on from where it was, at the new speed.
    write_reg(page, APIC_TIMER_DIVIDE, 0xB);
    vapic_timer_divide_written(&timer, page, &rates, 94000);
    CHECK_EQ(vapic_timer_count(&timer, page, &rates, 94000), 500);
    CHECK_EQ(timer.deadline, 94000 + 47000);

    // From one-shot to periodic it goes on too, and then reloads.
    set_lvt(&timer, APIC_LVT_TIMER_PERIODIC | 0x41, 100000);
    CHECK_EQ(timer.deadline, 141000);
    CHECK_EQ(vapic_timer_expire(&timer, 141000), 0x41);
    CHECK_EQ(timer.deadline, 141000 + 94000);
    write_reg(page, APIC_TIMER_DIVIDE, 0x0);
    vapic_timer_divide_written(&timer, page, &rates, 141000);
    CHECK_EQ(timer.deadline, 141000 + 188000);
    CHECK_EQ(timer.period, 188000);

    // Back to one-shot it ends, and a mode change doesn't start it again.
    set_lvt(&timer, 0x42, 141000);
    CHECK_EQ(vapic_timer_expire(&timer, 329000), 0x42);
    set_lvt(&timer, APIC_LVT_TIMER_PERIODIC | 0x41, 329000);
    CHECK_EQ(timer.deadline, 0);
    CHECK_EQ(timer.period, 0);

    // One that ran out before the divider changed fires at once.
    write_reg(page, APIC_TIMER_INITIAL, 1000);
    vapic_timer_start(&timer, page, &rates, 0);
    vapic_timer_divide_written(&timer, page, &rates, 188001);
    CHECK_EQ(vapic_timer_expire(&timer, 188001), 0x41);

    // The divider doesn't scale a TSC deadline.
    set_lvt(&timer, APIC_LVT_TIMER_TSC_DEADLINE | 0x43, 0);
    vapic_timer_set_deadline(&timer, page, 5000);
    write_reg(page, APIC_TIMER_DIVIDE, 0xA);
    vapic_timer_divide_written(&timer, page, &rates, 0);
    CHECK_EQ(timer.deadline, 5000);
}

static void test_tsc_moves(void) {
    vapic_timer_t timer = {.lvt = APIC_LVT_MASKED};
    reset(page, 0, true);
    set_lvt(&timer, APIC_LVT_TIMER_PERIODIC | 0x41, 0);
    write_reg(page, APIC_TIMER_INITIAL, 1000);
    vapic_timer_start(&timer, page, &rates, 1000000);

    // Half of the count is left, and stays, when the guest sets its TSC to 0.
    vapic_timer_tsc_moves(&timer, 1094000, -1094000ull);
    CHECK_EQ(timer.deadline, 94000);
    CHECK_EQ(timer.period, 188000);
    CHECK_EQ(vapic_timer_count(&timer, page, &rates, 0), 500);

    // One that has run out still fires, and at once.
    vapic_timer_tsc_moves(&timer, 94100, -94100ull);
    CHECK_EQ(vapic_timer_expire(&timer, 1), 0x41);

    // A TSC deadline is a value of the TSC, so the time left changes instead.
    set_lvt(&timer, APIC_LVT_TIMER_TSC_DEADLINE | 0x42, 0);
    vapic_timer_tsc_moves(&timer, 0, 100);
    CHECK_EQ(timer.deadline, 0);
    vapic_timer_set_deadline(&timer, page, 5000);
    vapic_timer_tsc_moves(&timer, 100, 1000);
    CHECK_EQ(timer.deadline, 5000);
}

static void test_host_deadline(void) {
    vapic_timer_t timer = {.deadline = 5000, .lvt = APIC_LVT_TIMER_TSC_DEADLINE | 0x42};
    CHECK_EQ(vapic_timer_host_deadline(&timer, 0), 5000);
    CHECK_EQ(vapic_timer_host_deadline(&timer, 1000), 4000);
    CHECK_EQ(vapic_timer_host_deadline(&timer, -1000ull), 6000);
    // One that the physical TSC never reaches must not wrap into the past.
    timer.deadline = UINT64_MAX;
    CHECK_EQ(vapic_timer_host_deadline(&timer, 1000), UINT64_MAX - 1000);
    CHECK_EQ(vapic_timer_host_deadline(&timer, -1000ull), UINT64_MAX);
    timer.lvt |= APIC_LVT_MASKED;
    CHECK_EQ(vapic_timer_host_deadline(&timer, 0), 0);
    timer = (vapic_timer_t){.lvt = 0x42};
    CHECK_EQ(vapic_timer_host_deadline(&timer, -1000ull), 0);
}

static void test_mul_div(void) {
    CHECK_EQ(mul_div(UINT64_MAX, 7, 7), UINT64_MAX);
    CHECK_EQ(mul_div(1ull << 63, 1000, 3000), (1ull << 63) / 3);
    CHECK_EQ(mul_div(5, 0, 9), 0);
    CHECK_EQ(mul_div(UINT64_MAX, 2, 1), UINT64_MAX);
    CHECK_EQ(mul_div(1, 1, 0), UINT64_MAX);
}

int main(void) {
    test_reset();
    test_normalize();
    test_requests();
    test_destinations();
    test_timer();
    test_timer_changes_while_running();
    test_tsc_moves();
    test_host_deadline();
    test_mul_div();
    return test_result();
}
