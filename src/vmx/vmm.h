#ifndef VMX_VMM_H
#define VMX_VMM_H

#include <stdint.h>
#include "boot_info.h"
#include "status.h"
#include "vmx/caps.h"

// Guest 0's VPID. Every CPU tags guest 0's TLB entries with it; the VMM's own
// translations are VPID 0 (SDM Vol. 3C, "Virtual-Processor Identifier (VPID)").
#define VMM_GUEST0_VPID 1u

// Checks that the boot CPU can run the VMM and prints its VMX capability
// report. Then prepares what every CPU's VMCS shares: guest 0's identity EPT,
// which leaves out the VMM's memory blocks in the boot_info map, with memory
// types from the MTRRs; the MSR bitmap; and the VM-execution, VM-exit and
// VM-entry controls. Runs once, on the boot CPU, from kernel_init().
kstatus_t vmm_init(const boot_info_t *boot_info);

// Puts this CPU in VMX root operation with a VMXON region of its own: enables
// VMXON in IA32_FEATURE_CONTROL if firmware left it unlocked, checks this CPU's
// VMX capabilities, sets the VMX-fixed bits of CR0 and CR4 and runs VMXON. Runs
// once on every CPU, after vmm_init() and after the CPU loaded its per-CPU area.
kstatus_t vmm_cpu_on(void);

// Builds this CPU's VMCS and resumes `caller`, the firmware context hvboot
// called the kernel from, as guest 0's vCPU on this CPU. Runs once on every
// CPU, after vmm_cpu_on(), with the console lock held (console.h): it releases
// the lock right before VMLAUNCH. Returns only on failure, with the lock held.
kstatus_t vmm_cpu_launch(const boot_caller_state_t *caller);

// Drops guest 0's cached translations on this CPU, as the CPU would after a
// CR0 write or an INIT that the VMM emulated. Without VPID, every VM entry
// drops them anyway.
void vmm_flush_guest_tlb(void);

// The boot CPU's VMX capabilities, which every CPU's VMCS is built from.
const vmx_caps_t *vmm_caps(void);

// Prints what the in-tree entry checker finds wrong with the current VMCS, for
// a VM entry that failed. The caller holds the console lock.
void vmm_report_entry_failure(void);

#endif // VMX_VMM_H
