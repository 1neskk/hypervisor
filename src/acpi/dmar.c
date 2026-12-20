#include "acpi/dmar.h"
#include "mm/page.h"

// The width the Host Address Width byte describes is the byte + 1, so 63 is
// the largest that fits a 64-bit address.
#define DMAR_MAX_HAW_FIELD 63

// The shortest each structure type may be. A later revision may grow a
// structure, so longer is fine; a reserved type only needs its header.
static uint16_t min_length(uint16_t type) {
    switch (type) {
    case DMAR_TYPE_DRHD: return sizeof(dmar_drhd_t);
    case DMAR_TYPE_RMRR: return sizeof(dmar_rmrr_header_t);
    case DMAR_TYPE_ATSR: return DMAR_ATSR_MIN_LENGTH;
    case DMAR_TYPE_RHSA: return DMAR_RHSA_MIN_LENGTH;
    case DMAR_TYPE_ANDD: return DMAR_ANDD_MIN_LENGTH;
    case DMAR_TYPE_SATC: return DMAR_SATC_MIN_LENGTH;
    case DMAR_TYPE_SIDP: return DMAR_SIDP_MIN_LENGTH;
    default:             return sizeof(dmar_entry_t);
    }
}

// Where the device scope entries start in the two types whose scopes the VMM
// keeps. The other types' scopes are skipped with the structure.
static size_t scope_offset(uint16_t type) {
    return type == DMAR_TYPE_DRHD ? sizeof(dmar_drhd_t) : sizeof(dmar_rmrr_header_t);
}

static bool keeps_scopes(uint16_t type) {
    return type == DMAR_TYPE_DRHD || type == DMAR_TYPE_RMRR;
}

static uint64_t drhd_reg_size(const dmar_drhd_t *drhd) {
    return PAGE_SIZE << (drhd->size & DMAR_DRHD_SIZE_MASK);
}

// The window must also end at or below 2^64.
static bool drhd_ok(const dmar_drhd_t *drhd) {
    return drhd->reg_base != 0 && (drhd->reg_base & PAGE_MASK) == 0
           && drhd->reg_base <= UINT64_MAX - drhd_reg_size(drhd);
}

// A base on a 4 KiB boundary and a limit on the last byte of one make the size
// a multiple of 4 KiB, and limit >= base then means limit > base, as VT-d
// requires. Base 0 with limit 2^64 - 1 is 2^64 bytes, which no size holds.
static bool rmrr_ok(const dmar_rmrr_header_t *rmrr) {
    return (rmrr->base & PAGE_MASK) == 0 && (rmrr->limit & PAGE_MASK) == PAGE_MASK && rmrr->limit >= rmrr->base
           && !(rmrr->base == 0 && rmrr->limit == UINT64_MAX);
}

// Checks that a DRHD's or an RMRR's scope entries tile the rest of it exactly,
// each 6 + 2n bytes with n >= 1. The minimum keeps a length of 0 from looping.
static bool scopes_ok(const dmar_entry_t *entry) {
    const uint8_t *next = (const uint8_t *)entry + scope_offset(entry->type);
    const uint8_t *end = (const uint8_t *)entry + entry->length;

    while (next < end) {
        size_t left = (size_t)(end - next);
        if (left < sizeof(dmar_scope_header_t)) {
            return false;
        }
        const dmar_scope_header_t *scope = (const dmar_scope_header_t *)next;
        if (scope->length < sizeof(dmar_scope_header_t) + sizeof(dmar_path_t)
            || (scope->length - sizeof(dmar_scope_header_t)) % sizeof(dmar_path_t) != 0 || scope->length > left) {
            return false;
        }
        next += scope->length;
    }
    return true;
}

// Checks that the structures tile the table exactly, each at least as long as
// its type needs, and the fields of the ones the VMM keeps. Everything below
// walks the table only after this passed.
static kstatus_t check_structures(const acpi_dmar_t *dmar) {
    const uint8_t *next = (const uint8_t *)dmar + sizeof(acpi_dmar_t);
    const uint8_t *end = (const uint8_t *)dmar + dmar->header.length;
    uint32_t drhds = 0;

    while (next < end) {
        size_t left = (size_t)(end - next);
        if (left < sizeof(dmar_entry_t)) {
            return KSTATUS_MALFORMED;
        }
        const dmar_entry_t *entry = (const dmar_entry_t *)next;
        // min_length() is at least 4, so a length of 0 can't loop forever.
        if (entry->length < min_length(entry->type) || entry->length > left) {
            return KSTATUS_MALFORMED;
        }
        if (entry->type == DMAR_TYPE_DRHD) {
            if (!drhd_ok((const dmar_drhd_t *)entry)) {
                return KSTATUS_MALFORMED;
            }
            drhds++;
        }
        if (entry->type == DMAR_TYPE_RMRR && !rmrr_ok((const dmar_rmrr_header_t *)entry)) {
            return KSTATUS_MALFORMED;
        }
        if (keeps_scopes(entry->type) && !scopes_ok(entry)) {
            return KSTATUS_MALFORMED;
        }
        next += entry->length;
    }

    // VT-d 4.0, "DMA Remapping Reporting Structure": one or more DRHDs.
    return drhds ? KSTATUS_SUCCESS : KSTATUS_MALFORMED;
}

