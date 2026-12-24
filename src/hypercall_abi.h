#ifndef HYPERCALL_ABI_H
#define HYPERCALL_ABI_H

// A guest checks CPUID leaf 40000000H first. VMCALL works at any privilege level.
// In:  RAX = HYPERCALL_*, RCX = HYPERCALL_MAGIC, RDX = the argument
// Out: RAX = 0, or a negative kstatus_t of src/status.h. RBX, RCX, RDX and RSI as listed

#define HYPERCALL_MAGIC 0x6C74637668ull // "hvctl"

// Out: RBX = the calling guest, RDX = the TSC's Hz, RSI = HYPERCALL_INFO_*
#define HYPERCALL_INFO        0
#define HYPERCALL_INFO_GUEST1 (1u << 0) // hv.cfg defines a guest 1

// Runs the other guest. The call returns once the caller's guest runs again. From
// guest 0, a nonzero argument brings guest 0 back after that many milliseconds.
#define HYPERCALL_SWITCH      1
#define HYPERCALL_NO_GUEST1   (-5) // KSTATUS_NOT_FOUND

// How long switches took, in TSC ticks, without the ones that booted guest 1.
// Out: RBX = count, RCX = the last, RDX = the longest, RSI = the sum. An argument of
// 1 then starts over.
#define HYPERCALL_STATS       2

#endif // HYPERCALL_ABI_H
