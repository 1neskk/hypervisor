#include "arch/ioapic.h"
#include "mm/hhdm.h"

static volatile uint32_t *window(uint64_t base_phys, uint32_t offset) {
    return phys_to_virt(base_phys + offset);
}

uint32_t ioapic_read(uint64_t base_phys, uint32_t reg) {
    *window(base_phys, IOAPIC_SELECT) = reg;
    return *window(base_phys, IOAPIC_WINDOW);
}

void ioapic_write(uint64_t base_phys, uint32_t reg, uint32_t value) {
    *window(base_phys, IOAPIC_SELECT) = reg;
    *window(base_phys, IOAPIC_WINDOW) = value;
}

void ioapic_end(uint64_t base_phys, uint8_t vector) {
    *window(base_phys, IOAPIC_EOI) = vector;
}
