#ifndef VTD_REMAP_H
#define VTD_REMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "mm/holes.h"
#include "mm/page.h"
#include "mm/pagetable.h"
#include "status.h"

// The part of VT-d DMA remapping that touches no hardware: capabilities, tables
// and fault records.

// What the driver uses of one unit.
typedef struct {
    uint32_t addr_bits;     // width of the addresses it translates
    uint64_t max_page_size; // largest second-stage page
    bool     coherent;      // finds the tables in the CPU's caches
    uint32_t fault_offset;  // of the first fault record
    uint32_t fault_count;
    bool     has_pmen;      // has the register that enables protected memory regions
} vtd_caps_t;

// KSTATUS_NOT_SUPPORTED for a unit the driver can't run: no 4-level tables, queued
// invalidation or interrupt remapping with x2APIC IDs, caching mode or write-buffer
// flushing, or registers outside its window of reg_size bytes.
kstatus_t vtd_caps_decode(uint64_t cap, uint64_t ecap, uint64_t reg_size, vtd_caps_t *caps);

// Writes of 4 bytes here are interrupts, which skip DMA remapping, and no entry may
// map to it. VT-d 4.0, "Handling Requests to Interrupt Address Range"
#define VTD_INTERRUPT_RANGE_BASE 0xFEE00000ull
#define VTD_INTERRUPT_RANGE_SIZE 0x00100000ull

// Identity-maps [0, limit), less the holes and the interrupt range, for reads and
// writes. domain is a new tree in pt_format_vtd. If a table allocation fails, the
// caller drops the half-built tree.
kstatus_t vtd_map_domain(pagetable_t *domain, uint64_t limit, const phys_holes_t *holes);

// vtd_map_domain(), then the log ring, for reads only. The ring has to be a hole, or
// this fails with KSTATUS_ALREADY_EXISTS.
kstatus_t vtd_map_log_reader(pagetable_t *domain, uint64_t limit, const phys_holes_t *holes, uint64_t ring_phys,
                             uint64_t ring_size);

// A root or context table: one page of 16-byte entries, indexed by bus or by device
// and function. VT-d 4.0, "Legacy Mode Address Translation"
#define VTD_TABLE_ENTRIES 256u

typedef struct {
    uint64_t low;
    uint64_t high;
} vtd_entry_t;

_Static_assert(VTD_TABLE_ENTRIES * sizeof(vtd_entry_t) == PAGE_SIZE, "a table fills one page");

// VT-d 4.0, "Root Entry"
#define VTD_ROOT_PRESENT (1ull << 0)

// TT, bits 3:2, stays 0: translate, and block the requests of a device that says it
// translated the address itself. VT-d 4.0, "Context Entry"
#define VTD_CONTEXT_PRESENT        (1ull << 0)
#define VTD_CONTEXT_HIGH_AW_4LEVEL 2ull // bits 66:64 of the entry
#define VTD_CONTEXT_HIGH_DID_SHIFT 8    // bits 87:72, the domain

// Units with caching mode reserve domain 0.
#define VTD_DOMAIN_GUEST0     1ull
#define VTD_DOMAIN_LOG_READER 2ull // guest 0's, plus the log ring for reads

// Puts every function of every bus in guest 0's domain. All buses share context.
void vtd_fill_tables(vtd_entry_t *root, vtd_entry_t *context, uint64_t context_phys, uint64_t domain_root_phys);

// Puts one device, source as in vtd_fault_t, in another domain. context becomes the
// table of its bus, and the bus's other devices keep their entries from shared.
void vtd_move_device(vtd_entry_t *root, const vtd_entry_t *shared, vtd_entry_t *context, uint64_t context_phys,
                     uint16_t source, uint64_t domain, uint64_t domain_root_phys);

typedef struct {
    uint64_t addr;   // of the page
    uint16_t source; // bus in bits 15:8, device in 7:3, function in 2:0
    uint8_t  reason;
    bool     read;   // or an atomic. Otherwise a write
} vtd_fault_t;

// low and high are the two halves of a fault record.
vtd_fault_t vtd_decode_fault(uint64_t low, uint64_t high);

// Whether the record is about an interrupt, which has no address.
bool vtd_fault_is_interrupt(uint8_t reason);

// Null for a reason that legacy mode doesn't have.
const char *vtd_fault_text(uint8_t reason);

// What one unit has faulted on. Starts zeroed.
typedef struct {
    uint16_t source;
    uint8_t  reason;
    uint64_t repeats;   // faults in a row with this source and reason
    uint64_t overflows;
} vtd_fault_log_t;

// Counts the fault, and says whether to print it: a new source or reason, or a
// repeat count that is a power of two. A device that retries a blocked access can
// fault forever.
bool vtd_fault_worth_logging(vtd_fault_log_t *log, const vtd_fault_t *fault);

// The same for an overflow of the fault records.
bool vtd_overflow_worth_logging(vtd_fault_log_t *log);

#endif // VTD_REMAP_H
