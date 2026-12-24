#ifndef VMX_VMM_H
#define VMX_VMM_H

#include <stdbool.h>
#include <stdint.h>
#include "boot_info.h"
#include "guest/vcpu.h"
#include "mm/holes.h"
#include "status.h"
#include "vmx/caps.h"

// Runs once, on the boot CPU, after clock_init(). Checks and reports its VMX
// capabilities, then prepares what every VMCS shares and guest 0's EPT, which
// leaves out the holes. apic_access_phys names a page that is one of them.
kstatus_t vmm_init(const phys_holes_t *holes, uint64_t apic_access_phys);

// Enters VMX root operation. Runs once on every CPU, after vmm_init() and after
// the CPU loaded its per-CPU area.
kstatus_t vmm_cpu_on(void);

// Resumes caller, the firmware context that called the kernel, as guest 0's vCPU
// here. Needs the console lock and releases it right before VMLAUNCH. Returns
// only on failure, with the lock held.
kstatus_t vmm_cpu_launch(const boot_caller_state_t *caller);

guest_t *vmm_guest0(void);

// Gives the vCPU a VMCS, makes both current on this CPU, and writes everything but
// the guest's register state.
kstatus_t vmm_vcpu_prepare(vcpu_t *vcpu);

// An empty EPT with the largest pages the CPU takes.
kstatus_t vmm_new_ept(pagetable_t *ept);

// Maps the APIC-access page where the guest expects its local APIC.
kstatus_t vmm_map_apic(guest_t *guest);

// Whether each VMCS holds its guest's supervisor shadow-stack state.
bool vmm_loads_cet(void);

// For CR0 writes and INITs the VMM emulates, where the CPU would flush the TLB.
// Without VPID, every VM entry does it anyway.
void vmm_flush_guest_tlb(void);

// Sets the boot CPU's VMX-preemption timer again after it ran out, for its next
// look for blocked DMA.
void vmm_restart_fault_poll(void);

// The boot CPU's, which every CPU's VMCS is built from.
const vmx_caps_t *vmm_caps(void);

// Prints what the entry checker finds wrong with the current VMCS after a failed
// VM entry. The caller holds the console lock.
void vmm_report_entry_failure(void);

#endif // VMX_VMM_H
