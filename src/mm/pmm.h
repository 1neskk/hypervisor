#ifndef MM_PMM_H
#define MM_PMM_H

#include <stdint.h>
#include "boot_info.h"
#include "mm/page.h"
#include "status.h"

// Physical memory manager

kstatus_t pmm_init(const boot_info_t *boot_info);
kstatus_t pmm_alloc(uint64_t count, uint64_t align, uint64_t *phys_out);
void pmm_free(uint64_t phys, uint64_t count);

uint64_t pmm_free_frames(void);

// Catches a pool the loader did not map or reserve.
kstatus_t pmm_self_test(void);

#endif // MM_PMM_H
