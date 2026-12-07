#ifndef MM_FRAME_ALLOC_H
#define MM_FRAME_ALLOC_H

#include <stdint.h>
#include "mm/page.h"
#include "status.h"

// Physical frame allocator over one contiguous pool.

typedef struct {
    uint64_t base_phys;         // physical address of frame 0
    uint64_t frame_count;
    uint64_t bitmap_frames;     // frames [0, bitmap_frames) hold the bitmap
    uint64_t free_frames;
    uint64_t first_free;        // no free frame has a lower index
    uint64_t *bitmap;           // virtual address of the bitmap (pool start)
} frame_alloc_t;


kstatus_t frame_alloc_init(frame_alloc_t *fa, uint64_t base_phys, uint64_t size, void *base_virt);
kstatus_t frame_alloc(frame_alloc_t *fa, uint64_t count, uint64_t align, uint64_t *phys_out);
kstatus_t frame_free(frame_alloc_t *fa, uint64_t phys, uint64_t count);

#endif // MM_FRAME_ALLOC_H
