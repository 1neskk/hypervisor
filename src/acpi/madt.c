#include "acpi/madt.h"

// The shortest each structure type this parser reads may be. A later ACPI
// revision may grow a structure, so longer is fine; a type it doesn't read
// only needs its two-byte header.
static uint8_t min_length(uint8_t type) {
    switch (type) {
    case MADT_TYPE_LOCAL_APIC:          return sizeof(madt_local_apic_t);
    case MADT_TYPE_IO_APIC:             return sizeof(madt_io_apic_t);
    case MADT_TYPE_INT_SOURCE_OVERRIDE: return sizeof(madt_int_source_override_t);
    case MADT_TYPE_NMI_SOURCE:          return sizeof(madt_nmi_source_t);
    case MADT_TYPE_LOCAL_APIC_NMI:      return sizeof(madt_local_apic_nmi_t);
    case MADT_TYPE_LOCAL_APIC_OVERRIDE: return sizeof(madt_local_apic_override_t);
    case MADT_TYPE_LOCAL_X2APIC:        return sizeof(madt_local_x2apic_t);
    case MADT_TYPE_LOCAL_X2APIC_NMI:    return sizeof(madt_local_x2apic_nmi_t);
    default:                            return sizeof(madt_entry_t);
    }
}

// Checks that the structures tile the table exactly, each at least as long as
// its type needs. Everything below walks the table only after this passed.
static kstatus_t check_entries(const acpi_madt_t *madt) {
    const uint8_t *next = (const uint8_t *)madt + sizeof(acpi_madt_t);
    const uint8_t *end = (const uint8_t *)madt + madt->header.length;

    while (next < end) {
        size_t left = (size_t)(end - next);
        if (left < sizeof(madt_entry_t)) {
            return KSTATUS_MALFORMED;
        }
        const madt_entry_t *entry = (const madt_entry_t *)next;
        // min_length() is at least 2, so a length of 0 can't loop forever.
        if (entry->length < min_length(entry->type) || entry->length > left) {
            return KSTATUS_MALFORMED;
        }
        next += entry->length;
    }
    return KSTATUS_SUCCESS;
}

typedef struct {
    const uint8_t *next;
    const uint8_t *end;
} madt_iter_t;

static madt_iter_t iter_begin(const acpi_madt_t *madt) {
    const uint8_t *base = (const uint8_t *)madt;
    return (madt_iter_t){.next = base + sizeof(acpi_madt_t), .end = base + madt->header.length};
}

// The next structure, or null past the last one.
static const madt_entry_t *iter_next(madt_iter_t *iter) {
    if (iter->next >= iter->end) {
        return nullptr;
    }
    const madt_entry_t *entry = (const madt_entry_t *)iter->next;
    iter->next += entry->length;
    return entry;
}

// A Local APIC or Local x2APIC structure, reduced to what they share.
typedef struct {
    uint32_t apic_id;
    uint32_t uid;
    uint32_t flags;
    bool x2apic;
} cpu_entry_t;

static bool decode_cpu(const madt_entry_t *entry, cpu_entry_t *cpu) {
    if (entry->type == MADT_TYPE_LOCAL_APIC) {
        const madt_local_apic_t *lapic = (const madt_local_apic_t *)entry;
        *cpu = (cpu_entry_t){.apic_id = lapic->apic_id, .uid = lapic->uid, .flags = lapic->flags, .x2apic = false};
        return true;
    }
    if (entry->type == MADT_TYPE_LOCAL_X2APIC) {
        const madt_local_x2apic_t *x2apic = (const madt_local_x2apic_t *)entry;
        *cpu = (cpu_entry_t){.apic_id = x2apic->x2apic_id, .uid = x2apic->uid, .flags = x2apic->flags, .x2apic = true};
        return true;
    }
    return false;
}

typedef enum {
    CPU_USABLE,
    CPU_ONLINE_CAPABLE,
    CPU_DISABLED,
    CPU_SHADOWED, // an x2APIC entry below 255 in a table that has Local APIC processors
} cpu_class_t;

// Everything about one processor entry except whether an earlier entry
// already lists the same APIC ID.
static cpu_class_t classify(const cpu_entry_t *cpu, uint8_t madt_revision, bool lapic_cpus) {
    if (!(cpu->flags & MADT_LAPIC_ENABLED)) {
        bool online_capable = madt_revision >= MADT_REVISION_ONLINE_CAPABLE
                              && (cpu->flags & MADT_LAPIC_ONLINE_CAPABLE);
        return online_capable ? CPU_ONLINE_CAPABLE : CPU_DISABLED;
    }
    if (cpu->apic_id == (cpu->x2apic ? MADT_X2APIC_ID_BROADCAST : MADT_LAPIC_ID_BROADCAST)) {
        return CPU_DISABLED;
    }
    if (cpu->x2apic && lapic_cpus && cpu->apic_id < MADT_LAPIC_ID_BROADCAST) {
        return CPU_SHADOWED;
    }
    return CPU_USABLE;
}

