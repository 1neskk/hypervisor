#include "guest/ioapic.h"
#include "arch/apic.h"
#include "arch/ioapic.h"
#include "console.h"
#include "guest/irq.h"
#include "guest/mmio.h"
#include "lib/spinlock.h"
#include "mm/page.h"
#include "pci/config.h"
#include "serial.h"
#include "vtd/irte.h"

#define IOAPICS_MAX 4u
#define PINS_MAX    120u // the index register reaches no more

typedef struct {
    uint64_t entry;      // the guest's, without the read-only bits
    uint16_t index;      // in the interrupt remapping table
    bool     in_service; // level-triggered, and the guest hasn't ended it
} pin_t;

typedef struct {
    mmio_region_t region;
    uint32_t      pin_count;
    uint32_t      version;
    uint32_t      selected; // the guest's index register
    pin_t         pins[PINS_MAX];
} ioapic_t;

static spinlock_t ioapic_lock;
static ioapic_t ioapics[IOAPICS_MAX];
static uint32_t ioapic_count;

// Gives the hardware what the guest's entry comes to.
static void program(ioapic_t *ioapic, uint32_t number) {
    pin_t *pin = &ioapic->pins[number];
    uint32_t low_reg = IOAPIC_REG_ENTRY(number);
    uint64_t base_phys = ioapic->region.base;
    uint32_t old = ioapic_read(base_phys, low_reg);
    uint32_t delivery = (pin->entry >> IOAPIC_ENTRY_DELIVERY_SHIFT) & 7;
    bool level = (pin->entry & IOAPIC_ENTRY_LEVEL)
                 && (delivery == APIC_DELIVERY_FIXED || delivery == APIC_DELIVERY_LOWEST);
    // The halves change one after the other, so the pin is masked first. A pin that was
    // and stays edge-triggered isn't, or an edge in between would be lost. Its high half
    // stays the same.
    if ((pin->entry & IOAPIC_ENTRY_MASKED) || level || (old & (IOAPIC_ENTRY_LEVEL | IOAPIC_ENTRY_MASKED))) {
        ioapic_write(base_phys, low_reg, old | IOAPIC_ENTRY_MASKED);
    }
    if (pin->entry & IOAPIC_ENTRY_MASKED) {
        return;
    }
    const irq_message_t message = {
        .vector = (uint8_t)pin->entry,
        .delivery = (uint8_t)delivery,
        .dest = (uint8_t)(pin->entry >> IOAPIC_ENTRY_DEST_SHIFT),
        .logical = pin->entry & IOAPIC_ENTRY_LOGICAL,
        .level = level,
        .pin = (uint16_t)((uint32_t)(ioapic - ioapics) << 8 | number),
    };
    uint8_t vector;
    if (kstatus_failed(irq_set(pin->index, GUEST_0, &message, &vector))) {
        ioapic_write(base_phys, low_reg, old | IOAPIC_ENTRY_MASKED);
        console_lock();
        kv("[ioapic] WARNING: Masked a pin whose entry the VMM can't pass on: ", pin->entry);
        console_unlock();
        return;
    }
    uint64_t entry = ioapic_remapped_entry(pin->index) | vector | (pin->entry & IOAPIC_ENTRY_ACTIVE_LOW)
                     | (level ? IOAPIC_ENTRY_LEVEL : 0);
    ioapic_write(base_phys, low_reg + 1, (uint32_t)(entry >> 32));
    ioapic_write(base_phys, low_reg, (uint32_t)entry | (pin->in_service ? IOAPIC_ENTRY_MASKED : 0));
}

