#include "arch/mtrr.h"
#include "mm/page.h"
#include "mm/pagetable.h"

// The fixed-range MSRs in address order. Byte k of the m-th one is fixed range
// 8m + k. SDM Vol. 3A, "Fixed Range MTRRs", table "Address Mapping for
// Fixed-Range MTRRs".
static const uint32_t fixed_msrs[] = {
    IA32_MTRR_FIX64K_00000,
    IA32_MTRR_FIX16K_80000,
    IA32_MTRR_FIX16K_A0000,
    IA32_MTRR_FIX4K_C0000,
    IA32_MTRR_FIX4K_C0000 + 1,
    IA32_MTRR_FIX4K_C0000 + 2,
    IA32_MTRR_FIX4K_C0000 + 3,
    IA32_MTRR_FIX4K_C0000 + 4,
    IA32_MTRR_FIX4K_C0000 + 5,
    IA32_MTRR_FIX4K_C0000 + 6,
    IA32_MTRR_FIX4K_F8000,
};
_Static_assert(IA32_MTRR_FIX4K_C0000 + 7 == IA32_MTRR_FIX4K_F8000, "the 4 KiB fixed-range MSRs are consecutive");
_Static_assert(sizeof(fixed_msrs) / sizeof(fixed_msrs[0]) * MTRR_FIXED_PER_MSR == MTRR_FIXED_COUNT,
               "eleven MSRs of eight ranges each");

// Where each block of fixed ranges starts in fixed[].
#define FIRST_16K ((MTRR_FIXED_16K_BASE - MTRR_FIXED_64K_BASE) / MTRR_FIXED_64K_SIZE)
#define FIRST_4K  (FIRST_16K + (MTRR_FIXED_4K_BASE - MTRR_FIXED_16K_BASE) / MTRR_FIXED_16K_SIZE)
_Static_assert(FIRST_4K + (MTRR_FIXED_END - MTRR_FIXED_4K_BASE) / MTRR_FIXED_4K_SIZE == MTRR_FIXED_COUNT,
               "the three blocks fill fixed[] exactly");

static bool valid_type(uint64_t type) {
    return type == MTRR_TYPE_UC || type == MTRR_TYPE_WC || type == MTRR_TYPE_WT || type == MTRR_TYPE_WP
           || type == MTRR_TYPE_WB;
}

// The fixed range holding phys, which is below MTRR_FIXED_END.
static unsigned fixed_index(uint64_t phys) {
    if (phys < MTRR_FIXED_16K_BASE) {
        return (unsigned)((phys - MTRR_FIXED_64K_BASE) / MTRR_FIXED_64K_SIZE);
    }
    if (phys < MTRR_FIXED_4K_BASE) {
        return (unsigned)(FIRST_16K + (phys - MTRR_FIXED_16K_BASE) / MTRR_FIXED_16K_SIZE);
    }
    return (unsigned)(FIRST_4K + (phys - MTRR_FIXED_4K_BASE) / MTRR_FIXED_4K_SIZE);
}

static uint64_t fixed_size(uint64_t phys) {
    if (phys < MTRR_FIXED_16K_BASE) {
        return MTRR_FIXED_64K_SIZE;
    }
    return phys < MTRR_FIXED_4K_BASE ? MTRR_FIXED_16K_SIZE : MTRR_FIXED_4K_SIZE;
}

// One PHYSBASE and PHYSMASK pair. An address A matches when
// (A & mask) == (base & mask), so the addresses that match vary only in the
// bits the mask leaves clear. When those bits are all below the lowest mask
// bit, the range is one block of 2^k bytes; a clear bit above a set one would
// make it repeat, which the SDM discourages and this decoder refuses.
static kstatus_t decode_variable(uint64_t base_msr, uint64_t mask_msr, uint32_t phys_bits, mtrr_variable_t *out) {
    *out = (mtrr_variable_t){0};
    if (!(mask_msr & IA32_MTRR_PHYSMASK_VALID)) {
        return KSTATUS_SUCCESS;
    }

    uint64_t addr_bits = ((1ull << phys_bits) - 1) & ~PAGE_MASK; // bits MAXPHYADDR-1:12
    uint64_t mask = mask_msr & addr_bits;
    uint64_t free_bits = (~mask & addr_bits) | PAGE_MASK;
    if (free_bits & (free_bits + 1)) {
        return KSTATUS_NOT_SUPPORTED;
    }
    uint64_t type = base_msr & IA32_MTRR_PHYSBASE_TYPE;
    if (!valid_type(type)) {
        return KSTATUS_MALFORMED;
    }

    out->base = base_msr & mask;
    out->size = free_bits + 1;
    out->type = (uint8_t)type;
    out->valid = true;
    return KSTATUS_SUCCESS;
}

