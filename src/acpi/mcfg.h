#ifndef ACPI_MCFG_H
#define ACPI_MCFG_H

#include <stddef.h>
#include <stdint.h>
#include "acpi/tables.h"
#include "status.h"

// The MCFG says where each PCI segment's ECAM window is: memory-mapped
// configuration space, which reaches all 4 KiB of every function's config
// space. The legacy 0xCF8/0xCFC port pair reaches only the first 256 bytes,
// and PCIe extended capabilities such as ACS and AER live past them.

// PCI Firmware Specification, "MCFG Table Description". ACPI reserves the
// signature and leaves the layout to the PCI-SIG.
#define ACPI_SIG_MCFG "MCFG"

typedef struct __attribute__((packed)) {
    acpi_sdt_header_t header; // signature ACPI_SIG_MCFG
    uint8_t reserved[8];
    // mcfg_allocation_t structures follow, up to header.length.
} acpi_mcfg_t;

_Static_assert(sizeof(acpi_mcfg_t) == 44, "acpi_mcfg_t size");

// PCI Firmware Specification, "MCFG Table Description", Memory Mapped Enhanced
// Configuration Space Base Address Allocation Structure: one ECAM window.
typedef struct __attribute__((packed)) {
    uint64_t base_phys; // the address of bus 0 of this segment, even when bus_start > 0
    uint16_t segment;   // PCI Segment Group Number
    uint8_t  bus_start; // first bus this window decodes
    uint8_t  bus_end;   // last bus this window decodes, inclusive
    uint32_t reserved;
} mcfg_allocation_t;

_Static_assert(sizeof(mcfg_allocation_t)             == 16, "mcfg_allocation_t size");
_Static_assert(offsetof(mcfg_allocation_t, segment)  == 8, "mcfg_allocation_t segment offset");
_Static_assert(offsetof(mcfg_allocation_t, bus_end)  == 11, "mcfg_allocation_t bus_end offset");

// PCI Express Base Specification, "Enhanced Configuration Access Mechanism
// (ECAM)": a function's config space sits at
//     base + (bus << 20 | device << 15 | function << 12 | offset)
// so every bus takes 1 MiB, and the window for buses bus_start..bus_end runs
// from base + (bus_start << 20) to base + ((bus_end + 1) << 20). Nothing sits
// at base itself unless bus_start is 0.
#define ECAM_BUS_SHIFT 20

// One ECAM window, copied out of the table.
typedef struct {
    uint64_t base_phys; // bus 0 of the segment, as in mcfg_allocation_t
    uint16_t segment;
    uint8_t  bus_start;
    uint8_t  bus_end;   // inclusive
} mcfg_ecam_t;

// Checks every allocation structure in the MCFG and copies the windows to out,
// in table order. mcfg must be readable for mcfg->header.length bytes, as
// acpi_table_find() returns it; this does not check the checksum again.
//
// *count_out receives the number of windows. out may be null with a cap of 0,
// to count first and allocate after; when out is given and too small, the call
// fails with KSTATUS_INVALID_ARGUMENT after filling it.
//
// KSTATUS_MALFORMED when the structures don't tile the table exactly, when
// there are none (the specification requires one or more), or when a window
// has bus_start > bus_end, a base of 0, or an end past 2^64.
kstatus_t mcfg_parse(const acpi_mcfg_t *mcfg, mcfg_ecam_t *out, size_t cap, uint32_t *count_out);

#endif // ACPI_MCFG_H
