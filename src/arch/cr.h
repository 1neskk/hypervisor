#ifndef ARCH_CR_H
#define ARCH_CR_H

#include <stdint.h>

// CR4 bits the VMM sets. SDM Vol. 3A, "Control Registers".
#define CR4_VMXE (1ull << 13) // VMX enable: VMXON raises #UD while it is 0, and it can't be cleared in VMX operation

static inline uint64_t read_cr0(void) {
    uint64_t value;
    __asm__ volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}

static inline void write_cr0(uint64_t value) {
    __asm__ volatile("mov %0, %%cr0" : : "r"(value) : "memory", "cc");
}

static inline uint64_t read_cr4(void) {
    uint64_t value;
    __asm__ volatile("mov %%cr4, %0" : "=r"(value));
    return value;
}

static inline void write_cr4(uint64_t value) {
    __asm__ volatile("mov %0, %%cr4" : : "r"(value) : "memory", "cc");
}

#endif // ARCH_CR_H
