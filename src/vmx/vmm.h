#ifndef VMX_VMM_H
#define VMX_VMM_H

#include "status.h"

// Checks that the boot CPU can run the VMM and prints its VMX capability
// report. Runs once, on the boot CPU, from kernel_init().
kstatus_t vmm_init(void);

// Puts this CPU in VMX root operation with a VMXON region of its own: enables
// VMXON in IA32_FEATURE_CONTROL if firmware left it unlocked, checks this CPU's
// VMX capabilities, sets the VMX-fixed bits of CR0 and CR4 and runs VMXON. Runs
// once on every CPU, after vmm_init() and after the CPU loaded its per-CPU area.
kstatus_t vmm_cpu_on(void);

#endif // VMX_VMM_H
