#include "vtd/vtd.h"
#include "arch/cpuid.h"
#include "arch/cr.h"
#include "arch/tsc.h"
#include "console.h"
#include "lib/spinlock.h"
#include "mm/hhdm.h"
#include "mm/page.h"
#include "mm/pagetable.h"
#include "mm/pmm.h"
#include "serial.h"
#include "vtd/irte.h"
#include "vtd/regs.h"
#include "vtd/remap.h"

// The target has two. PHYS_HOLES_MAX leaves room for their register windows.
#define VTD_UNITS_MAX 8

// About a second. Hardware takes microseconds, so only a broken unit gets here.
#define POLL_TSC_TICKS (1ull << 32)

typedef struct {
    uint64_t           reg_phys;
    vtd_caps_t         caps;
    vtd_fault_log_t    faults; // only the boot CPU's fault polls use it
    vtd_entry_t       *queue;
    uint32_t           queue_tail;
    uint64_t           done_phys; // where the unit confirms the end of a request
    uint32_t           requests;
} vtd_unit_t;

static vtd_unit_t units[VTD_UNITS_MAX];
static uint32_t unit_count;

// Guards the queues and the interrupt remapping table.
static spinlock_t queue_lock;
static vtd_entry_t *irt;
static uint64_t irt_phys;

// The MTRRs make the registers UC, which wins over the HHDM's write-back mapping.
static uint32_t read32(const vtd_unit_t *unit, uint32_t offset) {
    return *(volatile uint32_t *)phys_to_virt(unit->reg_phys + offset);
}

static void write32(const vtd_unit_t *unit, uint32_t offset, uint32_t value) {
    *(volatile uint32_t *)phys_to_virt(unit->reg_phys + offset) = value;
}

static uint64_t read64(const vtd_unit_t *unit, uint32_t offset) {
    return *(volatile uint64_t *)phys_to_virt(unit->reg_phys + offset);
}

static void write64(const vtd_unit_t *unit, uint32_t offset, uint64_t value) {
    *(volatile uint64_t *)phys_to_virt(unit->reg_phys + offset) = value;
}

static void put_unit(const char *prefix, const vtd_unit_t *unit) {
    puts(prefix);
    puts("unit ");
    putdec((uint64_t)(unit - units));
}

static kstatus_t register_error(const vtd_unit_t *unit, const char *name, const char *problem) {
    put_unit("[vtd] ERROR: ", unit);
    puts(": ");
    puts(name);
    puts(problem);
    return KSTATUS_IO_ERROR;
}

static kstatus_t wait32(const vtd_unit_t *unit, const char *name, uint32_t offset, uint32_t mask, uint32_t want) {
    uint64_t start = rdtsc();
    while ((read32(unit, offset) & mask) != want) {
        if (rdtsc() - start > POLL_TSC_TICKS) {
            return register_error(unit, name, " never reported that the command was done.\n");
        }
        __builtin_ia32_pause();
    }
    return KSTATUS_SUCCESS;
}

// Turns one GCMD bit on or off and waits for GSTS to agree. The next command must
// not start before that. VT-d 4.0, "Global Command Register"
static kstatus_t set_global(const vtd_unit_t *unit, uint32_t bit, bool on) {
    uint32_t others = read32(unit, VTD_GSTS) & VTD_GSTS_KEEP_MASK & ~bit;
    write32(unit, VTD_GCMD, others | (on ? bit : 0));
    return wait32(unit, "GSTS", VTD_GSTS, bit, on ? bit : 0);
}

static void enqueue(vtd_unit_t *unit, uint64_t low, uint64_t high) {
    unit->queue[unit->queue_tail] = (vtd_entry_t){.low = low, .high = high};
    unit->queue_tail = (unit->queue_tail + 1) % VTD_QUEUE_LENGTH;
}

