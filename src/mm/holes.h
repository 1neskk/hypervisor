#ifndef MM_HOLES_H
#define MM_HOLES_H

#include <stdbool.h>
#include <stdint.h>
#include "status.h"

// Physical ranges that guest 0 must not reach. The EPT and the
// IOMMU domain are built from one list, so its CPUs and its devices see the same
// memory. docs/architecture.md, "Memory"

// hvboot hands over at most 64 blocks (HVBOOT_MAX_BLOCKS in HvBoot.h). The rest is
// for the VT-d units and for what each builder adds to its copy.
#define PHYS_HOLES_MAX 80

typedef struct {
    uint64_t base;
    uint64_t size;
} phys_hole_t;

// Starts zeroed. Only phys_holes_add() changes it, so its holes are page-aligned
// and never overlap. Copy it to add to it.
typedef struct {
    uint32_t    count;
    phys_hole_t hole[PHYS_HOLES_MAX];
} phys_holes_t;

// KSTATUS_ALREADY_EXISTS if the range overlaps a hole, KSTATUS_OUT_OF_MEMORY if the
// list is full.
kstatus_t phys_holes_add(phys_holes_t *holes, uint64_t base, uint64_t size);

bool phys_holes_contain(const phys_holes_t *holes, uint64_t addr);

// The lowest address above addr where a hole starts or ends, or UINT64_MAX.
uint64_t phys_holes_next_edge(const phys_holes_t *holes, uint64_t addr);

#endif // MM_HOLES_H
