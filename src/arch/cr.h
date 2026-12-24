#ifndef ARCH_CR_H
#define ARCH_CR_H

#include <stdbool.h>
#include <stdint.h>

// SDM Vol. 3A, "Control Registers"
#define CR0_PE (1ull << 0)  // protected mode
#define CR0_MP (1ull << 1)
#define CR0_EM (1ull << 2)
#define CR0_TS (1ull << 3)
#define CR0_ET (1ull << 4)  // reads as 1 on every CPU since the i486
#define CR0_NE (1ull << 5)  // native x87 error reporting; must be 1 in VMX operation
#define CR0_WP (1ull << 16)
#define CR0_AM (1ull << 18)
#define CR0_NW (1ull << 29)
#define CR0_CD (1ull << 30)
#define CR0_PG (1ull << 31) // paging

// VM entry and exit leave these alone. SDM Vol. 3C, "Loading Guest Control Registers,
// Debug Registers, and MSRs" and "Loading Host Control Registers, Debug Registers, MSRs"
#define CR0_CACHE_BITS (CR0_CD | CR0_NW)

// After power-up, reset or INIT: real mode, no paging.
// SDM Vol. 3A, "Processor State After Reset" (Table 10-1)
#define CR0_RESET_VALUE (CR0_CD | CR0_NW | CR0_ET)

// SDM Vol. 3A, "System Flags and Fields in the EFLAGS Register"
#define RFLAGS_CF          (1ull << 0)
#define RFLAGS_RESERVED_1  (1ull << 1)  // always 1
#define RFLAGS_PF          (1ull << 2)
#define RFLAGS_AF          (1ull << 4)
#define RFLAGS_ZF          (1ull << 6)
#define RFLAGS_SF          (1ull << 7)
#define RFLAGS_TF          (1ull << 8)
#define RFLAGS_IF          (1ull << 9)
#define RFLAGS_DF          (1ull << 10)
#define RFLAGS_OF          (1ull << 11)
#define RFLAGS_VM          (1ull << 17)
#define RFLAGS_RESERVED_MASK 0xFFFFFFFFFFC08028ull // bits 63:22, 15, 5 and 3 must be 0

// After power-up, reset or INIT.
// SDM Vol. 3A, "Processor State After Reset" (Table 10-1)
#define RFLAGS_RESET_VALUE  RFLAGS_RESERVED_1
#define DR7_RESET_VALUE     0x400ull
#define DR7_RESERVED_HIGH   0xFFFFFFFF00000000ull // SDM Vol. 3A, "Debug Control Register (DR7)"
#define RESET_SEGMENT_LIMIT 0xFFFFu
#define RESET_CS_SELECTOR   0xF000u
#define RESET_CS_BASE       0xFFFF0000ull
#define RESET_RIP           0xFFF0ull // CS base + RIP: the reset vector, 16 bytes below 4 GiB

// A SIPI's vector names the 4 KiB page an AP starts at in real mode: CS =
// vector << 8, CS base = vector << 12, IP = 0. SDM Vol. 3A, "MP Initialization
// Protocol Algorithm for MP Systems"
#define SIPI_VECTOR_SELECTOR_SHIFT 8
#define SIPI_VECTOR_BASE_SHIFT     12

// SDM Vol. 3A, "Control Registers"
#define CR4_PAE     (1ull << 5)
#define CR4_PGE     (1ull << 7)
#define CR4_LA57    (1ull << 12)
#define CR4_VMXE    (1ull << 13) // VMXON raises #UD while it is 0, and VMX operation locks it at 1
#define CR4_SMXE    (1ull << 14)
#define CR4_PCIDE   (1ull << 17)
#define CR4_OSXSAVE (1ull << 18) // XSAVE and XSETBV usable; CPUID.1:ECX.OSXSAVE reflects it
#define CR4_PKE     (1ull << 22) // user protection keys; CPUID.(EAX=7,ECX=0):ECX.OSPKE reflects it
#define CR4_CET     (1ull << 23)
#define CR4_PKS     (1ull << 24) // supervisor protection keys, through IA32_PKRS

static inline uint64_t read_cr0(void) {
    uint64_t value;
    __asm__ volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}

static inline void write_cr0(uint64_t value) {
    __asm__ volatile("mov %0, %%cr0" : : "r"(value) : "memory", "cc");
}

// Loads CD and NW from a guest's CR0, which VM entry doesn't.
static inline void load_cr0_cache_bits(uint64_t guest_cr0) {
    uint64_t cr0 = read_cr0();
    uint64_t wanted = (cr0 & ~CR0_CACHE_BITS) | (guest_cr0 & CR0_CACHE_BITS);
    if (wanted != cr0) {
        write_cr0(wanted);
    }
}

static inline uint64_t read_cr4(void) {
    uint64_t value;
    __asm__ volatile("mov %%cr4, %0" : "=r"(value));
    return value;
}

