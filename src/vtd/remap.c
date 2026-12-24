#include "vtd/remap.h"
#include "mem.h"
#include "vtd/regs.h"

// FRO counts in units of 16 bytes.
#define REG_OFFSET_UNIT 16u

kstatus_t vtd_caps_decode(uint64_t cap, uint64_t ecap, uint64_t reg_size, vtd_caps_t *caps) {
    if (!caps) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    const uint64_t needed = VTD_ECAP_QI | VTD_ECAP_IR | VTD_ECAP_EIM;
    vtd_caps_t found = {
        .addr_bits = (uint32_t)((cap >> VTD_CAP_MGAW_SHIFT) & VTD_CAP_MGAW_MASK) + 1,
        .max_page_size = (cap & VTD_CAP_SSLPS_1G) ? PAGE_SIZE_1G : (cap & VTD_CAP_SSLPS_2M) ? PAGE_SIZE_2M : PAGE_SIZE,
        .coherent = (ecap & VTD_ECAP_C) != 0,
        .fault_offset = (uint32_t)((cap >> VTD_CAP_FRO_SHIFT) & VTD_CAP_FRO_MASK) * REG_OFFSET_UNIT,
        .fault_count = (uint32_t)((cap >> VTD_CAP_NFR_SHIFT) & VTD_CAP_NFR_MASK) + 1,
        .has_pmen = (cap & (VTD_CAP_PLMR | VTD_CAP_PHMR)) != 0,
    };

    if (!(cap & VTD_CAP_SAGAW_4LEVEL) || (ecap & needed) != needed || (cap & (VTD_CAP_RWBF | VTD_CAP_CM))
        || found.fault_offset + (uint64_t)found.fault_count * VTD_FRCD_SIZE > reg_size) {
        return KSTATUS_NOT_SUPPORTED;
    }

    *caps = found;
    return KSTATUS_SUCCESS;
}

kstatus_t vtd_map_domain(pagetable_t *domain, uint64_t limit, const phys_holes_t *holes) {
    if (!domain || domain->format != &pt_format_vtd || !holes || limit == 0 || (limit & PAGE_MASK)) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    phys_holes_t unmapped = *holes;
    kstatus_t status = phys_holes_add(&unmapped, VTD_INTERRUPT_RANGE_BASE, VTD_INTERRUPT_RANGE_SIZE);
    for (uint64_t at = 0; kstatus_succeeded(status) && at < limit;) {
        uint64_t end = phys_holes_next_edge(&unmapped, at);
        end = end < limit ? end : limit;
        if (!phys_holes_contain(&unmapped, at)) {
            status = pagetable_map(domain, at, at, end - at, SSPTE_RW);
        }
        at = end;
    }
    return status;
}

kstatus_t vtd_map_log_reader(pagetable_t *domain, uint64_t limit, const phys_holes_t *holes, uint64_t ring_phys,
                             uint64_t ring_size) {
    kstatus_t status = vtd_map_domain(domain, limit, holes);
    if (kstatus_succeeded(status)) {
        status = pagetable_map(domain, ring_phys, ring_phys, ring_size, SSPTE_READ);
    }
    return status;
}

static vtd_entry_t root_entry(uint64_t context_phys) {
    return (vtd_entry_t){.low = context_phys | VTD_ROOT_PRESENT};
}

static vtd_entry_t context_entry(uint64_t domain, uint64_t domain_root_phys) {
    return (vtd_entry_t){
        .low = domain_root_phys | VTD_CONTEXT_PRESENT,
        .high = VTD_CONTEXT_HIGH_AW_4LEVEL | (domain << VTD_CONTEXT_HIGH_DID_SHIFT),
    };
}

void vtd_fill_tables(vtd_entry_t *root, vtd_entry_t *context, uint64_t context_phys, uint64_t domain_root_phys) {
    for (uint32_t i = 0; i < VTD_TABLE_ENTRIES; i++) {
        context[i] = context_entry(VTD_DOMAIN_GUEST0, domain_root_phys);
        root[i] = root_entry(context_phys);
    }
}

void vtd_move_device(vtd_entry_t *root, const vtd_entry_t *shared, vtd_entry_t *context, uint64_t context_phys,
                     uint16_t source, uint64_t domain, uint64_t domain_root_phys) {
    memcpy(context, shared, PAGE_SIZE);
    context[source & 0xFF] = context_entry(domain, domain_root_phys);
    root[source >> 8] = root_entry(context_phys);
}

vtd_fault_t vtd_decode_fault(uint64_t low, uint64_t high) {
    return (vtd_fault_t){
        .addr = low & VTD_FRCD_LOW_FI_MASK,
        .source = (uint16_t)(high & VTD_FRCD_HIGH_SID_MASK),
        .reason = (uint8_t)((high >> VTD_FRCD_HIGH_FR_SHIFT) & VTD_FRCD_HIGH_FR_MASK),
        .read = (high & VTD_FRCD_HIGH_T1) != 0,
    };
}

bool vtd_fault_is_interrupt(uint8_t reason) {
    return reason >= 0x20 && reason <= 0x26;
}

// The codes of the legacy-mode conditions. VT-d 4.0, "Fault Conditions and
// Remapping Hardware Behavior for Various Requests"
const char *vtd_fault_text(uint8_t reason) {
    switch (reason) {
    case 0x01: return "root entry not present";
    case 0x02: return "context entry not present";
    case 0x03: return "context entry invalid";
    case 0x04: return "address too wide";
    case 0x05: return "write not permitted";
    case 0x06: return "read not permitted";
    case 0x07: return "page-table entry unreadable";
    case 0x08: return "root entry unreadable";
    case 0x09: return "context entry unreadable";
    case 0x0A: return "reserved bit set in the root entry";
    case 0x0B: return "reserved bit set in the context entry";
    case 0x0C: return "reserved bit set in a page-table entry";
    case 0x0D: return "device-translated addresses not permitted";
    case 0x0E: return "address in the interrupt range";
    case 0x20: return "reserved bit set in the request";
    case 0x21: return "index past the interrupt remapping table";
    case 0x22: return "interrupt remapping entry not present";
    case 0x23: return "interrupt remapping entry unreadable";
    case 0x24: return "reserved bit set in the interrupt remapping entry";
    case 0x25: return "not in the remappable format";
    case 0x26: return "the entry belongs to another device";
    case 0x31: return "request has a PASID";
    default:   return nullptr;
    }
}

static bool power_of_two(uint64_t count) {
    return (count & (count - 1)) == 0;
}

bool vtd_fault_worth_logging(vtd_fault_log_t *log, const vtd_fault_t *fault) {
    if (log->source != fault->source || log->reason != fault->reason) {
        log->source = fault->source;
        log->reason = fault->reason;
        log->repeats = 0;
    }
    return power_of_two(++log->repeats);
}

bool vtd_overflow_worth_logging(vtd_fault_log_t *log) {
    return power_of_two(++log->overflows);
}
