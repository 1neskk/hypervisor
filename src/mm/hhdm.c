#include "mm/hhdm.h"
#include "mm/page.h"

uint64_t hhdm_offset;

kstatus_t hhdm_init(uint64_t offset) {
    // Offset must be in the higher-half and page-aligned.
    if (!(offset >> 63) || (offset & PAGE_MASK)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    hhdm_offset = offset;
    return KSTATUS_SUCCESS;
}