static inline void write_cr4(uint64_t value) {
    __asm__ volatile("mov %0, %%cr4" : : "r"(value) : "memory", "cc");
}

static inline void write_cr2(uint64_t value) {
    __asm__ volatile("mov %0, %%cr2" : : "r"(value) : "memory", "cc");
}

static inline uint64_t read_cr2(void) {
    uint64_t value;
    __asm__ volatile("mov %%cr2, %0" : "=r"(value));
    return value;
}

// SDM Vol. 3A, "Debug Registers"
#define DR6_RESET_VALUE 0xFFFF0FF0ull

#define DEBUG_REGISTER(n)                                                       \
    static inline uint64_t read_dr##n(void) {                                   \
        uint64_t value;                                                         \
        __asm__ volatile("mov %%dr" #n ", %0" : "=r"(value));                   \
        return value;                                                           \
    }                                                                           \
    static inline void write_dr##n(uint64_t value) {                            \
        __asm__ volatile("mov %0, %%dr" #n : : "r"(value) : "memory", "cc");     \
    }
DEBUG_REGISTER(0)
DEBUG_REGISTER(1)
DEBUG_REGISTER(2)
DEBUG_REGISTER(3)
DEBUG_REGISTER(6)
#undef DEBUG_REGISTER

static inline uint64_t read_dr7(void) {
    uint64_t value;
    __asm__ volatile("mov %%dr7, %0" : "=r"(value));
    return value;
}

// The state components XSAVE manages and the instructions they enable.
// SDM Vol. 3A, "Extended Control Registers (Including XCR0)"
#define XCR_XFEATURE_ENABLED_MASK 0u // the only XCR that XSETBV writes
#define XCR0_X87       (1ull << 0)  // must be 1; XCR0 after reset and INIT
#define XCR0_SSE       (1ull << 1)
#define XCR0_AVX       (1ull << 2)
#define XCR0_BNDREG    (1ull << 3)
#define XCR0_BNDCSR    (1ull << 4)
#define XCR0_OPMASK    (1ull << 5)
#define XCR0_ZMM_HI256 (1ull << 6)
#define XCR0_HI16_ZMM  (1ull << 7)
#define XCR0_TILECFG   (1ull << 17)
#define XCR0_TILEDATA  (1ull << 18)
#define XCR0_MPX       (XCR0_BNDREG | XCR0_BNDCSR)
#define XCR0_AVX512    (XCR0_OPMASK | XCR0_ZMM_HI256 | XCR0_HI16_ZMM)
#define XCR0_AMX       (XCR0_TILECFG | XCR0_TILEDATA)

// Whether XSETBV accepts value without #GP on a CPU that supports the
// components in supported (CPUID.(EAX=0DH,ECX=0):EDX:EAX).
static inline bool xcr0_valid(uint64_t value, uint64_t supported) {
    bool partial = (value & XCR0_MPX) != 0 && (value & XCR0_MPX) != XCR0_MPX;
    partial |= (value & XCR0_AVX512) != 0 && (value & XCR0_AVX512) != XCR0_AVX512;
    partial |= (value & XCR0_AMX) != 0 && (value & XCR0_AMX) != XCR0_AMX;
    return (value & ~supported) == 0
           && (value & XCR0_X87) != 0
           && !((value & XCR0_AVX) != 0 && (value & XCR0_SSE) == 0)
           && !((value & XCR0_AVX512) != 0 && (value & XCR0_AVX) == 0)
           && !partial;
}

// Needs CR4.OSXSAVE, which the VMM's host CR4 sets.
static inline void xsetbv(uint32_t xcr, uint64_t value) {
    __asm__ volatile("xsetbv" : : "c"(xcr), "a"((uint32_t)value), "d"((uint32_t)(value >> 32)) : "memory", "cc");
}

static inline uint64_t xgetbv(uint32_t xcr) {
    uint32_t low, high;
    __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(xcr));
    return (uint64_t)high << 32 | low;
}

// The area is 64-byte aligned, with room for every component in the mask, which XCR0
// has to have on. SDM Vol. 2D, "XSAVE—Save Processor Extended States"
static inline void xsave(void *area, uint64_t mask) {
    __asm__ volatile("xsave64 (%0)" : : "r"(area), "a"((uint32_t)mask), "d"((uint32_t)(mask >> 32)) : "memory", "cc");
}

static inline void xrstor(const void *area, uint64_t mask) {
    __asm__ volatile("xrstor64 (%0)" : : "r"(area), "a"((uint32_t)mask), "d"((uint32_t)(mask >> 32)) : "memory", "cc");
}

// SDM Vol. 2D, "WBINVD—Write Back and Invalidate Cache"
static inline void wbinvd(void) {
    __asm__ volatile("wbinvd" : : : "memory", "cc");
}

// SDM Vol. 2A, "CLFLUSH—Flush Cache Line"
static inline void clflush(const void *line) {
    __asm__ volatile("clflush (%0); mfence" : : "r"(line) : "memory", "cc");
}

#endif // ARCH_CR_H
