#ifndef GUEST_SWITCH_H
#define GUEST_SWITCH_H

#include <stdbool.h>
#include <stdint.h>
#include "guest/vcpu.h"
#include "status.h"

// The world switch. One processor asks for it, all of them leave their guest and
// meet, each swaps its registers, and all enter the other guest together.
// docs/architecture.md, "World switch"

typedef struct {
    uint64_t count, last, longest, sum; // TSC ticks from the request to the last processor's end
} switch_stats_t;

// Asks for a switch to the other guest, which happens before the caller enters its
// own again. limit_ms brings guest 0 back after that time, unless it is 0.
kstatus_t switch_request(uint64_t limit_ms);

// Whether this processor has to call switch_join().
bool switch_pending(void);

// Takes this processor through the switch. regs are the guest's, on the host stack.
// `current` is the other guest's vCPU afterwards.
void switch_join(guest_regs_t *regs);

// Ends guest 1's turn once its time is up. The boot CPU calls it now and then.
void switch_check_limit(void);

// Reads the statistics, and starts over if `clear`.
switch_stats_t switch_stats(bool clear);

#endif // GUEST_SWITCH_H