// Runs one invalidation to its end, so the queue never holds more than two entries.
// The unit reads the queue and writes the status coherently.
// VT-d 4.0, "Invalidation Wait Descriptor"
static kstatus_t invalidate(vtd_unit_t *unit, uint64_t request) {
    volatile uint32_t *done = phys_to_virt(unit->done_phys);
    uint32_t number = ++unit->requests;
    enqueue(unit, request, 0);
    enqueue(unit, VTD_INV_WAIT | VTD_INV_WAIT_WRITE | (uint64_t)number << VTD_INV_WAIT_DATA_SHIFT, unit->done_phys);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    write64(unit, VTD_IQT, unit->queue_tail * sizeof(vtd_entry_t));
    uint64_t start = rdtsc();
    while (*done != number) {
        if ((read32(unit, VTD_FSTS) & VTD_FSTS_QUEUE) || rdtsc() - start > POLL_TSC_TICKS) {
            return register_error(unit, "the invalidation queue", " stopped.\n");
        }
        __builtin_ia32_pause();
    }
    return KSTATUS_SUCCESS;
}

static void put_hex2(uint8_t value) {
    putc("0123456789abcdef"[value >> 4]);
    putc("0123456789abcdef"[value & 0xF]);
}

// Takes a vtd_fault_t.source.
static void put_source(uint16_t source) {
    put_hex2((uint8_t)(source >> 8));
    puts(":");
    put_hex2((source >> 3) & 0x1F);
    puts(".");
    putdec(source & 0x7);
}

static void put_count(uint64_t count) {
    if (count > 1) {
        puts(", ");
        putdec(count);
        puts(" times");
    }
    puts("\n");
}

static void put_fault(const vtd_unit_t *unit, const vtd_fault_t *fault) {
    console_lock();
    put_unit("[vtd] ", unit);
    if (vtd_fault_is_interrupt(fault->reason)) {
        puts(": interrupt from ");
        put_source(fault->source);
    } else {
        puts(fault->read ? ": DMA read by " : ": DMA write by ");
        put_source(fault->source);
        puts(fault->read ? " from " : " to ");
        puthex(fault->addr);
    }
    puts(" blocked: ");
    const char *text = vtd_fault_text(fault->reason);
    if (text) {
        puts(text);
    } else {
        puts("reason ");
        puthex(fault->reason);
    }
    put_count(unit->faults.repeats);
    console_unlock();
}

// The records are a ring that starts at FRI. A unit records nothing new until PFO
// is clear, and PFO comes after every F.
// VT-d 4.0, "Primary Fault Logging"
static void report_unit_faults(vtd_unit_t *unit) {
    uint32_t fsts = read32(unit, VTD_FSTS);
    uint32_t first = (fsts >> VTD_FSTS_FRI_SHIFT) & VTD_FSTS_FRI_MASK;
    for (uint32_t i = 0; (fsts & VTD_FSTS_PPF) && i < unit->caps.fault_count; i++) {
        uint32_t record = unit->caps.fault_offset + (first + i) % unit->caps.fault_count * VTD_FRCD_SIZE;
        if (!(read32(unit, record + VTD_FRCD_LAST_DWORD) & VTD_FRCD_LAST_DWORD_F)) {
            break;
        }
        vtd_fault_t fault = vtd_decode_fault(read64(unit, record), read64(unit, record + VTD_FRCD_HIGH));
        write32(unit, record + VTD_FRCD_LAST_DWORD, VTD_FRCD_LAST_DWORD_F);
        if (vtd_fault_worth_logging(&unit->faults, &fault)) {
            put_fault(unit, &fault);
        }
    }

    if (fsts & VTD_FSTS_PFO) {
        write32(unit, VTD_FSTS, VTD_FSTS_PFO);
        if (vtd_overflow_worth_logging(&unit->faults)) {
            console_lock();
            put_unit("[vtd] ", unit);
            puts(": the fault records overflowed, so some blocked DMA is missing here");
            put_count(unit->faults.overflows);
            console_unlock();
        }
    }
}

void vtd_report_faults(void) {
    for (uint32_t i = 0; i < unit_count; i++) {
        report_unit_faults(&units[i]);
    }
}

