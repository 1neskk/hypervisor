#ifndef GUEST_WATCH_H
#define GUEST_WATCH_H

#include <stdint.h>

// Logs every few seconds where guest 0's boot processor is, until it starts another
// one. A boot that hangs before that leaves no other trace.
// docs/architecture.md, "Debugging and testing"

// Counts an exit before its handler runs. Only the boot CPU calls it.
void watch_count_exit(uint32_t reason);

// The boot CPU calls it now and then.
void watch_report(void);

// Another processor checks that the boot CPU still comes back to the VMM, which one
// that is stuck doesn't. Every processor calls this when its APIC timer has fired.
void watch_check(void);

// When this processor's APIC timer has to fire, if its vCPU needs it at that value of
// the host's TSC, or not at all if that is 0.
uint64_t watch_deadline(uint64_t vcpu_deadline);

// Any CPU calls it once guest 0 has started a processor.
void watch_end(void);

#endif // GUEST_WATCH_H
