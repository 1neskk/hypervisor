#ifndef ARCH_MMU_H
#define ARCH_MMU_H

#include <stdint.h>

static inline uint64_t read_cr3(void) {
    uint64_t value;
    __asm__ volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

static inline void write_cr3(uint64_t pml4_phys) {
    __asm__ volatile("mov %0, %%cr3" : : "r"(pml4_phys) : "memory", "cc");
}

// Drops the TLB entry for virt's page, global or not, and every paging-structure
// cache entry. Reloading CR3 is faster for bulk invalidation.
static inline void invlpg(const volatile void *virt) {
    __asm__ volatile("invlpg (%0)" : : "r"(virt) : "memory", "cc");
}

#endif // ARCH_MMU_H
