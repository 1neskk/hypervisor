#ifndef ARCH_MMU_H
#define ARCH_MMU_H

#include <stdint.h>

static inline uint64_t read_cr3(void) {
    uint64_t value;
    __asm__ volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

// Switches to the PML4 at `pml4_phys` (only use for now).
static inline void write_cr3(uint64_t pml4_phys) {
    __asm__ volatile("mov %0, %%cr3" : : "r"(pml4_phys) : "memory", "cc");
}

// Invalidates the TLB entry for the page that contains `virt`, whatever its size,
// global or not, along with every paging-structure cache entry. For bulk TLB invalidation,
// reloading CR3 is faster. 
static inline void invlpg(const volatile void *virt) {
    __asm__ volatile("invlpg (%0)" : : "r"(virt) : "memory", "cc");
}

#endif // ARCH_MMU_H
