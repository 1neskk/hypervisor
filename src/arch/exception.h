#ifndef ARCH_EXCEPTION_H
#define ARCH_EXCEPTION_H

#include <stddef.h>
#include <stdint.h>
#include "status.h"

// Register state at exception entry, lowest address first.
typedef struct __attribute__((packed)) {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector;
    uint64_t error_code;    // 0 when the exception has none
    // Pushed by the CPU.
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
} exception_frame_t;

_Static_assert(sizeof(exception_frame_t)                == 22 * 8, "exception frame size");
_Static_assert(offsetof(exception_frame_t, vector)      == 15 * 8, "vector offset, see exception_entry.asm");
_Static_assert(offsetof(exception_frame_t, error_code)  == 16 * 8, "error code offset");
_Static_assert(offsetof(exception_frame_t, rip)         == 17 * 8, "CPU frame offset");

// Page-fault error code. CR2 holds the faulting linear address.
#define PF_ERR_PRESENT  (1u << 0)   // 1: protection violation; 0: page not present
#define PF_ERR_WRITE    (1u << 1)   // 1: write; 0: read
#define PF_ERR_USER     (1u << 2)   // 1: user-mode access; 0: supervisor
#define PF_ERR_RSVD     (1u << 3)   // a paging-structure entry has a reserved bit set
#define PF_ERR_FETCH    (1u << 4)   // instruction fetch (NX or SMEP)
#define PF_ERR_PK       (1u << 5)   // protection-key violation
#define PF_ERR_SS       (1u << 6)   // shadow-stack access
#define PF_ERR_HLAT     (1u << 7)   // HLAT paging
#define PF_ERR_SGX      (1u << 15)  // SGX access-control violation

#define SEL_ERR_EXT         (1u << 0)   // raised while delivering an external event
#define SEL_ERR_IDT         (1u << 1)   // index names an IDT gate
#define SEL_ERR_TI          (1u << 2)   // index is in the LDT (only when IDT is clear)
#define SEL_ERR_INDEX_MASK  0xFFF8u     // descriptor index, already shifted left by 3

// Builds the IDT and loads it with LIDT.
kstatus_t exception_init(uint16_t code_selector);

// Loads the IDT exception_init() built on this CPU. Every CPU shares the one
// table: its gates name the same code selector in every per-CPU GDT, and their
// IST slots index into whichever TSS the CPU has loaded.
void exception_load(void);

// Called by exception_entry.asm with the interrupted state.
void exception_dispatch(exception_frame_t *frame);

#endif // ARCH_EXCEPTION_H
