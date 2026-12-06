#ifndef ARCH_IDT_H
#define ARCH_IDT_H

#include <stddef.h>
#include <stdint.h>
#include "status.h"

// Exception vectors. 0-31 are reserved for the CPU; 15 and 22-31 have no
// assignment on Intel.
#define VECTOR_DE   0   // Divide error
#define VECTOR_DB   1   // Debug
#define VECTOR_NMI  2   // Non-maskable interrupt
#define VECTOR_BP   3   // Breakpoint (INT3)
#define VECTOR_OF   4   // Overflow (INTO)
#define VECTOR_BR   5   // BOUND range exceeded
#define VECTOR_UD   6   // Invalid opcode
#define VECTOR_NM   7   // Device not available (x87 with CR0.TS or EM set)
#define VECTOR_DF   8   // Double fault, error code always 0
#define VECTOR_CSO  9   // Coprocessor segment overrun, not raised since the i486
#define VECTOR_TS   10  // Invalid TSS
#define VECTOR_NP   11  // Segment not present
#define VECTOR_SS   12  // Stack-segment fault
#define VECTOR_GP   13  // General protection
#define VECTOR_PF   14  // Page fault
#define VECTOR_MF   16  // x87 floating-point error
#define VECTOR_AC   17  // Alignment check, error code always 0
#define VECTOR_MC   18  // Machine check
#define VECTOR_XM   19  // SIMD floating-point
#define VECTOR_VE   20  // Virtualization exception (EPT violations as #VE in a guest)
#define VECTOR_CP   21  // Control protection (CET)

#define EXCEPTION_VECTORS 32
#define IDT_ENTRIES       256

// Interrupt Stack Table slots.
// These three exceptions can arrive when the current stack is unusable
#define IST_DF  1
#define IST_NMI 2
#define IST_MC  3

// 64-bit mode IDT gate descriptor: 16 bytes per vector.
typedef struct __attribute__((packed)) {
    uint16_t offset_low;    // handler address bits 15:0
    uint16_t selector;      // code segment the handler runs in
    uint8_t  ist;           // bits 2:0 IST slot; bits 7:3 must be 0
    uint8_t  type_attr;     // bits 3:0 type, bit 4 zero, bits 6:5 DPL, bit 7 present
    uint16_t offset_mid;    // handler address bits 31:16
    uint32_t offset_high;   // handler address bits 63:32
    uint32_t reserved;      // must be 0
} idt_gate_t;

_Static_assert(sizeof(idt_gate_t)                   == 16, "IDT gate size");
_Static_assert(offsetof(idt_gate_t, ist)            == 4, "IDT gate IST offset");
_Static_assert(offsetof(idt_gate_t, type_attr)      == 5, "IDT gate type offset");
_Static_assert(offsetof(idt_gate_t, offset_mid)     == 6, "IDT gate offset 31:16");
_Static_assert(offsetof(idt_gate_t, offset_high)    == 8, "IDT gate offset 63:32");

// Gate types in 64-bit mode.
#define IDT_GATE_TYPE_INTERRUPT 0xE
#define IDT_GATE_TYPE_TRAP      0xF
#define IDT_GATE_TYPE_MASK      0x0F
#define IDT_GATE_PRESENT        0x80
#define IDT_GATE_IST_MASK       0x07

typedef struct __attribute__((packed)) {
    uint16_t limit;     // table size in bytes minus 1
    uint64_t base;
} idt_ptr_t;

_Static_assert(sizeof(idt_ptr_t) == 10, "IDTR operand size");

// Encodes a present, DPL 0 gate. The VMM has no ring 3, so no gate is ever
// reachable with INT n from a lower privilege level.
idt_gate_t idt_make_gate(uint64_t handler, uint16_t selector, uint8_t ist, uint8_t type);

// Fills all IDT_ENTRIES gates
kstatus_t idt_build(idt_gate_t idt[IDT_ENTRIES], const uint64_t handlers[EXCEPTION_VECTORS],
                    uint16_t code_selector);

#endif // ARCH_IDT_H
