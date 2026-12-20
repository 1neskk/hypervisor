#ifndef ARCH_PERCPU_H
#define ARCH_PERCPU_H

#include <stddef.h>
#include <stdint.h>
#include "acpi/acpi.h"
#include "kernel.h"
#include "mm/heap.h"
#include "mm/page.h"
#include "status.h"

// Each processor's own GDT, TSS and IST stacks, plus who it is, in one
// page-aligned area that its GS base points at.
//
// Why one GDT per CPU: LTR marks the TSS descriptor it loads busy, in the GDT
// itself, and LTR of a busy descriptor raises #GP (SDM Vol. 3A, "TSS
// Descriptor", "Initializing Multitasking", and the #GP conditions listed
// under Interrupt 13). So no two CPUs can load the same TSS descriptor, and
// each needs its own TSS anyway: the TSS holds the IST pointers, and two CPUs
// taking an NMI at once must not share a stack.
//
// From M3 these are each CPU's VMCS host state: HOST_GS_BASE is the area,
// HOST_TR_BASE its TSS and HOST_GDTR_BASE its GDT, so a VM exit lands on the
// right CPU's state (SDM Vol. 3C, "Host-State Area").

#define IST_STACK_SIZE 0x4000

typedef struct percpu {
    struct percpu *self; // GS:0 reads it back, so this_cpu() is one mov
    // Processor number: position in the MADT's usable-processor list, which is
    // also this CPU's vCPU number in every guest (invariant 3). Valid once
    // percpu_init() ran; 0 on the boot CPU until then.
    uint32_t index;
    uint32_t apic_id;
    // Physical address of this CPU's VMXON region, nonzero once the CPU is in
    // VMX root operation (vmm_cpu_on()).
    uint64_t vmxon_phys;
    gdt_t gdt;
    tss64_t tss;
    // IST stacks, top of each in the TSS. There are no guard pages: the HHDM
    // maps every frame, so a stack that overflows runs into the one below it.
    alignas(PAGE_SIZE) uint8_t ist_df[IST_STACK_SIZE];
    uint8_t ist_nmi[IST_STACK_SIZE];
    uint8_t ist_mc[IST_STACK_SIZE];
} percpu_t;

_Static_assert(offsetof(percpu_t, self) == 0, "this_cpu() reads the area from GS:0");
_Static_assert(offsetof(percpu_t, ist_df) == PAGE_SIZE, "GDT and TSS fit the area's first page");
_Static_assert(sizeof(percpu_t) % PAGE_SIZE == 0, "areas are whole pages");

// This CPU's area. Valid once the CPU loaded it: percpu_init_boot() on the boot
// CPU, percpu_init_ap() on the others. volatile because the compiler doesn't know a WRMSR moves what GS:0 reads.
static inline percpu_t *this_cpu(void) {
    percpu_t *self;
    __asm__ volatile("mov %%gs:0, %0" : "=r"(self) : : "memory");
    return self;
}

// Prepares and loads the boot CPU's area, then checks the CPU uses it. Runs
// before exception_init(): the IDT's IST gates need this TSS. The area is
// static, since no allocator exists yet.
kstatus_t percpu_init_boot(void);

// Numbers the boot CPU by its place in the MADT and prepares an area for every
// other usable processor, from the frame allocator. Those areas are not loaded:
// each AP loads its own when it starts. Runs once, on the boot CPU, after
// acpi_init().
kstatus_t percpu_init(const acpi_platform_t *platform, heap_t *heap);

// Loads the area percpu_init() prepared for this AP, found by its APIC ID, and
// checks the CPU uses it. Runs once on each AP, before the AP loads the IDT.
kstatus_t percpu_init_ap(void);

// How many areas percpu_init() prepared, one per usable MADT processor; 0
// before it ran.
uint32_t percpu_count(void);

// Processor `index`'s area, for index < percpu_count().
percpu_t *percpu_get(uint32_t index);

#endif // ARCH_PERCPU_H