static kstatus_t find_units(const acpi_platform_t *platform) {
    if (platform->dmar.unit_count == 0 || platform->dmar.unit_count > VTD_UNITS_MAX) {
        puts("[vtd] ERROR: The DMAR lists ");
        putdec(platform->dmar.unit_count);
        puts(" units, and the VMM drives 1 to ");
        putdec(VTD_UNITS_MAX);
        puts(".\n");
        return KSTATUS_NOT_SUPPORTED;
    }

    for (uint32_t i = 0; i < platform->dmar.unit_count; i++) {
        vtd_unit_t *unit = &units[i];
        const dmar_unit_t *listed = &platform->dmar_units[i];
        unit->reg_phys = listed->reg_phys;
        if (!hhdm_covers(listed->reg_phys, listed->reg_size)) {
            put_unit("[vtd] ERROR: ", unit);
            kv(" is outside the VMM's mapping of memory, at ", listed->reg_phys);
            return KSTATUS_MALFORMED;
        }

        uint32_t ver = read32(unit, VTD_VER);
        uint64_t cap = read64(unit, VTD_CAP);
        uint64_t ecap = read64(unit, VTD_ECAP);
        put_unit("[vtd] ", unit);
        puts(" at ");
        puthex(listed->reg_phys);
        kv(": VER  ", ver);
        kv("[vtd]   CAP  ", cap);
        kv("[vtd]   ECAP ", ecap);
        kv("[vtd]   GSTS ", read32(unit, VTD_GSTS));

        kstatus_t status = vtd_caps_decode(cap, ecap, listed->reg_size, &unit->caps);
        if (kstatus_failed(status)) {
            put_unit("[vtd] ERROR: ", unit);
            puts(" can't protect the VMM. It has to have 4-level tables, queued invalidation and\n"
                 "[vtd]   interrupt remapping with x2APIC IDs, and not need caching mode or\n"
                 "[vtd]   write-buffer flushing.\n");
            return status;
        }
    }
    unit_count = platform->dmar.unit_count;
    return KSTATUS_SUCCESS;
}

static kstatus_t alloc_page(uint64_t *phys_out) {
    return pmm_alloc(1, PAGE_SIZE, phys_out);
}

// The log reader sees the ring and nothing else, and can't write to it.
static kstatus_t add_log_reader(vtd_entry_t *root, const vtd_entry_t *shared, uint64_t max_page_size,
                                uint64_t ring_phys, uint64_t ring_size) {
    pagetable_t domain;
    uint64_t context_phys;
    kstatus_t status = pagetable_new(&domain, &pt_format_vtd, alloc_page, phys_to_virt, max_page_size);
    if (kstatus_succeeded(status)) {
        status = pagetable_map(&domain, ring_phys, ring_phys, ring_size, SSPTE_READ);
    }
    if (kstatus_succeeded(status)) {
        status = alloc_page(&context_phys);
    }
    if (kstatus_succeeded(status)) {
        vtd_move_device(root, shared, phys_to_virt(context_phys), context_phys, LOG_READER_SOURCE,
                        VTD_DOMAIN_LOG_READER, domain.root_phys);
    }
    return status;
}

// Builds the tables that every unit shares, for addresses and page sizes that each
// of them takes.
static kstatus_t build_tables(uint32_t host_addr_bits, const phys_holes_t *holes, uint64_t ring_phys,
                              uint64_t ring_size, uint64_t *root_phys) {
    uint32_t limit_bits = PT_LINEAR_BITS - 1; // the most that pagetable_map() takes from 0
    uint32_t phys_bits = cpuid_phys_bits();
    limit_bits = phys_bits < limit_bits ? phys_bits : limit_bits;
    limit_bits = host_addr_bits < limit_bits ? host_addr_bits : limit_bits;
    uint64_t max_page_size = PAGE_SIZE_1G;
    for (uint32_t i = 0; i < unit_count; i++) {
        const vtd_caps_t *caps = &units[i].caps;
        limit_bits = caps->addr_bits < limit_bits ? caps->addr_bits : limit_bits;
        max_page_size = caps->max_page_size < max_page_size ? caps->max_page_size : max_page_size;
    }
    uint64_t limit = 1ull << limit_bits;

    pagetable_t domain;
    uint64_t context_phys;
    kstatus_t status = pagetable_new(&domain, &pt_format_vtd, alloc_page, phys_to_virt, max_page_size);
    if (kstatus_succeeded(status)) {
        status = vtd_map_domain(&domain, limit, holes);
    }
    if (kstatus_succeeded(status)) {
        status = alloc_page(&context_phys);
    }
    if (kstatus_succeeded(status)) {
        status = alloc_page(root_phys);
    }

    bool has_log_reader = ring_phys != 0 && LOG_READER_SOURCE != 0;
    if (kstatus_succeeded(status)) {
        vtd_entry_t *root = phys_to_virt(*root_phys);
        vtd_entry_t *context = phys_to_virt(context_phys);
        vtd_fill_tables(root, context, context_phys, domain.root_phys);
        if (has_log_reader) {
            status = add_log_reader(root, context, max_page_size, ring_phys, ring_size);
        }
    }
    if (kstatus_failed(status)) {
        puts("[vtd] ERROR: Could not build the DMA remapping tables: ");
        puts(kstatus_str(status));
        puts("\n");
        return status;
    }

    puts("[vtd] guest 0's domain: identity map of [0, ");
    puthex(limit);
    puts(") less ");
    putdec(holes->count);
    puts(" ranges and the interrupt range, largest page ");
    putdec(max_page_size / 1024);
    puts(" KiB\n");
    if (has_log_reader) {
        puts("[vtd] ");
        put_source(LOG_READER_SOURCE);
        puts("'s domain: only the log ring at ");
        puthex(ring_phys);
        puts(", read-only\n");
    }
    return KSTATUS_SUCCESS;
}

