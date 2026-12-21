#ifndef VMX_ENTRY_CHECK_H
#define VMX_ENTRY_CHECK_H

#include <stdbool.h>
#include <stdint.h>
#include "vmx/caps.h"

// The VM-entry checker: walks the checks VMLAUNCH and VMRESUME make on the
// current VMCS and names the first that fails. Hardware reports only "invalid
// control field", "invalid host-state field" or exit reason 33 (invalid guest
// state); this says which rule broke. Pure: it reads the VMCS through a
// callback and touches no hardware.

// Reads one VMCS field by its encoding. The kernel passes a VMREAD wrapper;
// tests pass a table.
typedef uint64_t (*vmcs_read_fn)(uint32_t field);

typedef struct {
    const char *check;   // the failed rule, one sentence a reader can act on
    const char *section; // SDM Vol. 3C section title the rule is from
    uint32_t    field;   // the VMCS field most involved, 0 if none
    uint64_t    value;   // that field's value
} vmx_entry_problem_t;

// Walks the VM-entry checks in SDM order (VMX controls, host state, guest
// state) against the VMCS `read` reads, and fills *problem with the first that
// fails. Returns true when one fails. Reads only fields that exist under the
// controls it has read so far (no VMCS_PROC_CONTROLS3 unless the primary
// controls activate tertiary ones, and so on), since a VMREAD of an
// unsupported field fails.
//
// What it assumes: the VMM runs in IA-32e mode and never in SMM; the CPU has
// 48-bit linear addresses (PT_LINEAR_BITS); and a control it has no rules for
// is a problem in itself ("... this checker does not cover"), so nothing it
// can't judge passes silently. It doesn't read memory, so it can't check what
// VM entry reads there: the VMCS link pointer's target, or the PDPTEs when EPT
// is off.
bool vmx_entry_check(const vmx_caps_t *caps, uint32_t phys_bits, vmcs_read_fn read, vmx_entry_problem_t *problem);

#endif // VMX_ENTRY_CHECK_H
