#include "acpi/mcfg.h"

// The window must end at or below 2^64. Base 0 is rejected too: firmware
// leaves an unused structure zeroed, and nothing decodes config space there.
static bool allocation_ok(const mcfg_allocation_t *alloc) {
    if (alloc->bus_start > alloc->bus_end || alloc->base_phys == 0) {
        return false;
    }
    uint64_t span = ((uint64_t)alloc->bus_end + 1) << ECAM_BUS_SHIFT;
    return alloc->base_phys <= UINT64_MAX - span;
}

kstatus_t mcfg_parse(const acpi_mcfg_t *mcfg, mcfg_ecam_t *out, size_t cap, uint32_t *count_out) {
    if (!mcfg || !count_out || (!out && cap)) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    uint32_t length = mcfg->header.length;
    if (length < sizeof(acpi_mcfg_t)) {
        return KSTATUS_MALFORMED;
    }
    uint32_t bytes = length - (uint32_t)sizeof(acpi_mcfg_t);
    if (bytes == 0 || bytes % sizeof(mcfg_allocation_t) != 0) {
        return KSTATUS_MALFORMED;
    }
    uint32_t count = bytes / (uint32_t)sizeof(mcfg_allocation_t);
    const mcfg_allocation_t *allocs = (const mcfg_allocation_t *)((const uint8_t *)mcfg + sizeof(acpi_mcfg_t));

    // Every window is checked before any is copied, so a malformed table
    // leaves out untouched.
    for (uint32_t i = 0; i < count; i++) {
        if (!allocation_ok(&allocs[i])) {
            return KSTATUS_MALFORMED;
        }
    }
    for (uint32_t i = 0; i < count && i < cap; i++) {
        out[i] = (mcfg_ecam_t){
            .base_phys = allocs[i].base_phys,
            .segment = allocs[i].segment,
            .bus_start = allocs[i].bus_start,
            .bus_end = allocs[i].bus_end,
        };
    }

    *count_out = count;
    if (out && count > cap) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    return KSTATUS_SUCCESS;
}