// Leaves the unit as after a reset. QIE turns off only when the queue is empty and
// ended with a wait descriptor, as it does if firmware waits for its invalidations.
// VT-d 4.0, "Queued Invalidation Interface"
static kstatus_t stop_unit(const vtd_unit_t *unit) {
    static const struct {
        uint32_t bit;
        const char *name;
    } features[] = {
        {VTD_GCMD_TE, " had DMA remapping on. Turned it off.\n"},
        {VTD_GCMD_IRE, " had interrupt remapping on. Turned it off.\n"},
        {VTD_GCMD_QIE, " had queued invalidation on. Turned it off.\n"},
    };
    for (size_t i = 0; i < sizeof(features) / sizeof(features[0]); i++) {
        if (!(read32(unit, VTD_GSTS) & features[i].bit)) {
            continue;
        }
        put_unit("[vtd] WARNING: ", unit);
        puts(features[i].name);
        kstatus_t status = set_global(unit, features[i].bit, false);
        if (kstatus_failed(status)) {
            return status;
        }
    }
    return KSTATUS_SUCCESS;
}

static kstatus_t start_queue(vtd_unit_t *unit) {
    uint64_t queue_phys;
    kstatus_t status = pmm_alloc(1, PAGE_SIZE, &queue_phys);
    if (kstatus_succeeded(status)) {
        status = pmm_alloc(1, PAGE_SIZE, &unit->done_phys);
    }
    if (kstatus_failed(status)) {
        puts("[vtd] ERROR: No memory for an invalidation queue.\n");
        return status;
    }
    unit->queue = phys_to_virt(queue_phys);
    // An error outlives a warm reset, and stops the new queue as well.
    // VT-d 4.0, "Fault Status Register"
    write32(unit, VTD_FSTS, VTD_FSTS_QUEUE);
    write64(unit, VTD_IQT, 0);
    write64(unit, VTD_IQA, queue_phys);
    return set_global(unit, VTD_GCMD_QIE, true);
}

// The new root table counts only once both caches are empty.
// VT-d 4.0, "Set Root Table Pointer Operation"
static kstatus_t start_unit(vtd_unit_t *unit, uint64_t root_phys) {
    kstatus_t status = start_queue(unit);
    if (kstatus_succeeded(status)) {
        write64(unit, VTD_RTADDR, root_phys);
        status = set_global(unit, VTD_GCMD_SRTP, true);
    }
    if (kstatus_succeeded(status)) {
        status = invalidate(unit, VTD_INV_CONTEXT_GLOBAL);
    }
    if (kstatus_succeeded(status)) {
        status = invalidate(unit, VTD_INV_IOTLB_GLOBAL | VTD_INV_IOTLB_DRAIN);
    }
    if (kstatus_succeeded(status)) {
        status = set_global(unit, VTD_GCMD_TE, true);
    }

    // They would still block the ranges that firmware chose, now that the tables
    // protect the VMM.
    if (kstatus_succeeded(status) && unit->caps.has_pmen) {
        uint32_t pmen = read32(unit, VTD_PMEN);
        if (pmen & (VTD_PMEN_EPM | VTD_PMEN_PRS)) {
            put_unit("[vtd] ", unit);
            puts(": turning off the firmware's protected memory regions.\n");
            write32(unit, VTD_PMEN, pmen & ~VTD_PMEN_EPM);
            status = wait32(unit, "PMEN", VTD_PMEN, VTD_PMEN_PRS, 0);
        }
    }
    return status;
}