typedef struct {
    const uint8_t *next;
    const uint8_t *end;
} dmar_iter_t;

// The next structure, or null past the last one.
static const dmar_entry_t *iter_next(dmar_iter_t *iter) {
    if (iter->next >= iter->end) {
        return nullptr;
    }
    const dmar_entry_t *entry = (const dmar_entry_t *)iter->next;
    iter->next += entry->length;
    return entry;
}

// Copies a DRHD's or an RMRR's scope entries to scopes from index *count on,
// as far as cap allows, and counts every one of them in *count.
static kstatus_t read_scopes(const dmar_entry_t *entry, dmar_scope_t *scopes, size_t cap, uint32_t *count) {
    dmar_iter_t iter = {
        .next = (const uint8_t *)entry + scope_offset(entry->type),
        .end = (const uint8_t *)entry + entry->length,
    };
    while (iter.next < iter.end) {
        const dmar_scope_header_t *scope = (const dmar_scope_header_t *)iter.next;
        iter.next += scope->length;

        size_t hops = (scope->length - sizeof *scope) / sizeof(dmar_path_t);
        if (hops > DMAR_SCOPE_MAX_HOPS) {
            return KSTATUS_NOT_SUPPORTED;
        }
        if (*count < cap) {
            dmar_scope_t *out = &scopes[*count];
            *out = (dmar_scope_t){
                .type = scope->type,
                .enum_id = scope->enum_id,
                .start_bus = scope->start_bus,
                .hop_count = (uint8_t)hops,
            };
            const dmar_path_t *path = (const dmar_path_t *)(scope + 1);
            for (size_t i = 0; i < hops; i++) {
                out->path[i] = path[i];
            }
        }
        (*count)++;
    }
    return KSTATUS_SUCCESS;
}

kstatus_t dmar_parse(const acpi_dmar_t *dmar, dmar_info_t *info, dmar_unit_t *units, size_t unit_cap,
                     dmar_rmrr_t *rmrrs, size_t rmrr_cap, dmar_scope_t *scopes, size_t scope_cap) {
    if (!dmar || !info || (!units && unit_cap) || (!rmrrs && rmrr_cap) || (!scopes && scope_cap)) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    if (dmar->header.length < sizeof(acpi_dmar_t) || dmar->host_addr_width > DMAR_MAX_HAW_FIELD) {
        return KSTATUS_MALFORMED;
    }
    kstatus_t status = check_structures(dmar);
    if (kstatus_failed(status)) {
        return status;
    }

    dmar_info_t found = {.host_addr_width = (uint8_t)(dmar->host_addr_width + 1), .flags = dmar->flags};
    dmar_iter_t iter = {
        .next = (const uint8_t *)dmar + sizeof(acpi_dmar_t),
        .end = (const uint8_t *)dmar + dmar->header.length,
    };
    for (const dmar_entry_t *entry; (entry = iter_next(&iter));) {
        uint32_t scope_first = found.scope_count;
        if (keeps_scopes(entry->type)) {
            status = read_scopes(entry, scopes, scope_cap, &found.scope_count);
            if (kstatus_failed(status)) {
                return status;
            }
        }
        uint32_t scope_count = found.scope_count - scope_first;

        switch (entry->type) {
        case DMAR_TYPE_DRHD: {
            const dmar_drhd_t *drhd = (const dmar_drhd_t *)entry;
            if (found.unit_count < unit_cap) {
                units[found.unit_count] = (dmar_unit_t){
                    .reg_phys = drhd->reg_base,
                    .reg_size = drhd_reg_size(drhd),
                    .segment = drhd->segment,
                    .flags = drhd->flags,
                    .scope_first = scope_first,
                    .scope_count = scope_count,
                };
            }
            found.unit_count++;
            break;
        }
        case DMAR_TYPE_RMRR: {
            const dmar_rmrr_header_t *rmrr = (const dmar_rmrr_header_t *)entry;
            if (found.rmrr_count < rmrr_cap) {
                rmrrs[found.rmrr_count] = (dmar_rmrr_t){
                    .base_phys = rmrr->base,
                    .size = rmrr->limit - rmrr->base + 1,
                    .segment = rmrr->segment,
                    .scope_first = scope_first,
                    .scope_count = scope_count,
                };
            }
            found.rmrr_count++;
            break;
        }
        default:
            found.other_count++;
            break;
        }
    }

    *info = found;
    if ((units && found.unit_count > unit_cap) || (rmrrs && found.rmrr_count > rmrr_cap)
        || (scopes && found.scope_count > scope_cap)) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    return KSTATUS_SUCCESS;
}
