#include "arch/idt.h"

idt_gate_t idt_make_gate(uint64_t handler, uint16_t selector, uint8_t ist, uint8_t type) {
    return (idt_gate_t){
        .offset_low  = (uint16_t)handler,
        .selector    = selector,
        .ist         = ist & IDT_GATE_IST_MASK,
        .type_attr   = IDT_GATE_PRESENT | (type & IDT_GATE_TYPE_MASK), // DPL 0
        .offset_mid  = (uint16_t)(handler >> 16),
        .offset_high = (uint32_t)(handler >> 32),
        .reserved    = 0,
    };
}

static uint8_t ist_for_vector(size_t vector) {
    switch (vector) {
    case VECTOR_DF:  return IST_DF;
    case VECTOR_NMI: return IST_NMI;
    case VECTOR_MC:  return IST_MC;
    default:         return 0;
    }
}

kstatus_t idt_build(idt_gate_t idt[IDT_ENTRIES], const uint64_t handlers[EXCEPTION_VECTORS],
                    uint16_t code_selector) {
    if (!idt || !handlers || !code_selector) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    for (size_t vector = 0; vector < EXCEPTION_VECTORS; vector++) {
        if (!handlers[vector]) {
            return KSTATUS_INVALID_ARGUMENT;
        }
    }

    for (size_t vector = 0; vector < IDT_ENTRIES; vector++) {
        idt[vector] = (idt_gate_t){0};
    }

    for (size_t vector = 0; vector < EXCEPTION_VECTORS; vector++) {
        idt[vector] = idt_make_gate(handlers[vector], code_selector, ist_for_vector(vector),
                                    IDT_GATE_TYPE_INTERRUPT);
    }

    return KSTATUS_SUCCESS;
}