// The local APIC's EOI reaches the pin by its vector, which may have changed since
// this interrupt left. So this ends the pin's current vector as well.
void ioapic_mask_until_eoi(uint16_t number) {
    ioapic_t *ioapic = &ioapics[number >> 8];
    pin_t *pin = &ioapic->pins[number & 0xFF];
    uint32_t low_reg = IOAPIC_REG_ENTRY(number & 0xFF);
    spin_lock(&ioapic_lock);
    pin->in_service = true;
    uint32_t low = ioapic_read(ioapic->region.base, low_reg);
    ioapic_write(ioapic->region.base, low_reg, low | IOAPIC_ENTRY_MASKED);
    if (ioapic->version >= IOAPIC_VERSION_HAS_EOI) {
        ioapic_end(ioapic->region.base, (uint8_t)low);
    }
    spin_unlock(&ioapic_lock);
}

static void end_vector(ioapic_t *ioapic, uint8_t vector) {
    for (uint32_t i = 0; i < ioapic->pin_count; i++) {
        pin_t *pin = &ioapic->pins[i];
        if (pin->in_service && (uint8_t)pin->entry == vector) {
            pin->in_service = false;
            program(ioapic, i);
        }
    }
}

void ioapic_guest_eoi(const guest_t *guest, uint8_t vector) {
    if (guest->id != GUEST_0) {
        return;
    }
    spin_lock(&ioapic_lock);
    for (uint32_t i = 0; i < ioapic_count; i++) {
        end_vector(&ioapics[i], vector);
    }
    spin_unlock(&ioapic_lock);
}

static ioapic_t *ioapic_at(uint64_t phys) {
    for (uint32_t i = 0; i < ioapic_count; i++) {
        if (phys - ioapics[i].region.base < ioapics[i].region.size) {
            return &ioapics[i];
        }
    }
    return nullptr;
}

// The entry that a register is half of, or nullptr.
static pin_t *selected_pin(ioapic_t *ioapic, uint32_t *shift_out) {
    uint32_t number = (ioapic->selected - IOAPIC_REG_ENTRY(0)) / 2;
    *shift_out = ioapic->selected % 2 * 32;
    return ioapic->selected >= IOAPIC_REG_ENTRY(0) && number < ioapic->pin_count ? &ioapic->pins[number] : nullptr;
}

static uint64_t read_ioapic(vcpu_t *vcpu, uint64_t phys, uint32_t size) {
    (void)vcpu;
    ioapic_t *ioapic = ioapic_at(phys);
    uint64_t value = 0;
    spin_lock(&ioapic_lock);
    uint32_t shift;
    const pin_t *pin = selected_pin(ioapic, &shift);
    switch (phys & PAGE_MASK) {
    case IOAPIC_SELECT:
        value = ioapic->selected;
        break;
    case IOAPIC_WINDOW:
        value = pin ? (uint32_t)((pin->entry | (pin->in_service ? IOAPIC_ENTRY_REMOTE_IRR : 0)) >> shift)
                    : ioapic_read(ioapic->region.base, ioapic->selected);
        break;
    }
    spin_unlock(&ioapic_lock);
    return value;
}

static void write_ioapic(vcpu_t *vcpu, uint64_t phys, uint32_t size, uint64_t value) {
    (void)vcpu;
    ioapic_t *ioapic = ioapic_at(phys);
    spin_lock(&ioapic_lock);
    uint32_t shift;
    pin_t *pin = selected_pin(ioapic, &shift);
    switch (phys & PAGE_MASK) {
    case IOAPIC_SELECT:
        ioapic->selected = (uint8_t)value;
        break;
    case IOAPIC_WINDOW:
        if (!pin) {
            ioapic_write(ioapic->region.base, ioapic->selected, (uint32_t)value);
            break;
        }
        pin->entry = ((pin->entry & ~(0xFFFFFFFFull << shift)) | (value & 0xFFFFFFFF) << shift) & IOAPIC_ENTRY_WRITABLE;
        // Older OSes end an interrupt by making the pin edge-triggered for a moment.
        pin->in_service &= (pin->entry & IOAPIC_ENTRY_LEVEL) != 0;
        program(ioapic, (uint32_t)(pin - ioapic->pins));
        break;
    case IOAPIC_EOI:
        end_vector(ioapic, (uint8_t)value);
        break;
    }
    spin_unlock(&ioapic_lock);
}

