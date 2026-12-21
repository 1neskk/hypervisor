#include "vmx/ept.h"
#include "mm/page.h"
#include "vmx/vmcs.h"

// The end of the lower canonical half. The tree checks guest-physical
// addresses as it checks linear ones, so it maps nothing at or above this.
#define EPT_LIMIT_MAX (1ull << (PT_LINEAR_BITS - 1))

static bool holes_valid(uint64_t limit, const ept_hole_t *holes, size_t count) {
    for (size_t i = 0; i < count; i++) {
        uint64_t base = holes[i].base, size = holes[i].size;
        if (size == 0 || ((base | size) & PAGE_MASK) || base > limit || size > limit - base) {
            return false;
        }
        for (size_t j = 0; j < i; j++) {
            if (base < holes[j].base + holes[j].size && holes[j].base < base + size) {
                return false;
            }
        }
    }
    return true;
}

static bool in_hole(const ept_hole_t *holes, size_t count, uint64_t addr) {
    for (size_t i = 0; i < count; i++) {
        if (addr - holes[i].base < holes[i].size) {
            return true;
        }
    }
    return false;
}

// The lowest address above addr where a hole starts or ends, or UINT64_MAX.
static uint64_t hole_next_edge(const ept_hole_t *holes, size_t count, uint64_t addr) {
    uint64_t edge = UINT64_MAX;
    for (size_t i = 0; i < count; i++) {
        uint64_t end = holes[i].base + holes[i].size;
        if (holes[i].base > addr && holes[i].base < edge) {
            edge = holes[i].base;
        }
        if (end > addr && end < edge) {
            edge = end;
        }
    }
    return edge;
}

// Identity-maps [start, end) with one memory type, if the run is not empty.
// The EPT memory-type encodings are the MTRR ones.
static kstatus_t map_run(pagetable_t *ept, uint64_t start, uint64_t end, uint8_t type) {
    if (start == end) {
        return KSTATUS_SUCCESS;
    }
    uint64_t flags = EPTE_RWX | ((uint64_t)type << EPTE_MEM_TYPE_SHIFT);
    return pagetable_map(ept, start, start, end - start, flags);
}

kstatus_t ept_map_identity(pagetable_t *ept, const mtrr_state_t *mtrr, uint64_t limit, const ept_hole_t *holes,
                           size_t hole_count) {
    if (!ept || ept->format != &pt_format_ept || !mtrr || (hole_count && !holes) || limit == 0
        || (limit & PAGE_MASK) || limit > EPT_LIMIT_MAX || limit > (1ull << mtrr->phys_bits)
        || !holes_valid(limit, holes, hole_count)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    // Between two consecutive edges (of an MTRR range or of a hole) the memory
    // type is one and the hole membership too. Neighboring mapped intervals of
    // one type join into a run, so pagetable_map() sees the longest range it
    // can and picks 1 GiB pages wherever the run is aligned to them.
    uint64_t run_start = 0, run_end = 0;
    uint8_t run_type = 0;
    for (uint64_t at = 0; at < limit;) {
        uint64_t end = mtrr_next_edge(mtrr, at);
        uint64_t hole_edge = hole_next_edge(holes, hole_count, at);
        end = end < hole_edge ? end : hole_edge;
        end = end < limit ? end : limit;

        bool mapped = !in_hole(holes, hole_count, at);
        uint8_t type = mtrr_type(mtrr, at);
        if (!mapped || at != run_end || type != run_type) {
            kstatus_t status = map_run(ept, run_start, run_end, run_type);
            if (kstatus_failed(status)) {
                return status;
            }
            run_start = run_end = at;
            run_type = type;
        }
        if (mapped) {
            run_end = end;
        }
        at = end;
    }
    return map_run(ept, run_start, run_end, run_type);
}

uint64_t ept_pointer(const pagetable_t *ept) {
    return ept->root_phys | VMX_EPTP_MEM_TYPE_WB | ((uint64_t)(PT_LEVELS - 1) << VMX_EPTP_WALK_LENGTH_SHIFT);
}