kstatus_t vtd_init(const acpi_platform_t *platform, const phys_holes_t *holes, uint64_t ring_phys,
                   uint64_t ring_size) {
    kstatus_t status = find_units(platform);
    uint64_t root_phys = 0;
    if (kstatus_succeeded(status)) {
        status = build_tables(platform->dmar.host_addr_width, holes, ring_phys, ring_size, &root_phys);
    }
    if (kstatus_failed(status)) {
        return status;
    }

    // Units may read the tables from memory without looking in the CPU's caches.
    // VT-d 4.0, "Extended Capability Register", field C
    wbinvd();

    for (uint32_t i = 0; i < unit_count; i++) {
        vtd_unit_t *unit = &units[i];
        status = stop_unit(unit);
        if (kstatus_failed(status)) {
            return status;
        }

        // Fault records outlive a warm reset. What they hold now isn't this VMM's.
        write32(unit, VTD_FECTL, read32(unit, VTD_FECTL) | VTD_FECTL_IM);
        if (read32(unit, VTD_FSTS) & (VTD_FSTS_PPF | VTD_FSTS_PFO)) {
            put_unit("[vtd] ", unit);
            puts(" still holds faults from before the VMM started:\n");
            report_unit_faults(unit);
            unit->faults = (vtd_fault_log_t){0};
        }

        status = start_unit(unit, root_phys);
        if (kstatus_failed(status)) {
            return status;
        }
        put_unit("[vtd] ", unit);
        puts(": DMA remapping is on.\n");
    }
    return KSTATUS_SUCCESS;
}

// From here on, an interrupt that doesn't name a present entry goes nowhere. With
// EIME, that includes every one in the compatibility format.
// VT-d 4.0, "Interrupt Remapping Hardware Operation" and "Interrupt-remapping Setup"
kstatus_t vtd_remap_interrupts(void) {
    kstatus_t status = pmm_alloc(IRT_SIZE / PAGE_SIZE, PAGE_SIZE, &irt_phys);
    if (kstatus_failed(status)) {
        puts("[vtd] ERROR: No memory for the interrupt remapping table.\n");
        return status;
    }
    irt = phys_to_virt(irt_phys);
    wbinvd();

    uint64_t size = (uint64_t)__builtin_ctz(IRT_ENTRIES) - 1;
    for (uint32_t i = 0; i < unit_count && kstatus_succeeded(status); i++) {
        vtd_unit_t *unit = &units[i];
        write64(unit, VTD_IRTA, irt_phys | VTD_IRTA_EIME | size);
        status = set_global(unit, VTD_GCMD_SIRTP, true);
        if (kstatus_succeeded(status)) {
            status = invalidate(unit, VTD_INV_IRQ_GLOBAL);
        }
        if (kstatus_succeeded(status)) {
            status = set_global(unit, VTD_GCMD_IRE, true);
        }
    }
    if (kstatus_succeeded(status)) {
        puts("[vtd] interrupt remapping is on, with ");
        putdec(IRT_ENTRIES);
        puts(" entries.\n");
    }
    return status;
}

// The halves change one after the other. That is safe because the high one names the
// source, which only changes while the entry isn't present.
void vtd_write_irte(uint16_t index, vtd_entry_t value) {
    spin_lock(&queue_lock);
    vtd_entry_t *entry = &irt[index];
    if (value.low & IRTE_PRESENT) {
        __atomic_store_n(&entry->high, value.high, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&entry->low, value.low, __ATOMIC_RELEASE);
    clflush(entry); // for units that don't look in the caches
    for (uint32_t i = 0; i < unit_count; i++) {
        // invalidate() reports a failure, and nothing here could repair the unit.
        (void)kstatus_failed(invalidate(&units[i], VTD_INV_IRQ_ENTRY | (uint64_t)index << VTD_INV_IRQ_INDEX_SHIFT));
    }
    spin_unlock(&queue_lock);
}
