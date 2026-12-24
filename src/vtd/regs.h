#ifndef VTD_REGS_H
#define VTD_REGS_H

// A remapping unit's registers, as offsets into its register window. A 32-bit
// register takes only dword accesses, and a 64-bit one qwords or dwords.
// VT-d 4.0, "Software Access to Registers"

// VT-d 4.0, "Version Register"
#define VTD_VER 0x000u

// VT-d 4.0, "Capability Register"
#define VTD_CAP              0x008u
#define VTD_CAP_RWBF         (1ull << 4)  // software must flush the write buffers after it changes a table
#define VTD_CAP_PLMR         (1ull << 5)  // has a protected low-memory region
#define VTD_CAP_PHMR         (1ull << 6)  // has a protected high-memory region
#define VTD_CAP_CM           (1ull << 7)  // caching mode: also caches entries that are not present
#define VTD_CAP_SAGAW_4LEVEL (1ull << 10) // second-stage tables can have four levels
#define VTD_CAP_MGAW_SHIFT   16           // bits 21:16: the width of the addresses it translates, minus 1
#define VTD_CAP_MGAW_MASK    0x3Full
#define VTD_CAP_FRO_SHIFT    24           // bits 33:24: offset of the first fault record, in 16-byte units
#define VTD_CAP_FRO_MASK     0x3FFull
#define VTD_CAP_SSLPS_2M     (1ull << 34) // second-stage 2 MiB pages
#define VTD_CAP_SSLPS_1G     (1ull << 35)
#define VTD_CAP_NFR_SHIFT    40           // bits 47:40: number of fault records, minus 1
#define VTD_CAP_NFR_MASK     0xFFull

// VT-d 4.0, "Extended Capability Register"
#define VTD_ECAP     0x010u
#define VTD_ECAP_C   (1ull << 0) // looks in the CPU's caches when it reads the tables
#define VTD_ECAP_QI  (1ull << 1) // queued invalidation
#define VTD_ECAP_IR  (1ull << 3) // interrupt remapping
#define VTD_ECAP_EIM (1ull << 4) // with 32-bit APIC IDs

// Each write is one command, and its other bits must repeat what GSTS reports as
// on. GSTS answers in the same bit. VT-d 4.0, "Global Command Register" and
// "Global Status Register"
#define VTD_GCMD           0x018u
#define VTD_GSTS           0x01Cu
#define VTD_GCMD_TE        (1u << 31) // DMA remapping
#define VTD_GCMD_SRTP      (1u << 30) // one-shot: take the root table from RTADDR
#define VTD_GCMD_QIE       (1u << 26) // queued invalidation
#define VTD_GCMD_IRE       (1u << 25) // interrupt remapping
#define VTD_GCMD_SIRTP     (1u << 24) // one-shot: take the interrupt remapping table from IRTA
#define VTD_GSTS_KEEP_MASK 0x96FFFFFFu // every bit but the one-shot commands

// The root table's address. Bits 11:10 at 0 choose legacy mode.
// VT-d 4.0, "Root Table Address Register"
#define VTD_RTADDR 0x020u

// The invalidation queue: a ring of 128-bit descriptors, empty while head and tail
// agree. The low bits of IQA at 0 choose 256 of them.
// VT-d 4.0, "Queued Invalidation Interface"
#define VTD_IQH          0x080u
#define VTD_IQT          0x088u
#define VTD_IQA          0x090u
#define VTD_QUEUE_LENGTH 256u

// Low halves. VT-d 4.0, "Context-cache Invalidate Descriptor", "IOTLB Invalidate
// Descriptor", "Interrupt Entry Cache Invalidate Descriptor" and "Invalidation Wait
// Descriptor"
#define VTD_INV_CONTEXT_GLOBAL   (0x1ull | 1ull << 4)
#define VTD_INV_IOTLB_GLOBAL     (0x2ull | 1ull << 4)
#define VTD_INV_IOTLB_DRAIN      (3ull << 6) // reads and writes
#define VTD_INV_IRQ_GLOBAL       0x4ull
#define VTD_INV_IRQ_ENTRY        (0x4ull | 1ull << 4)
#define VTD_INV_IRQ_INDEX_SHIFT  32
#define VTD_INV_WAIT             0x5ull
#define VTD_INV_WAIT_WRITE       (1ull << 5) // writes the status when done
#define VTD_INV_WAIT_DATA_SHIFT  32          // to the address in the high half

// The interrupt remapping table's address, and its size as 2^(S + 1) entries. EIME
// makes the entries hold 32-bit APIC IDs and blocks the compatibility format.
// VT-d 4.0, "Interrupt Remapping Table Address Register"
#define VTD_IRTA      0x0B8u
#define VTD_IRTA_EIME (1ull << 11)

// PPF is the OR of every record's F bit. The unit records nothing new while PFO is
// set, and writing 1 clears it. VT-d 4.0, "Fault Status Register"
#define VTD_FSTS           0x034u
#define VTD_FSTS_PFO       (1u << 0) // a fault found no free record
#define VTD_FSTS_PPF       (1u << 1) // some record holds a fault
#define VTD_FSTS_QUEUE     (7u << 4) // the invalidation queue stopped at an error
#define VTD_FSTS_FRI_SHIFT 8         // bits 15:8: the record of the first pending fault
#define VTD_FSTS_FRI_MASK  0xFFu

// VT-d 4.0, "Fault Event Control Register"
#define VTD_FECTL    0x038u
#define VTD_FECTL_IM (1u << 31) // mask the fault event interrupt

// A unit has it only with a protected memory region.
// VT-d 4.0, "Protected Memory Enable Register"
#define VTD_PMEN     0x064u
#define VTD_PMEN_EPM (1u << 31) // block all DMA to the protected regions
#define VTD_PMEN_PRS (1u << 0)  // status: they are blocked

// One 16-byte record, read as two qwords. Its last dword holds F, which hardware
// sets last and software clears by writing 1.
// VT-d 4.0, "Fault Recording Registers [n]"
#define VTD_FRCD_SIZE          16u
#define VTD_FRCD_HIGH          8u
#define VTD_FRCD_LAST_DWORD    12u
#define VTD_FRCD_LAST_DWORD_F  (1u << 31)
#define VTD_FRCD_LOW_FI_MASK   0xFFFFFFFFFFFFF000ull // the address's page
#define VTD_FRCD_HIGH_SID_MASK 0xFFFFull             // bits 79:64 of the record
#define VTD_FRCD_HIGH_FR_SHIFT 32                    // bits 103:96, the reason
#define VTD_FRCD_HIGH_FR_MASK  0xFFull
#define VTD_FRCD_HIGH_T1       (1ull << 62)          // bit 126: a read or an atomic, not a write

#endif // VTD_REGS_H
