#ifndef VMX_EPT_H
#define VMX_EPT_H

#include <stddef.h>
#include <stdint.h>
#include "arch/mtrr.h"
#include "mm/pagetable.h"
#include "status.h"

// A guest's extended page tables: a pagetable_t made with pt_format_ept, which
// translates guest-physical addresses to host-physical ones. SDM Vol. 3C,
// "EPT Translation Mechanism".

// A range of host memory the guest must not reach, page-aligned: VMM memory
// (architecture invariant 6).
typedef struct {
    uint64_t base;
    uint64_t size;
} ept_hole_t;

// Maps guest-physical [0, limit) to the same host-physical addresses, read,
// write and execute, except the holes, which stay unmapped. Each page gets
// the memory type the MTRRs give its range, with IPAT clear, so the guest's
// PAT still combines with it (SDM Vol. 3C, "Memory Type Used for Translated
// Guest-Physical Addresses"). Each run of one type between holes is one
// pagetable_map() call, which picks the largest pages the run allows.
//
// ept is an empty tree made with pt_format_ept and the largest page the CPU's
// EPT has (IA32_VMX_EPT_VPID_CAP). limit is page-aligned and at most
// 2^mtrr->phys_bits and 2^47: the tree takes addresses as canonical, so a
// guest-physical address at or above 2^47 would read as the high half. Holes
// that are empty, unaligned, overlapping or past limit are
// KSTATUS_INVALID_ARGUMENT, refused before anything is mapped. A failed table
// allocation leaves the runs before it mapped; the caller drops the tree.
kstatus_t ept_map_identity(pagetable_t *ept, const mtrr_state_t *mtrr, uint64_t limit, const ept_hole_t *holes,
                           size_t hole_count);

// The EPTP for the tree: its PML4, a four-level walk, the paging structures
// accessed as write-back, and no accessed or dirty flags. The caller checks
// that IA32_VMX_EPT_VPID_CAP allows four-level walks and write-back.
uint64_t ept_pointer(const pagetable_t *ept);

#endif // VMX_EPT_H
