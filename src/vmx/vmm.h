#ifndef VMX_VMM_H
#define VMX_VMM_H

#include <stdbool.h>
#include <stdint.h>
#include "boot_info.h"
#include "mm/holes.h"
#include "status.h"
#include "vmx/caps.h"

// Tags guest 0's TLB entries on every CPU. The VMM's own use VPID 0.
// SDM Vol. 3C, "Virtual-Processor Identifier (VPID)"
#define VMM_GUEST0_VPID 1u

// Runs once, on the boot CPU. Checks and reports its VMX capabilities, then
// prepares what every VMCS shares: guest 0's EPT, which leaves out the holes, the
// MSR bitmap and the controls.
kstatus_t vmm_init(const phys_holes_t *holes);

// Enters VMX root operation. Runs once on every CPU, after vmm_init() and after
// the CPU loaded its per-CPU area.
kstatus_t vmm_cpu_on(void);

// Resumes caller, the firmware context that called the kernel, as guest 0's vCPU
// here. Needs the console lock and releases it right before VMLAUNCH. Returns
// only on failure, with the lock held.
kstatus_t vmm_cpu_launch(const boot_caller_state_t *caller);

// For CR0 writes and INITs the VMM emulates, where the CPU would flush the TLB.
// Without VPID, every VM entry does it anyway.
void vmm_flush_guest_tlb(void);

// Sets the boot CPU's VMX-preemption timer again after it ran out, for its next
// look for blocked DMA.
void vmm_restart_fault_poll(void);

// Where the VMM reads a page of guest 0's memory, or nullptr if the guest can't
// reach it or the HHDM doesn't cover it. As a pt_virt_fn it lets the VMM walk the
// guest's own page tables.
void *vmm_guest_page(uint64_t page_phys);

// Whether guest_phys is in the xAPIC page, which guest 0's EPT leaves out so that
// exit.c sees the guest's INITs and SIPIs.
bool vmm_traps_xapic(uint64_t guest_phys);

// Gives guest 0 the xAPIC page for good. True on the one CPU that does it. Others
// return at once, and their guests exit again until the page is there.
bool vmm_untrap_xapic(void);

// The boot CPU's, which every CPU's VMCS is built from.
const vmx_caps_t *vmm_caps(void);

// Prints what the entry checker finds wrong with the current VMCS after a failed
// VM entry. The caller holds the console lock.
void vmm_report_entry_failure(void);

#endif // VMX_VMM_H
