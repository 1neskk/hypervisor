#ifndef ACPI_DMAR_H
#define ACPI_DMAR_H

#include <stddef.h>
#include <stdint.h>
#include "acpi/tables.h"
#include "status.h"

// The DMAR reports the platform's VT-d remapping hardware: one DRHD per
// remapping unit, with the register window the VMM programs and the devices
// it translates DMA and interrupts for, and RMRRs for memory that devices
// keep using after boot (the iGPU's stolen memory, USB legacy buffers), which
// must stay mapped in those devices' IOMMU domains. Firmware publishes no
// DMAR when VT-d is off in setup.

// VT-d 4.0, "DMA Remapping Reporting Structure".
#define ACPI_SIG_DMAR "DMAR"

typedef struct __attribute__((packed)) {
    acpi_sdt_header_t header; // signature ACPI_SIG_DMAR
    uint8_t host_addr_width;  // N: the platform's DMA addresses are N + 1 bits wide
    uint8_t flags;            // DMAR_FLAG_*
    uint8_t reserved[10];
    // Remapping structures follow, up to header.length.
} acpi_dmar_t;

_Static_assert(sizeof(acpi_dmar_t)                    == 48, "acpi_dmar_t size");
_Static_assert(offsetof(acpi_dmar_t, host_addr_width) == 36, "acpi_dmar_t host_addr_width offset");
_Static_assert(offsetof(acpi_dmar_t, flags)           == 37, "acpi_dmar_t flags offset");

#define DMAR_FLAG_INTR_REMAP               (1u << 0) // the platform supports interrupt remapping
#define DMAR_FLAG_X2APIC_OPT_OUT           (1u << 1) // firmware asks the OS not to enable x2APIC; valid only with INTR_REMAP
#define DMAR_FLAG_DMA_CTRL_PLATFORM_OPT_IN (1u << 2) // platform DMA after ExitBootServices() targets only RMRRs

// VT-d 4.0, "Remapping Structure Types". Types past SIDP are reserved, and
// software skips them by their length.
#define DMAR_TYPE_DRHD 0 // DMA Remapping Hardware Unit Definition
#define DMAR_TYPE_RMRR 1 // Reserved Memory Region Reporting
#define DMAR_TYPE_ATSR 2 // Root Port ATS Capability Reporting
#define DMAR_TYPE_RHSA 3 // Remapping Hardware Static Affinity
#define DMAR_TYPE_ANDD 4 // ACPI Name-space Device Declaration
#define DMAR_TYPE_SATC 5 // SoC Integrated Address Translation Cache Reporting
#define DMAR_TYPE_SIDP 6 // SoC Integrated Device Property Reporting

// Every remapping structure starts with these four bytes; length covers the
// whole structure, device scope entries included, and the next one starts
// right after it, with no alignment.
typedef struct __attribute__((packed)) {
    uint16_t type;
    uint16_t length;
} dmar_entry_t;

// VT-d 4.0, "DMA Remapping Hardware Unit Definition Structure". Device scope
// entries follow.
typedef struct __attribute__((packed)) {
    dmar_entry_t entry; // DMAR_TYPE_DRHD
    uint8_t  flags;     // DMAR_DRHD_INCLUDE_PCI_ALL
    uint8_t  size;      // bits 3:0, N: the register set is 2^N 4 KiB pages
    uint16_t segment;   // PCI segment
    uint64_t reg_base;  // register set, aligned to its size
} dmar_drhd_t;

_Static_assert(sizeof(dmar_drhd_t)             == 16, "dmar_drhd_t size");
_Static_assert(offsetof(dmar_drhd_t, reg_base) == 8, "dmar_drhd_t reg_base offset");

// The unit covers every PCI device of its segment that no other unit lists.
// Firmware lists such a unit after the segment's other units, and its device
// scope names no PCI endpoint or sub-hierarchy, only devices such as IOAPICs
// and HPETs.
#define DMAR_DRHD_INCLUDE_PCI_ALL (1u << 0)
#define DMAR_DRHD_SIZE_MASK       0x0Fu

// VT-d 4.0, "Reserved Memory Region Reporting Structure". Device scope entries
// follow: the devices that keep using the region.
typedef struct __attribute__((packed)) {
    dmar_entry_t entry; // DMAR_TYPE_RMRR
    uint16_t reserved;
    uint16_t segment;   // PCI segment of the devices in the scope
    uint64_t base;      // 4 KiB aligned
    uint64_t limit;     // last byte, inclusive; limit + 1 - base is a multiple of 4 KiB
} dmar_rmrr_header_t;

_Static_assert(sizeof(dmar_rmrr_header_t)          == 24, "dmar_rmrr_header_t size");
_Static_assert(offsetof(dmar_rmrr_header_t, base)  == 8, "dmar_rmrr_header_t base offset");
_Static_assert(offsetof(dmar_rmrr_header_t, limit) == 16, "dmar_rmrr_header_t limit offset");

