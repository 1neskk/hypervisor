#include "guest/hpet.h"
#include "guest/irq.h"
#include "guest/mmio.h"
#include "lib/spinlock.h"
#include "mm/hhdm.h"
#include "mm/page.h"
#include "pci/config.h"
#include "serial.h"
#include "vtd/irte.h"

// IA-PC HPET Specification 1.0a, "Register Overview" and "Timer N Configuration and
// Capabilities Register"
#define HPET_CAPABILITIES      0x000u
#define HPET_LAST_TIMER_SHIFT  8 // bits 12:8
#define HPET_LAST_TIMER_MASK   0x1Fu
#define HPET_TIMER(n)          (0x100u + 0x20u * (n))
#define HPET_TIMER_FSB_ENABLE  (1ull << 14)
#define HPET_TIMER_ROUTE       0x10u // from the timer's base: the data, then the address
#define HPET_TIMERS_MAX        32u

typedef struct {
    uint64_t route; // the guest's
    uint16_t index;
    bool     remapped;
} hpet_timer_t;

static spinlock_t hpet_lock;
static mmio_region_t region;
static uint32_t timer_count;
static hpet_timer_t timers[HPET_TIMERS_MAX];
static uint16_t source;
static bool source_known;

static volatile uint64_t *reg(uint32_t offset) {
    return phys_to_virt(region.base + offset);
}

static void set_route(hpet_timer_t *timer) {
    irq_message_t message = irq_decode_msi((uint32_t)(timer->route >> 32), (uint32_t)timer->route);
    if (kstatus_failed(irq_set(timer->index, GUEST_0, &message, nullptr))) {
        kv("[hpet] WARNING: Blocked a message the VMM can't pass on: ", timer->route);
    }
}

// Once a timer sends messages, the hardware's route stays the VMM's.
static void remap(uint32_t number) {
    hpet_timer_t *timer = &timers[number];
    if (timer->remapped || kstatus_failed(irq_alloc(1, source, source_known, &timer->index))) {
        return;
    }
    timer->remapped = true;
    timer->route = *reg(HPET_TIMER(number) + HPET_TIMER_ROUTE);
    set_route(timer);
    *reg(HPET_TIMER(number) + HPET_TIMER_ROUTE) = (uint64_t)msi_remapped_address(timer->index) << 32;
}

// The timer whose route register holds offset, if the VMM shadows it.
static hpet_timer_t *shadowed(uint32_t offset) {
    uint32_t number = (offset - HPET_TIMER(0)) / 0x20;
    return offset >= HPET_TIMER(0) && number < timer_count && offset % 0x20 >= HPET_TIMER_ROUTE
                   && offset % 0x20 < HPET_TIMER_ROUTE + 8 && timers[number].remapped
               ? &timers[number]
               : nullptr;
}

static uint64_t read_hpet(vcpu_t *vcpu, uint64_t phys, uint32_t size) {
    (void)vcpu;
    uint32_t offset = phys & PAGE_MASK;
    if (size < 4 || offset % size) {
        return 0; // the specification allows only aligned dwords and qwords
    }
    spin_lock(&hpet_lock);
    const hpet_timer_t *timer = shadowed(offset);
    uint64_t value = timer ? timer->route >> (offset % 8 * 8)
                     : size == 8 ? *reg(offset) : *(volatile uint32_t *)phys_to_virt(phys);
    spin_unlock(&hpet_lock);
    return value;
}

static void write_hpet(vcpu_t *vcpu, uint64_t phys, uint32_t size, uint64_t value) {
    (void)vcpu;
    uint32_t offset = phys & PAGE_MASK;
    if (size < 4 || offset % size) {
        return;
    }
    spin_lock(&hpet_lock);
    hpet_timer_t *timer = shadowed(offset);
    if (timer) {
        uint32_t shift = offset % 8 * 8;
        uint64_t mask = size == 8 ? UINT64_MAX : 0xFFFFFFFFull << shift;
        timer->route = (timer->route & ~mask) | ((value << shift) & mask);
        set_route(timer);
    } else {
        uint32_t number = (offset - HPET_TIMER(0)) / 0x20;
        if (offset >= HPET_TIMER(0) && offset % 0x20 == 0 && number < timer_count && (value & HPET_TIMER_FSB_ENABLE)) {
            remap(number);
        }
        if (size == 8) {
            *reg(offset) = value;
        } else {
            *(volatile uint32_t *)phys_to_virt(phys) = (uint32_t)value;
        }
    }
    spin_unlock(&hpet_lock);
}

kstatus_t hpet_init(guest_t *guest0, const acpi_platform_t *platform) {
    if (!platform->hpet_phys) {
        return KSTATUS_SUCCESS;
    }
    region = (mmio_region_t){.base = platform->hpet_phys, .size = PAGE_SIZE, .read = read_hpet, .write = write_hpet};
    for (uint32_t i = 0; i < platform->dmar.scope_count; i++) {
        const dmar_scope_t *scope = &platform->dmar_scopes[i];
        if (scope->type == DMAR_SCOPE_HPET && scope->enum_id == platform->hpet_number && scope->hop_count == 1) {
            source = PCI_BDF(scope->start_bus, scope->path[0].device, scope->path[0].function);
            source_known = true;
        }
    }
    timer_count = ((uint32_t)*reg(HPET_CAPABILITIES) >> HPET_LAST_TIMER_SHIFT & HPET_LAST_TIMER_MASK) + 1;
    uint32_t remapped = 0;
    for (uint32_t i = 0; i < timer_count; i++) {
        if (*reg(HPET_TIMER(i)) & HPET_TIMER_FSB_ENABLE) {
            remap(i);
            remapped++;
        }
    }
    puts("[hpet] ");
    putdec(remapped);
    puts(" of ");
    putdec(timer_count);
    puts(" timers send messages, now through interrupt remapping.\n");
    return mmio_add(guest0, &region);
}
