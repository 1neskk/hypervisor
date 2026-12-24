#ifndef ARCH_PERCPU_H
#define ARCH_PERCPU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "acpi/acpi.h"
#include "kernel.h"
#include "mm/heap.h"
#include "mm/page.h"
#include "status.h"

// One page-aligned area per CPU, which GS base and the VMCS host state point at.
// GDT and TSS are per CPU because LTR marks the descriptor busy, and because
// CPUs can't share IST stacks. SDM Vol. 3A, "TSS Descriptor"

#define IST_STACK_SIZE  0x4000
#define HOST_STACK_SIZE 0x4000

#define GUEST_COUNT 2

#define NMI_ASKS_RIP 1u // never a RIP of the VMM's

typedef struct percpu {
    struct percpu *self; // GS:0 reads it back, so this_cpu() is one mov
    // Position among the MADT's usable processors, and this CPU's vCPU number in
    // every guest. 0 on the boot CPU until percpu_init() ran.
    uint32_t index;
    uint32_t apic_id;
    bool boot_cpu; // the bootstrap processor
    // Nonzero once this CPU is in VMX root operation.
    uint64_t vmxon_phys;
    // vCPU `index` of each guest, and the one whose VMCS is current. Null until the
    // vCPU exists.
    struct vcpu *vcpus[GUEST_COUNT];
    struct vcpu *current;

    // Set just before the first VMLAUNCH. After that, an NMI in the VMM's IDT belongs
    // to guest 0, and IPIs to this CPU go through its vCPU. Other CPUs read it, so
    // use __atomic.
    bool guest_launched;

    // Up from the last check before VM entry until the next exit. An IPI is only
    // needed to reach a CPU while it is up. See interrupt_kick().
    bool in_guest;

    // Bit n is set if this processor has the n-th MSR of guest/state.c's list.
    uint32_t switched_msrs;

    // An NMI waits for guest 0. The NMI handler writes it, so use __atomic.
    bool nmi_pending;

    // Another CPU writes NMI_ASKS_RIP here and then sends an NMI. The NMI handler answers
    // with RIP, and guest 0 never sees that NMI. Use __atomic.
    uint64_t nmi_rip;

    gdt_t gdt;
    tss64_t tss;
    // The TSS points at the top of each. There are no guard pages, so a stack that
    // overflows runs into the one below it.
    alignas(PAGE_SIZE) uint8_t ist_df[IST_STACK_SIZE];
    uint8_t ist_nmi[IST_STACK_SIZE];
    uint8_t ist_mc[IST_STACK_SIZE];
    // Every VM exit on this CPU starts at its top, VMCS_HOST_RSP.
    alignas(16) uint8_t host_stack[HOST_STACK_SIZE];
} percpu_t;

_Static_assert(offsetof(percpu_t, self) == 0, "this_cpu() reads the area from GS:0");
_Static_assert(offsetof(percpu_t, ist_df) == PAGE_SIZE, "GDT and TSS fit the area's first page");
_Static_assert(sizeof(percpu_t) % PAGE_SIZE == 0, "areas are whole pages");

// Valid once the CPU loaded its area. volatile because the compiler doesn't know
// that a WRMSR moves what GS:0 reads.
static inline percpu_t *this_cpu(void) {
    percpu_t *self;
    __asm__ volatile("mov %%gs:0, %0" : "=r"(self) : : "memory");
    return self;
}

// Runs before exception_init(), because the IDT's IST gates need this TSS.
kstatus_t percpu_init_boot(void);

// Runs once, on the boot CPU, after acpi_init(). Prepares an area for every other
// usable processor, which each AP loads when it starts.
kstatus_t percpu_init(const acpi_platform_t *platform, heap_t *heap);

// Runs once on each AP, before the AP loads the IDT. Finds the area by APIC ID.
kstatus_t percpu_init_ap(void);

// 0 before percpu_init() ran.
uint32_t percpu_count(void);

// index must be below percpu_count().
percpu_t *percpu_get(uint32_t index);

#endif // ARCH_PERCPU_H
