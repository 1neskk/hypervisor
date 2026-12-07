#include <stdbool.h>
#include <stddef.h>
#include "mm/frame_alloc.h"

#define BITS_PER_WORD 64

static void mark(frame_alloc_t *fa, uint64_t first, uint64_t count, bool allocated) {
    for (uint64_t frame = first; frame < first + count; frame++) {
        uint64_t bit = 1ull << (frame % BITS_PER_WORD);
        if (allocated) {
            fa->bitmap[frame / BITS_PER_WORD] |= bit;
        } else {
            fa->bitmap[frame / BITS_PER_WORD] &= ~bit;
        }
    }
}

static uint64_t next_word_start(uint64_t frame) {
    return (frame / BITS_PER_WORD + 1) * BITS_PER_WORD;
}

static uint64_t find_allocated(const frame_alloc_t *fa, uint64_t start, uint64_t end) {
    for (uint64_t frame = start; frame < end; frame = next_word_start(frame)) {
        uint64_t bits = fa->bitmap[frame / BITS_PER_WORD] >> (frame % BITS_PER_WORD);
        if (bits) {
            uint64_t hit = frame + (uint64_t)__builtin_ctzll(bits);
            return hit < end ? hit : end;
        }
    }
    return end;
}

static uint64_t find_free(const frame_alloc_t *fa, uint64_t start) {
    for (uint64_t frame = start; frame < fa->frame_count; frame = next_word_start(frame)) {
        uint64_t bits = ~fa->bitmap[frame / BITS_PER_WORD] >> (frame % BITS_PER_WORD);
        if (bits) {
            uint64_t hit = frame + (uint64_t)__builtin_ctzll(bits);
            return hit < fa->frame_count ? hit : fa->frame_count;
        }
    }
    return fa->frame_count;
}

static uint64_t align_frame(const frame_alloc_t *fa, uint64_t frame, uint64_t align_frames) {
    uint64_t base_pfn = fa->base_phys >> PAGE_SHIFT;
    uint64_t pfn = base_pfn + frame;
    return ((pfn + align_frames - 1) & ~(align_frames - 1)) - base_pfn;
}

kstatus_t frame_alloc_init(frame_alloc_t *fa, uint64_t base_phys, uint64_t size, void *base_virt) {
    if (!fa || !base_virt || ((base_phys | size | (uintptr_t)base_virt) & PAGE_MASK)) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    if (base_phys + size < base_phys) {
        return KSTATUS_INVALID_ARGUMENT; // wraps around the address space
    }

    uint64_t frame_count = size >> PAGE_SHIFT;
    uint64_t words = (frame_count + BITS_PER_WORD - 1) / BITS_PER_WORD;
    uint64_t bitmap_frames = (words * sizeof(uint64_t) + PAGE_SIZE - 1) >> PAGE_SHIFT;
    if (frame_count <= bitmap_frames) {
        return KSTATUS_INVALID_ARGUMENT; // no room for a single frame next to the bitmap
    }

    fa->base_phys = base_phys;
    fa->frame_count = frame_count;
    fa->bitmap_frames = bitmap_frames;
    fa->free_frames = frame_count - bitmap_frames;
    fa->first_free = bitmap_frames;
    fa->bitmap = base_virt;

    for (uint64_t word = 0; word < words; word++) {
        fa->bitmap[word] = 0;
    }
    // The bitmap's own frames are never handed out.
    mark(fa, 0, bitmap_frames, true);
    // Neither are the bits past the last frame, in the last word.
    mark(fa, frame_count, words * BITS_PER_WORD - frame_count, true);

    return KSTATUS_SUCCESS;
}

kstatus_t frame_alloc(frame_alloc_t *fa, uint64_t count, uint64_t align, uint64_t *phys_out) {
    if (!fa || !phys_out || count == 0 || align < PAGE_SIZE || (align & (align - 1))) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    if (count > fa->free_frames) {
        return KSTATUS_OUT_OF_MEMORY;
    }

    uint64_t align_frames = align >> PAGE_SHIFT;
    fa->first_free = find_free(fa, fa->first_free);

    uint64_t start = align_frame(fa, fa->first_free, align_frames);
    while (start < fa->frame_count && fa->frame_count - start >= count) {
        uint64_t used = find_allocated(fa, start, start + count);
        if (used == start + count) {
            mark(fa, start, count, true);
            fa->free_frames -= count;
            if (start == fa->first_free) {
                fa->first_free = start + count;
            }
            *phys_out = fa->base_phys + (start << PAGE_SHIFT);
            return KSTATUS_SUCCESS;
        }
        // Resume at the first free frame after used.
        start = align_frame(fa, find_free(fa, used + 1), align_frames);
    }

    return KSTATUS_OUT_OF_MEMORY;
}

kstatus_t frame_free(frame_alloc_t *fa, uint64_t phys, uint64_t count) {
    if (!fa || count == 0 || (phys & PAGE_MASK) || phys < fa->base_phys) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    uint64_t first = (phys - fa->base_phys) >> PAGE_SHIFT;
    if (first < fa->bitmap_frames || first >= fa->frame_count || count > fa->frame_count - first) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    // Double free check.
    if (find_free(fa, first) < first + count) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    mark(fa, first, count, false);
    fa->free_frames += count;
    if (first < fa->first_free) {
        fa->first_free = first;
    }

    return KSTATUS_SUCCESS;
}
