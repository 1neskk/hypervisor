#include "guest/irq.h"
#include "arch/apic.h"
#include "lib/spinlock.h"
#include "mm/hhdm.h"
#include "mm/page.h"
#include "mm/pmm.h"
#include "vtd/irte.h"
#include "vtd/vtd.h"

#define VECTORS      256u
#define FIRST_VECTOR 0x20u // the CPU's exceptions come first

typedef struct {
    uint16_t source;
    bool     verify;
    bool     reserved;
    bool     present;
    bool     has_vector;
    uint8_t  vector;
    uint32_t cpu;
} irq_entry_t;

static spinlock_t irq_lock;
static irq_entry_t entries[IRT_ENTRIES];
static irq_route_t *routes; // [cpu * VECTORS + vector]
static bool *vector_used;   // the same
static uint8_t *next_vector; // per processor

kstatus_t irq_init(void) {
    uint64_t cpus = percpu_count();
    uint64_t bytes = cpus * (VECTORS * (sizeof(irq_route_t) + sizeof(bool)) + 1);
    uint64_t phys;
    kstatus_t status = pmm_alloc((bytes + PAGE_SIZE - 1) / PAGE_SIZE, PAGE_SIZE, &phys);
    if (kstatus_failed(status)) {
        return status;
    }
    routes = phys_to_virt(phys);
    vector_used = (bool *)(routes + cpus * VECTORS);
    next_vector = (uint8_t *)(vector_used + cpus * VECTORS);
    for (uint32_t i = 0; i < cpus; i++) {
        next_vector[i] = FIRST_VECTOR;
    }
    return KSTATUS_SUCCESS;
}

static bool run_is_free(uint32_t first, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (entries[first + i].reserved) {
            return false;
        }
    }
    return true;
}

kstatus_t irq_alloc(uint32_t count, uint16_t source, bool verify, uint16_t *index_out) {
    kstatus_t status = KSTATUS_OUT_OF_MEMORY;
    spin_lock(&irq_lock);
    for (uint32_t first = 0; first + count <= IRT_ENTRIES; first += count) {
        if (!run_is_free(first, count)) {
            continue;
        }
        for (uint32_t i = 0; i < count; i++) {
            entries[first + i] = (irq_entry_t){.source = source, .verify = verify, .reserved = true};
        }
        *index_out = (uint16_t)first;
        status = KSTATUS_SUCCESS;
        break;
    }
    spin_unlock(&irq_lock);
    return status;
}

static irq_route_t *route_at(uint32_t cpu, uint8_t vector) {
    return &routes[cpu * VECTORS + vector];
}

static void release_vector(irq_entry_t *entry) {
    if (entry->has_vector) {
        vector_used[entry->cpu * VECTORS + entry->vector] = false;
        entry->has_vector = false;
    }
}

static void clear(uint16_t index) {
    irq_entry_t *entry = &entries[index];
    if (entry->present) {
        vtd_write_irte(index, (vtd_entry_t){0});
        entry->present = false;
    }
    release_vector(entry);
}

void irq_clear(uint16_t index) {
    spin_lock(&irq_lock);
    clear(index);
    spin_unlock(&irq_lock);
}

void irq_free(uint16_t index, uint32_t count) {
    spin_lock(&irq_lock);
    for (uint32_t i = 0; i < count; i++) {
        clear((uint16_t)(index + i));
        entries[index + i].reserved = false;
    }
    spin_unlock(&irq_lock);
}

// Goes round, so a vector that was given up isn't reused while an interrupt that
// used it may still be on its way.
static kstatus_t pick_vector(uint32_t cpu, uint8_t *vector_out) {
    for (uint32_t tries = FIRST_VECTOR; tries < HOST_VECTOR_FIRST_VMM; tries++) {
        uint8_t vector = next_vector[cpu];
        next_vector[cpu] = vector + 1 < HOST_VECTOR_FIRST_VMM ? (uint8_t)(vector + 1) : (uint8_t)FIRST_VECTOR;
        if (!vector_used[cpu * VECTORS + vector]) {
            vector_used[cpu * VECTORS + vector] = true;
            *vector_out = vector;
            return KSTATUS_SUCCESS;
        }
    }
    return KSTATUS_OUT_OF_MEMORY;
}

