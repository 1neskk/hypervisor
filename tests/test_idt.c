#include <string.h>
#include "arch/idt.h"
#include "test.h"

static uint64_t gate_handler(const idt_gate_t *gate) {
    return (uint64_t)gate->offset_high << 32 | (uint64_t)gate->offset_mid << 16 | gate->offset_low;
}

// The exact bytes the CPU reads, so a field-order or bit-split mistake fails
// here instead of as a triple fault.
static void test_make_gate_layout(void) {
    idt_gate_t gate = idt_make_gate(0xFFFFFFFF80123456, 0x08, IST_DF, IDT_GATE_TYPE_INTERRUPT);
    const uint8_t expected[16] = {
        0x56, 0x34,             // offset 15:0
        0x08, 0x00,             // selector
        0x01,                   // IST 1
        0x8E,                   // present, DPL 0, 64-bit interrupt gate
        0x12, 0x80,             // offset 31:16
        0xFF, 0xFF, 0xFF, 0xFF, // offset 63:32
        0x00, 0x00, 0x00, 0x00, // reserved
    };
    CHECK(memcmp(&gate, expected, sizeof(expected)) == 0);
}

static void test_make_gate_masks_fields(void) {
    idt_gate_t gate = idt_make_gate(0, 0x08, 0xFF, 0xFF);
    CHECK_EQ(gate.ist, IDT_GATE_IST_MASK);
    CHECK_EQ(gate.type_attr, IDT_GATE_PRESENT | IDT_GATE_TYPE_TRAP);
}

static void fill_handlers(uint64_t handlers[EXCEPTION_VECTORS]) {
    // Every vector differs in all three offset pieces.
    for (uint64_t vector = 0; vector < EXCEPTION_VECTORS; vector++) {
        handlers[vector] = 0xFFFF000000000000 | vector << 36 | vector << 20 | (0x100 + vector);
    }
}

static void test_build_exception_gates(void) {
    static idt_gate_t idt[IDT_ENTRIES];
    uint64_t handlers[EXCEPTION_VECTORS];
    fill_handlers(handlers);
    memset(idt, 0xAA, sizeof(idt));

    CHECK_EQ(idt_build(idt, handlers, 0x08), KSTATUS_SUCCESS);

    for (size_t vector = 0; vector < EXCEPTION_VECTORS; vector++) {
        const idt_gate_t *gate = &idt[vector];
        uint8_t ist = vector == VECTOR_DF ? IST_DF : vector == VECTOR_NMI ? IST_NMI : vector == VECTOR_MC ? IST_MC : 0;
        CHECK_EQ(gate_handler(gate), handlers[vector]);
        CHECK_EQ(gate->selector, 0x08);
        CHECK_EQ(gate->ist, ist);
        CHECK_EQ(gate->type_attr, IDT_GATE_PRESENT | IDT_GATE_TYPE_INTERRUPT);
        CHECK_EQ(gate->reserved, 0);
    }

    const idt_gate_t empty = {0};
    for (size_t vector = EXCEPTION_VECTORS; vector < IDT_ENTRIES; vector++) {
        CHECK(memcmp(&idt[vector], &empty, sizeof(empty)) == 0);
    }
}

static void test_build_rejects_bad_arguments(void) {
    static idt_gate_t idt[IDT_ENTRIES], before[IDT_ENTRIES];
    uint64_t handlers[EXCEPTION_VECTORS];
    fill_handlers(handlers);
    memset(idt, 0xAA, sizeof(idt));
    memcpy(before, idt, sizeof(idt));

    CHECK_EQ(idt_build(nullptr, handlers, 0x08), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(idt_build(idt, nullptr, 0x08), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(idt_build(idt, handlers, 0), KSTATUS_INVALID_ARGUMENT);

    handlers[VECTOR_PF] = 0;
    CHECK_EQ(idt_build(idt, handlers, 0x08), KSTATUS_INVALID_ARGUMENT);

    // A rejected build leaves the table as it was.
    CHECK(memcmp(idt, before, sizeof(idt)) == 0);
}

int main(void) {
    test_make_gate_layout();
    test_make_gate_masks_fields();
    test_build_exception_gates();
    test_build_rejects_bad_arguments();
    return test_result();
}
