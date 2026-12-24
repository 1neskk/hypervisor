#include "mm/holes.h"
#include "mm/page.h"

kstatus_t phys_holes_add(phys_holes_t *holes, uint64_t base, uint64_t size) {
    if (!holes || size == 0 || ((base | size) & PAGE_MASK) || size > UINT64_MAX - base) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    for (uint32_t i = 0; i < holes->count; i++) {
        const phys_hole_t *hole = &holes->hole[i];
        if (base < hole->base + hole->size && hole->base < base + size) {
            return KSTATUS_ALREADY_EXISTS;
        }
    }
    if (holes->count == PHYS_HOLES_MAX) {
        return KSTATUS_OUT_OF_MEMORY;
    }

    holes->hole[holes->count++] = (phys_hole_t){.base = base, .size = size};
    return KSTATUS_SUCCESS;
}

bool phys_holes_contain(const phys_holes_t *holes, uint64_t addr) {
    for (uint32_t i = 0; i < holes->count; i++) {
        if (addr - holes->hole[i].base < holes->hole[i].size) {
            return true;
        }
    }
    return false;
}

uint64_t phys_holes_next_edge(const phys_holes_t *holes, uint64_t addr) {
    uint64_t edge = UINT64_MAX;
    for (uint32_t i = 0; i < holes->count; i++) {
        uint64_t start = holes->hole[i].base;
        uint64_t end = start + holes->hole[i].size;
        if (start > addr && start < edge) {
            edge = start;
        }
        if (end > addr && end < edge) {
            edge = end;
        }
    }
    return edge;
}