// The first processor the message names, which "lowest priority" allows. Before a
// guest's vCPUs exist, and for a set that is empty, that is the boot processor.
static percpu_t *target(uint32_t guest, const irq_message_t *message) {
    for (uint32_t i = 0; i < percpu_count(); i++) {
        percpu_t *cpu = percpu_get(i);
        const vcpu_t *vcpu = cpu->vcpus[guest];
        if (vcpu ? vapic_is_destination(vcpu->apic, message->dest, message->logical)
                 : !message->logical && message->dest == cpu->apic_id) {
            return cpu;
        }
    }
    return percpu_get(0);
}

static kstatus_t set_fixed(uint16_t index, uint32_t guest, const irq_message_t *message, const percpu_t *cpu) {
    irq_entry_t *entry = &entries[index];
    irq_route_t route = {
        .guest = (uint8_t)guest, .vector = message->vector, .level = message->level, .known = true, .pin = message->pin,
    };
    if (entry->has_vector && entry->cpu == cpu->index) {
        irq_route_t now = *route_at(entry->cpu, entry->vector);
        if (now.guest == route.guest && now.vector == route.vector && now.level == route.level) {
            return KSTATUS_SUCCESS;
        }
    }
    irq_entry_t old = *entry;
    kstatus_t status = pick_vector(cpu->index, &entry->vector);
    if (kstatus_failed(status)) {
        return status;
    }
    entry->cpu = cpu->index;
    entry->has_vector = true;
    __atomic_store(route_at(cpu->index, entry->vector), &route, __ATOMIC_RELEASE);
    vtd_write_irte(index, irte_encode(cpu->apic_id, entry->vector, APIC_DELIVERY_FIXED, message->level, entry->source,
                                      entry->verify));
    release_vector(&old);
    return KSTATUS_SUCCESS;
}

kstatus_t irq_set(uint16_t index, uint32_t guest, const irq_message_t *message, uint8_t *host_vector) {
    kstatus_t status = KSTATUS_SUCCESS;
    spin_lock(&irq_lock);
    irq_entry_t *entry = &entries[index];
    const percpu_t *cpu = target(guest, message);
    switch (message->delivery) {
    case APIC_DELIVERY_FIXED:
    case APIC_DELIVERY_LOWEST:
        status = set_fixed(index, guest, message, cpu);
        break;
    case APIC_DELIVERY_NMI:
    case APIC_DELIVERY_EXTINT:
        // Both exit without a vector of the VMM's, and go to guest 0.
        release_vector(entry);
        vtd_write_irte(index, irte_encode(cpu->apic_id, 0, message->delivery, false, entry->source, entry->verify));
        break;
    default:
        status = KSTATUS_NOT_SUPPORTED;
        break;
    }
    if (kstatus_failed(status)) {
        clear(index);
    } else {
        entry->present = true;
    }
    if (host_vector) {
        *host_vector = entry->has_vector ? entry->vector : 0;
    }
    spin_unlock(&irq_lock);
    return status;
}

irq_message_t irq_decode_msi(uint32_t address, uint32_t data) {
    return (irq_message_t){
        .vector = (uint8_t)(data & 0xFF),
        .delivery = (data >> 8) & 7,
        .dest = (uint8_t)(address >> 12),
        .logical = (address >> 2) & 1,
    };
}

irq_route_t irq_route(uint32_t cpu, uint8_t vector) {
    irq_route_t route;
    __atomic_load(route_at(cpu, vector), &route, __ATOMIC_ACQUIRE);
    return route;
}
