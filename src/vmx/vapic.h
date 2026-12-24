#ifndef VMX_VAPIC_H
#define VMX_VAPIC_H

#include <stdbool.h>
#include <stdint.h>
#include "arch/apic.h"

// A vCPU's virtual xAPIC. The CPU completes most accesses in the virtual-APIC page by
// itself. This does the rest: what a write means, an IPI's targets, and the timer.
// SDM Vol. 3C, "Virtual APIC State" and "Virtualizing Memory-Mapped APIC Accesses"

// The page has the layout of the xAPIC's own page. The CPU changes it only while
// the vCPU runs, so the vCPU's own processor can use plain accesses.
static inline uint32_t vapic_get(const uint32_t *page, uint32_t reg) {
    return page[reg / sizeof(uint32_t)];
}

static inline void vapic_set(uint32_t *page, uint32_t reg, uint32_t value) {
    page[reg / sizeof(uint32_t)] = value;
}

static inline bool vapic_enabled(const uint32_t *page) {
    return vapic_get(page, APIC_SVR) & APIC_SVR_ENABLE;
}

// The state after INIT, which keeps the version register.
// SDM Vol. 3A, "Local APIC State After Power-Up or Reset"
void vapic_reset(uint32_t *page, uint8_t apic_id);

// Turns the firmware's registers, as apic_read_firmware() copied them, into the
// virtual APIC the firmware goes on with.
void vapic_adopt(uint32_t *page);

// Fixes up a register the guest has just written, as the APIC would: reserved and
// read-only bits, and the mask bits of a disabled APIC.
void vapic_normalize(uint32_t *page, uint32_t reg, uint8_t apic_id);

// Whether software may write the register. The ones it can only read are the
// version, the in-service, trigger-mode and request bits, and the current count.
bool vapic_writable(uint32_t reg);

// Marks a vector as requested. A disabled APIC drops it.
void vapic_request(uint32_t *page, uint8_t vector, bool level);

// The highest requested vector, or 0 for none, since vectors 0 to 15 can't be.
uint8_t vapic_highest_request(const uint32_t *page);

// Whether an 8-bit xAPIC destination names this APIC.
// SDM Vol. 3A, "Determining IPI Destination"
bool vapic_is_destination(const uint32_t *page, uint8_t destination, bool logical);

// Whether the ICR value that sender holds names target. self says they are one.
bool vapic_is_ipi_target(const uint32_t *sender, const uint32_t *target, bool self);

typedef struct {
    uint64_t tsc_hz;
    uint64_t apic_hz; // the APIC timer's input clock
} clock_rates_t;

// In the guest's TSC, so a frozen guest's timer waits with it.
typedef struct {
    uint64_t deadline; // 0 while the timer is stopped
    uint64_t period;   // 0 unless periodic
    uint32_t lvt;      // the LVT entry it runs under
    uint32_t divisor;  // and the divider's setting
} vapic_timer_t;

// After a write to the initial count, whose LVT mode is not TSC-deadline.
void vapic_timer_start(vapic_timer_t *timer, const uint32_t *page, const clock_rates_t *rates, uint64_t now);

// After a write to IA32_TSC_DEADLINE. Any other LVT mode ignores it.
void vapic_timer_set_deadline(vapic_timer_t *timer, const uint32_t *page, uint64_t deadline);

// What IA32_TSC_DEADLINE reads, which is 0 in any other mode.
uint64_t vapic_timer_deadline(const vapic_timer_t *timer);

// What the current-count register reads.
uint32_t vapic_timer_count(const vapic_timer_t *timer, const uint32_t *page, const clock_rates_t *rates, uint64_t now);

// The vector to request if the timer ran out by now, unmasked, and 0 otherwise.
// Moves a periodic timer to its next deadline and stops any other.
uint8_t vapic_timer_expire(vapic_timer_t *timer, uint64_t now);

// After a write to the timer's LVT entry, and after vapic_timer_expire(), so an
// expiry before the write follows the old entry. Entering or leaving TSC-deadline
// mode stops the timer. Otherwise a running count goes on in the new mode.
void vapic_timer_lvt_written(vapic_timer_t *timer, uint32_t *page, const clock_rates_t *rates);

// After a write to the divider, which a running count goes on with.
void vapic_timer_divide_written(vapic_timer_t *timer, const uint32_t *page, const clock_rates_t *rates, uint64_t now);

// Before the guest's TSC, which reads now, moves by delta. A count takes no notice of
// the TSC, so its deadline moves too. IA32_TSC_DEADLINE's stays.
void vapic_timer_tsc_moves(vapic_timer_t *timer, uint64_t now, uint64_t delta);

// When the timer next needs an interrupt, in the physical TSC, or 0 for never.
// tsc_offset is what the guest's TSC is ahead by.
uint64_t vapic_timer_host_deadline(const vapic_timer_t *timer, uint64_t tsc_offset);

#endif // VMX_VAPIC_H