kstatus_t mtrr_read(mtrr_state_t *state, msr_read_fn read_msr, uint32_t phys_bits) {
    if (!state || !read_msr || phys_bits <= PAGE_SHIFT || phys_bits > PT_MAX_PHYS_BITS) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    mtrr_state_t s = {.phys_bits = phys_bits};
    uint64_t cap = read_msr(IA32_MTRRCAP);
    s.variable_count = (uint32_t)(cap & IA32_MTRRCAP_VCNT);
    if (s.variable_count > MTRR_MAX_VARIABLE) {
        return KSTATUS_NOT_SUPPORTED;
    }

    // SDM Vol. 3A, "MTRR Initialization": a reset clears E and leaves every
    // other MTRR bit undefined, so with E clear nothing else is read, and
    // nothing else needs to be: all memory is UC.
    uint64_t def = read_msr(IA32_MTRR_DEF_TYPE);
    s.enabled = def & IA32_MTRR_DEF_TYPE_E;
    if (!s.enabled) {
        *state = s;
        return KSTATUS_SUCCESS;
    }
    s.default_type = (uint8_t)(def & IA32_MTRR_DEF_TYPE_TYPE);
    if (!valid_type(s.default_type)) {
        return KSTATUS_MALFORMED;
    }

    s.fixed_enabled = (def & IA32_MTRR_DEF_TYPE_FE) && (cap & IA32_MTRRCAP_FIX);
    for (unsigned m = 0; s.fixed_enabled && m < sizeof(fixed_msrs) / sizeof(fixed_msrs[0]); m++) {
        uint64_t types = read_msr(fixed_msrs[m]);
        for (unsigned k = 0; k < MTRR_FIXED_PER_MSR; k++) {
            uint8_t type = (uint8_t)(types >> (8 * k));
            if (!valid_type(type)) {
                return KSTATUS_MALFORMED;
            }
            s.fixed[m * MTRR_FIXED_PER_MSR + k] = type;
        }
    }

    for (uint32_t n = 0; n < s.variable_count; n++) {
        kstatus_t status = decode_variable(read_msr(IA32_MTRR_PHYSBASE(n)), read_msr(IA32_MTRR_PHYSMASK(n)),
                                           phys_bits, &s.variable[n]);
        if (kstatus_failed(status)) {
            return status;
        }
    }

    *state = s;
    return KSTATUS_SUCCESS;
}

uint8_t mtrr_type(const mtrr_state_t *state, uint64_t phys) {
    if (!state->enabled) {
        return MTRR_TYPE_UC;
    }
    if (state->fixed_enabled && phys < MTRR_FIXED_END) {
        return state->fixed[fixed_index(phys)];
    }

    // Every type is below 8, so one bit per type records which ones matched.
    uint32_t seen = 0;
    uint8_t type = 0;
    for (uint32_t n = 0; n < state->variable_count; n++) {
        const mtrr_variable_t *v = &state->variable[n];
        if (v->valid && phys - v->base < v->size) {
            seen |= 1u << v->type;
            type = v->type;
        }
    }
    if (!seen) {
        return state->default_type;
    }
    if (seen == 1u << type) {
        return type; // one range, or several of one type
    }
    if (seen == ((1u << MTRR_TYPE_WT) | (1u << MTRR_TYPE_WB))) {
        return MTRR_TYPE_WT;
    }
    // A UC match wins over anything. The SDM leaves every other mix undefined,
    // and UC is the one type that cannot be wrong for a device.
    return MTRR_TYPE_UC;
}

uint64_t mtrr_next_edge(const mtrr_state_t *state, uint64_t phys) {
    uint64_t edge = UINT64_MAX;
    if (!state->enabled) {
        return edge;
    }
    if (state->fixed_enabled && phys < MTRR_FIXED_END) {
        edge = (phys & ~(fixed_size(phys) - 1)) + fixed_size(phys);
    }
    for (uint32_t n = 0; n < state->variable_count; n++) {
        const mtrr_variable_t *v = &state->variable[n];
        if (!v->valid) {
            continue;
        }
        if (v->base > phys && v->base < edge) {
            edge = v->base;
        }
        uint64_t end = v->base + v->size;
        if (end > phys && end < edge) {
            edge = end;
        }
    }
    return edge;
}

const char *mtrr_type_name(uint8_t type) {
    switch (type) {
    case MTRR_TYPE_UC: return "UC";
    case MTRR_TYPE_WC: return "WC";
    case MTRR_TYPE_WT: return "WT";
    case MTRR_TYPE_WP: return "WP";
    case MTRR_TYPE_WB: return "WB";
    default: return "??";
    }
}
