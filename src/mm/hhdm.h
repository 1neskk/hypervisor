#ifndef MM_HHDM_H
#define MM_HHDM_H

#include <stdint.h>
#include "status.h"

extern uint64_t hhdm_offset;

kstatus_t hhdm_init(uint64_t offset);

static inline void *phys_to_virt(uint64_t phys) {
    return (void *)(phys + hhdm_offset);
}

static inline uint64_t virt_to_phys(const void *virt) {
    return (uint64_t)virt - hhdm_offset;
}

#endif // MM_HHDM_H
