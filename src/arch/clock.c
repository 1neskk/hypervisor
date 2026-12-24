#include "arch/clock.h"
#include "arch/apic.h"
#include "arch/cpuid.h"
#include "arch/io.h"
#include "arch/tsc.h"
#include "lib/muldiv.h"
#include "serial.h"

#define PM_TIMER_MASK 0x00FFFFFFu // the high byte may read as 0

// About 50 ms of the PM timer, which wraps after 4.7 s.
#define PM_WAIT_TICKS (PM_TIMER_HZ / 20)

// Reading the timer never takes this long, so it doesn't count.
#define PM_STUCK_TSC_TICKS (1ull << 34)

// CPUID's number replaces the measured one if they differ by less than one part in
// this many.
#define CPUID_TOLERANCE 100u

static clock_rates_t rates;

const clock_rates_t *clock_rates(void) {
    return &rates;
}

typedef struct {
    uint64_t tsc;
    uint32_t pm;
} sample_t;

// The best of several reads, because an SMI or the host of a nested VMM can land
// between the two clocks.
static sample_t sample(uint16_t port) {
    sample_t best = {0};
    uint64_t best_gap = UINT64_MAX;
    for (int i = 0; i < 16; i++) {
        uint64_t before = rdtsc();
        uint32_t pm = inl(port) & PM_TIMER_MASK;
        uint64_t gap = rdtsc() - before;
        if (gap < best_gap) {
            best_gap = gap;
            best = (sample_t){.tsc = before + gap / 2, .pm = pm};
        }
    }
    return best;
}

static bool close_to(uint64_t a, uint64_t b) {
    uint64_t difference = a > b ? a - b : b - a;
    return difference < b / CPUID_TOLERANCE;
}

// Leaf 15H gives the crystal's frequency, which also drives the APIC timer, and
// the TSC's ratio to it. Any of the three may be 0 for "unknown".
// SDM Vol. 3B, "Determining the Processor Base Frequency"
static cpuid_regs_t crystal_leaf(void) {
    if (cpuid(CPUID_LEAF_VENDOR, 0).eax < CPUID_LEAF_TSC_CRYSTAL) {
        return (cpuid_regs_t){0};
    }
    return cpuid(CPUID_LEAF_TSC_CRYSTAL, 0);
}

static void put_mhz(const char *name, uint64_t hz) {
    puts(name);
    putdec(hz / 1000000);
    puts(".");
    putdec(hz / 100000 % 10);
    putdec(hz / 10000 % 10);
    putdec(hz / 1000 % 10);
    puts(" MHz\n");
}

kstatus_t clock_init(const fadt_info_t *fadt) {
    const acpi_gas_t *timer = &fadt->pm_tmr;
    if (timer->space_id != ACPI_GAS_SPACE_SYSTEM_IO || timer->address == 0 || timer->address > UINT16_MAX) {
        puts("[clock] ERROR: There is no ACPI PM timer to measure the TSC against.\n");
        return KSTATUS_NOT_SUPPORTED;
    }
    uint16_t port = (uint16_t)timer->address;

    sample_t start = sample(port), end;
    do {
        if (rdtsc() - start.tsc > PM_STUCK_TSC_TICKS) {
            puts("[clock] ERROR: The ACPI PM timer doesn't count.\n");
            return KSTATUS_IO_ERROR;
        }
        end = sample(port);
    } while (((end.pm - start.pm) & PM_TIMER_MASK) < PM_WAIT_TICKS);
    rates.tsc_hz = mul_div(end.tsc - start.tsc, PM_TIMER_HZ, (end.pm - start.pm) & PM_TIMER_MASK);
    put_mhz("[clock] TSC, measured  ", rates.tsc_hz);

    cpuid_regs_t crystal = crystal_leaf();
    if (crystal.eax && crystal.ebx && crystal.ecx) {
        uint64_t tsc_hz = mul_div(crystal.ecx, crystal.ebx, crystal.eax);
        put_mhz("[clock] TSC, CPUID 15H ", tsc_hz);
        if (close_to(tsc_hz, rates.tsc_hz)) {
            rates.tsc_hz = tsc_hz;
        }
    }
    return KSTATUS_SUCCESS;
}

void clock_init_apic_timer(void) {
    uint64_t window = rates.tsc_hz / 100;
    uint64_t start = rdtsc();
    uint64_t ticks = apic_measure_timer(window);
    rates.apic_hz = mul_div(ticks, rates.tsc_hz, rdtsc() - start);
    put_mhz("[clock] APIC timer     ", rates.apic_hz);
    cpuid_regs_t crystal = crystal_leaf();
    if (crystal.ecx && close_to(crystal.ecx, rates.apic_hz)) {
        rates.apic_hz = crystal.ecx;
    }
}
