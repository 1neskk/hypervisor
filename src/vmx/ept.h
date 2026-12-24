#ifndef VMX_EPT_H
#define VMX_EPT_H

#include <stdint.h>
#include "arch/mtrr.h"
#include "mm/holes.h"
#include "mm/pagetable.h"
#include "status.h"

// An EPT is a pagetable_t made with pt_format_ept.
// SDM Vol. 3C, "EPT Translation Mechanism"

// Identity-maps [0, limit) except the holes, with MTRR memory types that the
// guest's PAT still combines with. limit is at most 2^47. If a table allocation
// fails, the caller drops the half-built tree.
kstatus_t ept_map_identity(pagetable_t *ept, const mtrr_state_t *mtrr, uint64_t limit, const phys_holes_t *holes);

// Four-level walk, write-back tables, no accessed or dirty flags. The caller
// checks that IA32_VMX_EPT_VPID_CAP allows them.
uint64_t ept_pointer(const pagetable_t *ept);

#endif // VMX_EPT_H
