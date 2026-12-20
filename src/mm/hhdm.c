#include "mm/hhdm.h"
#include "mm/page.h"

uint64_t hhdm_offset;
uint64_t hhdm_end;

kstatus_t hhdm_init(uint64_t offset) {
    // Offset must be in the higher-half and page-aligned.
    if (!(offset >> 63) || (offset & PAGE_MASK)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    hhdm_offset = offset;
    return KSTATUS_SUCCESS;
}

void hhdm_set_end(uint64_t end) {
    hhdm_end = end;
}

bool hhdm_covers(uint64_t phys, uint64_t len) {
    // Written so that phys + len never has to be computed: it can wrap.
    return len <= hhdm_end && phys <= hhdm_end - len;
}

// Raises *end to base + size, if that is higher. False if base + size wraps.
static bool raise_end(uint64_t *end, uint64_t base, uint64_t size) {
    uint64_t region_end = base + size;
    if (region_end < base) {
        return false;
    }
    if (region_end > *end) {
        *end = region_end;
    }
    return true;
}

kstatus_t hhdm_span(const boot_mem_region_t *map, uint64_t count, const boot_framebuffer_t *framebuffer,
                    uint64_t *span_out) {
    if ((!map && count) || !framebuffer || !span_out) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    uint64_t end = 0;
    for (uint64_t i = 0; i < count; i++) {
        if (!raise_end(&end, map[i].base, map[i].size)) {
            return KSTATUS_INVALID_ARGUMENT;
        }
    }
    if (framebuffer->base && !raise_end(&end, framebuffer->base, framebuffer->size)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    uint64_t span = (end + PAGE_SIZE_2M - 1) & ~(PAGE_SIZE_2M - 1);
    if (end == 0 || span < end) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    *span_out = span;
    return KSTATUS_SUCCESS;
}
