#ifndef MM_HEAP_H
#define MM_HEAP_H

#include <stddef.h>
#include <stdint.h>
#include "mm/page.h"
#include "status.h"

// A first-fit allocator over one contiguous region. Blocks are a header, then
// the payload, and start 16-byte aligned, enough for max_align_t. Not locked.

#define HEAP_HEADER_SIZE 32
#define HEAP_MIN_SIZE 16
#define HEAP_ALIGN    16

typedef struct heap_block {
    struct heap_block *next;
    struct heap_block *prev;
    uint64_t size;           // a multiple of HEAP_ALIGN
    uint64_t flags;          // HEAP_BLOCK_FREE when the payload is unused
} heap_block_t;

_Static_assert(sizeof(heap_block_t) == HEAP_HEADER_SIZE, "the header must not shift the alignment");
_Static_assert(offsetof(heap_block_t, size) == 16, "heap_block_t layout");

#define HEAP_BLOCK_FREE (1ull << 0)

typedef struct {
    void *base;         // start of the region, page aligned
    uint64_t size;      // bytes in the region, page aligned
    heap_block_t *head; // first block in the region
    uint64_t free_bytes;
} heap_t;

kstatus_t heap_init(heap_t *heap, void *base, uint64_t size);

// First fit. The payload is 16-byte aligned and not zeroed.
kstatus_t heap_alloc(heap_t *heap, uint64_t size, void **out);

kstatus_t heap_free(heap_t *heap, void *ptr);

// Free payload bytes, headers and slack excluded.
uint64_t heap_free_bytes(const heap_t *heap);

#endif // MM_HEAP_H