// The fixed part of the types this parser skips: VT-d 4.0, "Root Port ATS
// Capability Reporting Structure", "Remapping Hardware Static Affinity
// Structure", "ACPI Name-space Device Declaration Structure", "SoC Integrated
// Address Translation Cache Reporting Structure" and "SoC Integrated Device
// Property Reporting Structure".
#define DMAR_ATSR_MIN_LENGTH 8
#define DMAR_RHSA_MIN_LENGTH 20
#define DMAR_ANDD_MIN_LENGTH 8
#define DMAR_SATC_MIN_LENGTH 8
#define DMAR_SIDP_MIN_LENGTH 8

// VT-d 4.0, "Device Scope Structure": one device, as a start bus and a path
// of {device, function} hops. The first hop is on start_bus, and each later
// hop is on the bus behind the bridge the previous one names. A one-hop path
// is a root-complex integrated device, whose bus number software can't move.
typedef struct __attribute__((packed)) {
    uint8_t type;      // DMAR_SCOPE_*
    uint8_t length;    // 6 + 2 * hops
    uint8_t flags;     // defined only inside an SIDP structure
    uint8_t reserved;
    uint8_t enum_id;   // IOAPIC ID, HPET number or ACPI device number, by type
    uint8_t start_bus;
    // dmar_path_t hops follow.
} dmar_scope_header_t;

_Static_assert(sizeof(dmar_scope_header_t) == 6, "dmar_scope_header_t size");

typedef struct __attribute__((packed)) {
    uint8_t device;
    uint8_t function;
} dmar_path_t;

_Static_assert(sizeof(dmar_path_t) == 2, "dmar_path_t size");

// Device scope types. Other values are reserved; this parser keeps them as is.
#define DMAR_SCOPE_PCI_ENDPOINT     1 // the device the path names
#define DMAR_SCOPE_PCI_SUBHIERARCHY 2 // the bridge the path names and everything behind it
#define DMAR_SCOPE_IOAPIC           3 // enum_id is the IOAPIC ID from the MADT
#define DMAR_SCOPE_HPET             4 // an MSI-capable HPET block; enum_id is its HPET number
#define DMAR_SCOPE_ACPI_NAMESPACE   5 // enum_id is the ANDD's ACPI device number

// The deepest path the VMM keeps. Firmware scopes name fixed platform devices,
// a few bridges deep at most.
#define DMAR_SCOPE_MAX_HOPS 8

// One device scope entry, copied out of the table.
typedef struct {
    uint8_t type;      // DMAR_SCOPE_*, or the table's value when unknown
    uint8_t enum_id;
    uint8_t start_bus;
    uint8_t hop_count; // at least 1
    dmar_path_t path[DMAR_SCOPE_MAX_HOPS];
} dmar_scope_t;

// One remapping unit (DRHD), with its slice of the scope array.
typedef struct {
    uint64_t reg_phys;
    uint64_t reg_size;    // 4 KiB << (size & DMAR_DRHD_SIZE_MASK)
    uint16_t segment;
    uint8_t  flags;       // DMAR_DRHD_INCLUDE_PCI_ALL
    uint32_t scope_first; // index of its first scope
    uint32_t scope_count;
} dmar_unit_t;

// One reserved memory region (RMRR), with its slice of the scope array.
typedef struct {
    uint64_t base_phys;
    uint64_t size;        // a multiple of 4 KiB
    uint16_t segment;
    uint32_t scope_first;
    uint32_t scope_count;
} dmar_rmrr_t;

typedef struct {
    uint8_t  host_addr_width; // in bits: the table's value + 1
    uint8_t  flags;           // DMAR_FLAG_*
    uint32_t unit_count;      // DRHDs, at least 1
    uint32_t rmrr_count;
    uint32_t scope_count;     // device scope entries of DRHDs and RMRRs
    uint32_t other_count;     // structures this parser skips (ATSR, RHSA, ANDD, SATC, SIDP, reserved types)
} dmar_info_t;

// Checks every remapping structure in the DMAR and fills *info. dmar must be
// readable for dmar->header.length bytes, as acpi_table_find() returns it;
// this does not check the checksum again.
//
// units receives the DRHDs and rmrrs the RMRRs, both in table order. scopes
// receives the device scope entries of both, in table order, and each unit and
// RMRR names its slice. Any array may be null with a capacity of 0, to count
// first and allocate after; when an array is given and too small, the call
// fails with KSTATUS_INVALID_ARGUMENT after filling it.
//
// KSTATUS_MALFORMED when the structures or their scope entries don't tile
// exactly, a structure is shorter than its type, there is no DRHD (VT-d
// requires one or more), a DRHD's register base is 0 or not 4 KiB aligned, an
// RMRR is not whole 4 KiB pages, or the host address width is over 64 bits.
// KSTATUS_NOT_SUPPORTED when a DRHD or RMRR scope path is deeper than
// DMAR_SCOPE_MAX_HOPS. Structure order is not checked.
kstatus_t dmar_parse(const acpi_dmar_t *dmar, dmar_info_t *info, dmar_unit_t *units, size_t unit_cap,
                     dmar_rmrr_t *rmrrs, size_t rmrr_cap, dmar_scope_t *scopes, size_t scope_cap);

#endif // ACPI_DMAR_H
