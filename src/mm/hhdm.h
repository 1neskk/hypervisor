#ifndef MM_HHDM_H
#define MM_HHDM_H

#include <stdint.h>
#include "boot_info.h"
#include "status.h"

extern uint64_t hhdm_offset;

// Where the HHDM ends.
extern uint64_t hhdm_end;

kstatus_t hhdm_init(uint64_t offset);

void hhdm_set_end(uint64_t end);

// True when all of physical [phys, phys + len) is inside the HHDM. Use it on
// addresses firmware hands over before reading them through phys_to_virt().
bool hhdm_covers(uint64_t phys, uint64_t len);

static inline void *phys_to_virt(uint64_t phys) {
    return (void *)(phys + hhdm_offset);
}

static inline uint64_t virt_to_phys(const void *virt) {
    return (uint64_t)virt - hhdm_offset;
}

kstatus_t hhdm_span(const boot_mem_region_t *map, uint64_t count, const boot_framebuffer_t *framebuffer,
                    uint64_t *span_out);

#endif // MM_HHDM_H
