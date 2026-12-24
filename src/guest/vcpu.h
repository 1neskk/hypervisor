#ifndef GUEST_VCPU_H
#define GUEST_VCPU_H

#include <stdbool.h>
#include <stdint.h>
#include "arch/percpu.h"
#include "guest/state.h"
#include "mm/pagetable.h"
#include "status.h"
#include "vmx/exit.h"
#include "vmx/startup.h"
#include "vmx/vapic.h"

// Guest 0 is the platform owner, which the firmware boots. Guest 1 is Linux.
enum {
    GUEST_0,
    GUEST_1,
};
_Static_assert(GUEST_1 + 1 == GUEST_COUNT, "percpu_t has one vCPU per guest");

#define GUEST_REGIONS_MAX 8

// What all vCPUs of one guest share. Read-only once the guest runs, except where
// noted.
typedef struct {
    uint32_t    id;
    uint16_t    vpid;
    pagetable_t ept;
    uint64_t    eptp;
    uint32_t    ept_generation; // see guest/trap.h. Use __atomic
    const struct mmio_region *regions[GUEST_REGIONS_MAX]; // see guest/mmio.h
    uint32_t    region_count;
    uint64_t    msr_bitmap_phys;
    uint64_t    io_bitmap_phys; // bitmap A's page, then B's
    uint32_t    pci_address;    // what the guest last wrote to port 0xCF8. Use __atomic
    // Added to the host's TSC, on top of what each vCPU set for itself. Changes only
    // while a world switch holds every processor.
    uint64_t    tsc_offset;
    uint64_t    frozen_tsc; // the guest's own TSC, where it stopped
} guest_t;

// A posted-interrupt descriptor. Any processor sets a vector's bit, then `on`, and
// the CPU moves the bits to the virtual APIC when HOST_VECTOR_POSTED arrives.
// SDM Vol. 3C, "Posted-Interrupt Processing"
#define PI_REQUEST_WORDS 4
typedef struct {
    alignas(64) uint64_t requests[PI_REQUEST_WORDS];
    uint32_t on; // bit 0 only
    uint32_t reserved[7];
} posted_t;
_Static_assert(sizeof(posted_t) == 64, "posted-interrupt descriptor size");

#define EOI_EXIT_WORDS 4

// vCPU n of a guest only ever runs on processor n. Only that processor touches it,
// except for `posted` and `events`.
typedef struct vcpu {
    posted_t      posted;
    vcpu_events_t events;
    guest_t      *guest;
    percpu_t     *cpu;
    bool          boot;     // the guest's boot processor
    bool          launched; // VMRESUME works, because VMLAUNCH has run
    bool          parked;   // between INIT and SIPI, when it executes nothing
    uint32_t      ept_generation; // the guest's at the last flush. Use __atomic
    uint64_t      vmcs_phys;
    uint32_t      proc_controls; // the VMCS field, which changes with the pending events

    uint32_t     *apic; // the virtual-APIC page
    uint64_t      apic_phys;
    vapic_timer_t timer;
    uint64_t      eoi_exits[EOI_EXIT_WORDS]; // vectors whose EOI exits, for level-triggered interrupts
    bool          eoi_exits_changed;
    bool          requests_changed; // the VMCS's requested vector is out of date
    bool          timer_changed;    // the physical timer has to be armed again
    bool          nmi_pending;
    bool          extint_pending;
    bool          extint_held;   // LINT0 stays masked until the guest can take an interrupt
    uint8_t       extint_vector; // from the 8259, which bypasses the virtual APIC

    uint64_t      tsc_adjust; // what the guest reads from IA32_TSC_ADJUST
    uint64_t      tsc_offset; // what the guest's own writes to its TSC add up to

    vcpu_state_t  state; // while the other guest runs
} vcpu_t;

// Allocates a vCPU for that processor. Its virtual APIC is all zeros.
kstatus_t vcpu_new(guest_t *guest, percpu_t *cpu, vcpu_t **out);

// Where the VMM reads a page of the guest's memory, or nullptr if the guest can't
// reach it or the HHDM doesn't cover it.
void *guest_page_virt(const guest_t *guest, uint64_t page_phys);

static inline vcpu_t *this_vcpu(void) {
    return this_cpu()->current;
}

// Host TSC plus this is the vCPU's TSC.
static inline uint64_t vcpu_tsc_offset(const vcpu_t *vcpu) {
    return vcpu->guest->tsc_offset + vcpu->tsc_offset;
}

uint64_t vcpu_tsc(const vcpu_t *vcpu);

// The guest wrote its TSC or IA32_TSC_ADJUST: moves the running vCPU's TSC.
void vcpu_move_tsc(vcpu_t *vcpu, uint64_t delta);

// Sets a segment register of the running vCPU and what the CPU caches of its
// descriptor. selector_field is VMCS_GUEST_ES_SEL or one of its siblings.
void vcpu_set_segment(uint32_t selector_field, uint16_t selector, uint64_t base, uint32_t limit,
                      uint32_t access_rights);

// Puts the running vCPU in the state after INIT, waiting for a SIPI.
void vcpu_init(vcpu_t *vcpu, guest_regs_t *regs);

// Starts a waiting vCPU in real mode at the SIPI vector's page.
void vcpu_start(vcpu_t *vcpu, uint8_t vector);

// Sets or clears a primary processor-based control of the running vCPU.
void vcpu_set_proc_control(vcpu_t *vcpu, uint32_t control, bool on);

#endif // GUEST_VCPU_H
