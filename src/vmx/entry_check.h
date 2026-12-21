#ifndef VMX_ENTRY_CHECK_H
#define VMX_ENTRY_CHECK_H

#include <stdbool.h>
#include <stdint.h>
#include "vmx/caps.h"

// Hardware reports only that the controls, host state or guest state are wrong.
// This walks the same checks and names the rule that broke. Touches no hardware.

// The kernel passes a VMREAD wrapper, and tests pass a table.
typedef uint64_t (*vmcs_read_fn)(uint32_t field);

typedef struct {
    const char *check;   // the failed rule, one sentence a reader can act on
    const char *section; // SDM Vol. 3C section title the rule is from
    uint32_t    field;   // 0 if no single field is involved
    uint64_t    value;   // that field's value
} vmx_entry_problem_t;

// True, and fills *problem, for the first failed check in SDM order. A control it
// has no rules for counts as a failure. It can't check what VM entry reads from
// memory: the link pointer's target, and the PDPTEs without EPT.
bool vmx_entry_check(const vmx_caps_t *caps, uint32_t phys_bits, vmcs_read_fn read, vmx_entry_problem_t *problem);

#endif // VMX_ENTRY_CHECK_H
