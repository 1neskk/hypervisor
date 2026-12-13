#include "mm/heap.h"

static inline uint64_t round_up(uint64_t size) {
    return (size + HEAP_ALIGN - 1) & ~(uint64_t)(HEAP_ALIGN - 1);
}

// The block whose payload starts at `ptr`, or null if no block's does.
static heap_block_t *block_of(const heap_t *heap, const void *ptr) {
    if (!ptr || ((uintptr_t)ptr & (HEAP_ALIGN - 1))) {
        return nullptr;
    }

    const uint8_t *address = (const uint8_t *)ptr;
    for (heap_block_t *block = heap->head; block; block = block->next) {
        const uint8_t *payload = (const uint8_t *)block + HEAP_HEADER_SIZE;
        if (payload == address) {
            return block;
        }
        if (payload > address) {
            break;
        }
    }
    return nullptr;
}

kstatus_t heap_init(heap_t *heap, void *base, uint64_t size) {
    if (!heap || !base || (uintptr_t)base & PAGE_MASK || size & PAGE_MASK) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    if (size < HEAP_HEADER_SIZE + HEAP_MIN_SIZE
        || (uint64_t)(uintptr_t)base + size < (uint64_t)(uintptr_t)base) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    // One free block covers the whole region.
    heap_block_t *block = (heap_block_t *)base;
    block->next = nullptr;
    block->prev = nullptr;
    block->size = size - HEAP_HEADER_SIZE;
    block->flags = HEAP_BLOCK_FREE;

    heap->base = base;
    heap->size = size;
    heap->head = block;
    heap->free_bytes = block->size;
    return KSTATUS_SUCCESS;
}

// Takes a block out of the list. Only a merge does this: a block that is handed
// out stays in the list, marked used, so its neighbours are always reachable.
static void unlink(heap_t *heap, heap_block_t *block) {
    if (block->prev) {
        block->prev->next = block->next;
    } else {
        heap->head = block->next;
    }
    if (block->next) {
        block->next->prev = block->prev;
    }
}

// Absorbs the free block behind `block`, if there is one.
static void merge_forward(heap_t *heap, heap_block_t *block) {
    if (!block->next || (block->next->flags & HEAP_BLOCK_FREE) == 0) {
        return;
    }
    heap_block_t *next = block->next;
    block->size += HEAP_HEADER_SIZE + next->size;
    unlink(heap, next);
    heap->free_bytes += HEAP_HEADER_SIZE; // the header between them became payload
}

kstatus_t heap_alloc(heap_t *heap, uint64_t size, void **out) {
    if (!heap || !heap->base || !out || size == 0 || size > UINT64_MAX - HEAP_HEADER_SIZE) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    uint64_t need = round_up(size);
    heap_block_t *block = heap->head;
    while (block && ((block->flags & HEAP_BLOCK_FREE) == 0 || block->size < need)) {
        block = block->next;
    }
    if (!block) {
        return KSTATUS_OUT_OF_MEMORY;
    }

    uint64_t held = block->size;
    bool split = held >= need + HEAP_HEADER_SIZE + HEAP_MIN_SIZE;
    uint64_t leftover = split ? held - need - HEAP_HEADER_SIZE : 0;

    // The whole block leaves the free pool, and the tail comes back as its own.
    block->flags &= ~(uint64_t)HEAP_BLOCK_FREE;
    heap->free_bytes -= held;

    if (split) {
        heap_block_t *tail = (heap_block_t *)((uint8_t *)block + HEAP_HEADER_SIZE + need);
        tail->size = leftover;
        tail->flags = HEAP_BLOCK_FREE;
        block->size = need;

        // The tail goes in right behind the block being handed out, where the
        // caller's payload ends.
        tail->next = block->next;
        tail->prev = block;
        if (block->next) {
            block->next->prev = tail;
        }
        block->next = tail;
        heap->free_bytes += leftover;
        merge_forward(heap, tail);
    }

    *out = (void *)((uint8_t *)block + HEAP_HEADER_SIZE);
    return KSTATUS_SUCCESS;
}

kstatus_t heap_free(heap_t *heap, void *ptr) {
    if (!heap || !heap->base) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    heap_block_t *block = block_of(heap, ptr);
    if (!block || (block->flags & HEAP_BLOCK_FREE)) {
        return KSTATUS_INVALID_ARGUMENT; // not ours, or already free
    }

    block->flags |= HEAP_BLOCK_FREE;
    heap->free_bytes += block->size;

    // Merge with the free neighbours, which is what makes the hole grow instead
    // of fragmenting.
    merge_forward(heap, block);
    if (block->prev && (block->prev->flags & HEAP_BLOCK_FREE)) {
        heap_block_t *prev = block->prev;
        prev->size += HEAP_HEADER_SIZE + block->size;
        unlink(heap, block);
        heap->free_bytes += HEAP_HEADER_SIZE;
    }

    return KSTATUS_SUCCESS;
}

uint64_t heap_free_bytes(const heap_t *heap) {
    return heap && heap->base ? heap->free_bytes : 0;
}