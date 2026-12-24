#ifndef GUEST_MMIO_H
#define GUEST_MMIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "guest/vcpu.h"
#include "status.h"
#include "vmx/exit.h"

// Device registers that the VMM emulates, or filters on their way to the device.
// The guest's EPT leaves them out, so each access exits.

typedef struct mmio_region {
    uint64_t base; // guest-physical
    uint64_t size;
    // phys is inside the region, and size is 1, 2, 4 or 8. An access may reach past
    // the region's end only if the guest's page tables do.
    uint64_t (*read)(vcpu_t *vcpu, uint64_t phys, uint32_t size);
    void (*write)(vcpu_t *vcpu, uint64_t phys, uint32_t size, uint64_t value);
} mmio_region_t;

// Runs during init, before the guest does. The region has to outlive it.
kstatus_t mmio_add(guest_t *guest, const mmio_region_t *region);

const mmio_region_t *mmio_find(const guest_t *guest, uint64_t phys);

// Does the access that the instruction at the guest's RIP makes at phys, and skips
// the instruction. KSTATUS_NOT_SUPPORTED if it can't.
kstatus_t mmio_emulate(vcpu_t *vcpu, guest_regs_t *regs, const mmio_region_t *region, uint64_t phys, bool write);

// Copies the running guest's RAM at a linear address, up to the first byte that is
// unmapped or a device's, and returns how many bytes. 0 outside 64-bit mode.
size_t mmio_read_guest(uint64_t linear, void *to, size_t size);

// The same for the bytes at the guest's RIP.
size_t mmio_fetch_instruction(uint8_t *bytes, size_t size);

#endif // GUEST_MMIO_H