// True when the MADT lists at least one usable processor in a Local APIC
// structure.
static bool has_lapic_cpus(const acpi_madt_t *madt) {
    madt_iter_t iter = iter_begin(madt);
    for (const madt_entry_t *entry; (entry = iter_next(&iter));) {
        cpu_entry_t cpu;
        if (decode_cpu(entry, &cpu) && !cpu.x2apic
            && classify(&cpu, madt->header.revision, false) == CPU_USABLE) {
            return true;
        }
    }
    return false;
}

// True when a structure before `before` lists a usable processor with this
// APIC ID. Quadratic over the table, which holds a few hundred structures at
// most, and it needs no memory.
static bool listed_before(const acpi_madt_t *madt, const madt_entry_t *before, uint32_t apic_id,
                          bool lapic_cpus) {
    madt_iter_t iter = iter_begin(madt);
    for (const madt_entry_t *entry; (entry = iter_next(&iter)) && entry != before;) {
        cpu_entry_t cpu;
        if (decode_cpu(entry, &cpu) && cpu.apic_id == apic_id
            && classify(&cpu, madt->header.revision, lapic_cpus) == CPU_USABLE) {
            return true;
        }
    }
    return false;
}

kstatus_t madt_parse(const acpi_madt_t *madt, madt_info_t *info, madt_cpu_t *cpus, size_t cpu_cap,
                     madt_ioapic_t *ioapics, size_t ioapic_cap) {
    if (!madt || !info || (!cpus && cpu_cap) || (!ioapics && ioapic_cap)) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    if (madt->header.length < sizeof(acpi_madt_t)) {
        return KSTATUS_MALFORMED;
    }
    kstatus_t status = check_entries(madt);
    if (kstatus_failed(status)) {
        return status;
    }

    madt_info_t found = {.lapic_phys = madt->lapic_phys, .flags = madt->flags};
    bool lapic_cpus = has_lapic_cpus(madt);
    bool lapic_overridden = false;

    madt_iter_t iter = iter_begin(madt);
    for (const madt_entry_t *entry; (entry = iter_next(&iter));) {
        cpu_entry_t cpu;
        if (decode_cpu(entry, &cpu)) {
            switch (classify(&cpu, madt->header.revision, lapic_cpus)) {
            case CPU_ONLINE_CAPABLE:
                found.cpu_online_capable++;
                break;
            case CPU_DISABLED:
                found.cpu_disabled++;
                break;
            case CPU_SHADOWED:
                found.cpu_duplicate++;
                break;
            case CPU_USABLE:
                if (listed_before(madt, entry, cpu.apic_id, lapic_cpus)) {
                    found.cpu_duplicate++;
                    break;
                }
                if (found.cpu_count < cpu_cap) {
                    cpus[found.cpu_count] = (madt_cpu_t){.apic_id = cpu.apic_id, .uid = cpu.uid};
                }
                found.cpu_count++;
                break;
            }
            continue;
        }

        switch (entry->type) {
        case MADT_TYPE_IO_APIC: {
            const madt_io_apic_t *ioapic = (const madt_io_apic_t *)entry;
            if (found.ioapic_count < ioapic_cap) {
                ioapics[found.ioapic_count] = (madt_ioapic_t){
                    .phys = ioapic->address,
                    .gsi_base = ioapic->gsi_base,
                    .id = ioapic->ioapic_id,
                };
            }
            found.ioapic_count++;
            break;
        }
        case MADT_TYPE_LOCAL_APIC_OVERRIDE:
            if (lapic_overridden) {
                return KSTATUS_MALFORMED;
            }
            lapic_overridden = true;
            found.lapic_phys = ((const madt_local_apic_override_t *)entry)->address;
            break;
        case MADT_TYPE_INT_SOURCE_OVERRIDE:
            found.override_count++;
            break;
        case MADT_TYPE_LOCAL_APIC_NMI:
        case MADT_TYPE_LOCAL_X2APIC_NMI:
            found.nmi_count++;
            break;
        default:
            found.other_count++;
            break;
        }
    }

    *info = found;
    if ((cpus && found.cpu_count > cpu_cap) || (ioapics && found.ioapic_count > ioapic_cap)) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    return KSTATUS_SUCCESS;
}
