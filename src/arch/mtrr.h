#ifndef ARCH_MTRR_H
#define ARCH_MTRR_H

#include <stdbool.h>
#include <stdint.h>
#include "arch/msr.h"
#include "status.h"

// The memory type range registers: the firmware's choice of memory type for
// every physical address. SDM Vol. 3A, "Memory Type Range Registers (MTRRs)".
// The VMM reads them once at boot and gives each page of a guest's EPT the
// type they give its range.

// Memory types. SDM Vol. 3A, "Memory Type Range Registers (MTRRs)", table
// "Memory Types That Can Be Encoded in MTRRs". 2, 3 and 7 to 255 are reserved:
// writing one to an MTRR raises #GP. EPT leaves and the EPTP use the same
// encodings (SDM Vol. 3C, "Memory Type Used for Translated Guest-Physical
// Addresses").
#define MTRR_TYPE_UC 0u // uncacheable
#define MTRR_TYPE_WC 1u // write combining
#define MTRR_TYPE_WT 4u // write-through
#define MTRR_TYPE_WP 5u // write-protected
#define MTRR_TYPE_WB 6u // write-back

// IA32_MTRRCAP: what this CPU implements. SDM Vol. 3A, "MTRR Feature
// Identification". The MSR exists when CPUID.01H:EDX.MTRR (bit 12) is set.
#define IA32_MTRRCAP      0x0FEu
#define IA32_MTRRCAP_VCNT 0xFFull     // bits 7:0: variable ranges implemented
#define IA32_MTRRCAP_FIX  (1ull << 8) // the fixed-range MTRRs exist

// IA32_MTRR_DEF_TYPE: the type of memory no range covers, and the enables.
// SDM Vol. 3A, "IA32_MTRR_DEF_TYPE MSR".
#define IA32_MTRR_DEF_TYPE      0x2FFu
#define IA32_MTRR_DEF_TYPE_TYPE 0xFFull      // bits 7:0
#define IA32_MTRR_DEF_TYPE_FE   (1ull << 10) // fixed-range MTRRs enabled
#define IA32_MTRR_DEF_TYPE_E    (1ull << 11) // MTRRs enabled; clear, all memory is UC

// The fixed ranges cover the first 1 MiB in 88 parts, one type byte each,
// eight to an MSR, the lowest address in the lowest byte. SDM Vol. 3A, "Fixed
// Range MTRRs".
#define IA32_MTRR_FIX64K_00000 0x250u // 8 x 64 KiB from 0
#define IA32_MTRR_FIX16K_80000 0x258u // 8 x 16 KiB from 0x80000
#define IA32_MTRR_FIX16K_A0000 0x259u // 8 x 16 KiB from 0xA0000
#define IA32_MTRR_FIX4K_C0000  0x268u // then one MSR per 8 x 4 KiB, up to
#define IA32_MTRR_FIX4K_F8000  0x26Fu // the last one, from 0xF8000
#define MTRR_FIXED_PER_MSR     8u
#define MTRR_FIXED_COUNT       88u
#define MTRR_FIXED_64K_BASE    0x00000ull
#define MTRR_FIXED_16K_BASE    0x80000ull
#define MTRR_FIXED_4K_BASE     0xC0000ull
#define MTRR_FIXED_END         0x100000ull // the fixed ranges end at 1 MiB
#define MTRR_FIXED_64K_SIZE    0x10000ull
#define MTRR_FIXED_16K_SIZE    0x4000ull
#define MTRR_FIXED_4K_SIZE     0x1000ull

// Variable range n: a base and type, and a mask and valid bit. An address A
// is in the range when (A & mask) == (base & mask). Both fields hold bits
// MAXPHYADDR-1:12. SDM Vol. 3A, "Variable Range MTRRs".
#define IA32_MTRR_PHYSBASE(n)    (0x200u + 2u * (n))
#define IA32_MTRR_PHYSMASK(n)    (0x201u + 2u * (n))
#define IA32_MTRR_PHYSBASE_TYPE  0xFFull     // bits 7:0
#define IA32_MTRR_PHYSMASK_VALID (1ull << 11)

// More variable ranges than this is KSTATUS_NOT_SUPPORTED.
#define MTRR_MAX_VARIABLE 32u

typedef struct {
    uint64_t base; // the range is [base, base + size)
    uint64_t size; // a power of two, base aligned to it
    uint8_t  type;
    bool     valid; // clear, the range matches nothing and the other fields are 0
} mtrr_variable_t;

// What the MTRRs say, decoded. Only the registers in effect are read: with E
// clear, nothing but the two enables; with fixed ranges off, fixed[] stays 0.
typedef struct {
    bool            enabled;        // IA32_MTRR_DEF_TYPE.E
    bool            fixed_enabled;  // IA32_MTRR_DEF_TYPE.FE and IA32_MTRRCAP.FIX
    uint8_t         default_type;
    uint8_t         fixed[MTRR_FIXED_COUNT]; // in address order: 8 x 64 KiB, 16 x 16 KiB, 64 x 4 KiB
    uint32_t        variable_count; // IA32_MTRRCAP.VCNT
    mtrr_variable_t variable[MTRR_MAX_VARIABLE];
    uint32_t        phys_bits;      // MAXPHYADDR the masks were decoded against
} mtrr_state_t;

// Reads the MTRRs through read_msr. The caller checks CPUID.01H:EDX.MTRR
// first, and passes MAXPHYADDR from CPUID.80000008H:EAX[7:0]: a mask read
// against any other width looks as if it had a gap. A reserved memory type in
// a register in effect is KSTATUS_MALFORMED. A valid variable range whose mask
// has a gap, so that it matches a repeating pattern of addresses, is
// KSTATUS_NOT_SUPPORTED, and so are more than MTRR_MAX_VARIABLE ranges. On
// failure *state is unchanged.
kstatus_t mtrr_read(mtrr_state_t *state, msr_read_fn read_msr, uint32_t phys_bits);

// The memory type the MTRRs give one physical address. SDM Vol. 3A, "MTRR
// Precedences".
uint8_t mtrr_type(const mtrr_state_t *state, uint64_t phys);

// The lowest address above phys where a fixed or valid variable range starts
// or ends, or UINT64_MAX if there is none. mtrr_type() is the same for every
// address in [phys, mtrr_next_edge(phys)).
uint64_t mtrr_next_edge(const mtrr_state_t *state, uint64_t phys);

// "UC", "WC", "WT", "WP", "WB", or "??" for a reserved type.
const char *mtrr_type_name(uint8_t type);

#endif // ARCH_MTRR_H