// The unit's list of devices names the requester ID that an IOAPIC's messages carry.
static bool find_source(const acpi_platform_t *platform, uint8_t id, uint16_t *source_out) {
    for (uint32_t i = 0; i < platform->dmar.scope_count; i++) {
        const dmar_scope_t *scope = &platform->dmar_scopes[i];
        if (scope->type == DMAR_SCOPE_IOAPIC && scope->enum_id == id && scope->hop_count == 1) {
            *source_out = PCI_BDF(scope->start_bus, scope->path[0].device, scope->path[0].function);
            return true;
        }
    }
    return false;
}

static kstatus_t adopt(ioapic_t *ioapic, uint16_t source) {
    uint64_t base_phys = ioapic->region.base;
    for (uint32_t i = 0; i < ioapic->pin_count; i++) {
        pin_t *pin = &ioapic->pins[i];
        kstatus_t status = irq_alloc(1, source, true, &pin->index);
        if (kstatus_failed(status)) {
            return status;
        }
        uint64_t entry = ioapic_read(base_phys, IOAPIC_REG_ENTRY(i))
                         | (uint64_t)ioapic_read(base_phys, IOAPIC_REG_ENTRY(i) + 1) << 32;
        pin->entry = entry & IOAPIC_ENTRY_WRITABLE;
        ioapic_write(base_phys, IOAPIC_REG_ENTRY(i), (uint32_t)entry | IOAPIC_ENTRY_MASKED);
        // One that already left will be ended under its old vector, which no entry has.
        if ((entry & IOAPIC_ENTRY_REMOTE_IRR) && ioapic->version >= IOAPIC_VERSION_HAS_EOI) {
            ioapic_end(base_phys, (uint8_t)entry);
        }
        program(ioapic, i);
    }
    return KSTATUS_SUCCESS;
}

kstatus_t ioapic_init(guest_t *guest0, const acpi_platform_t *platform) {
    if (platform->madt.ioapic_count > IOAPICS_MAX) {
        puts("[ioapic] ERROR: The MADT lists more IOAPICs than the VMM handles.\n");
        return KSTATUS_NOT_SUPPORTED;
    }
    for (uint32_t i = 0; i < platform->madt.ioapic_count; i++) {
        const madt_ioapic_t *listed = &platform->ioapics[i];
        ioapic_t *ioapic = &ioapics[i];
        uint16_t source;
        if ((listed->phys & PAGE_MASK) || !find_source(platform, listed->id, &source)) {
            kv("[ioapic] ERROR: The DMAR doesn't name the IOAPIC, or it isn't page aligned: ", listed->phys);
            return KSTATUS_NOT_SUPPORTED;
        }
        uint32_t version = ioapic_read(listed->phys, IOAPIC_REG_VERSION);
        uint32_t pins = ((version >> IOAPIC_VERSION_LAST_SHIFT) & 0xFF) + 1;
        ioapic->region = (mmio_region_t){.base = listed->phys, .size = PAGE_SIZE, .read = read_ioapic, .write = write_ioapic};
        ioapic->pin_count = pins < PINS_MAX ? pins : PINS_MAX;
        ioapic->version = version & 0xFF;
        ioapic_count = i + 1;
        kstatus_t status = adopt(ioapic, source);
        if (kstatus_succeeded(status)) {
            status = mmio_add(guest0, &ioapic->region);
        }
        if (kstatus_failed(status)) {
            puts("[ioapic] ERROR: No room for the IOAPIC's entries.\n");
            return status;
        }
        puts("[ioapic] guest 0's IOAPIC ");
        putdec(listed->id);
        puts(": ");
        putdec(ioapic->pin_count);
        puts(" pins go through interrupt remapping, requester ");
        puthex(source);
        puts("\n");
    }
    return KSTATUS_SUCCESS;
}
