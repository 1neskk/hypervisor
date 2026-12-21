#ifndef ACPI_MCFG_H
#define ACPI_MCFG_H

#include <stddef.h>
#include <stdint.h>
#include "acpi/tables.h"
#include "status.h"

// ECAM maps all 4 KiB of each function's config space into memory. Ports
// 0xCF8/0xCFC reach only 256 bytes, short of capabilities like ACS and AER.

// PCI Firmware Specification, "MCFG Table Description"
#define ACPI_SIG_MCFG "MCFG"

typedef struct __attribute__((packed)) {
    acpi_sdt_header_t header;
    uint8_t reserved[8];
} acpi_mcfg_t;

_Static_assert(sizeof(acpi_mcfg_t) == 44, "acpi_mcfg_t size");

// PCI Firmware Specification, "MCFG Table Description", Memory Mapped Enhanced
// Configuration Space Base Address Allocation Structure
typedef struct __attribute__((packed)) {
    uint64_t base_phys; // address of bus 0, even when bus_start > 0
    uint16_t segment;
    uint8_t  bus_start;
    uint8_t  bus_end;   // inclusive
    uint32_t reserved;
} mcfg_allocation_t;

_Static_assert(sizeof(mcfg_allocation_t)             == 16, "mcfg_allocation_t size");
_Static_assert(offsetof(mcfg_allocation_t, segment)  == 8, "mcfg_allocation_t segment offset");
_Static_assert(offsetof(mcfg_allocation_t, bus_end)  == 11, "mcfg_allocation_t bus_end offset");

// Config space is at base + (bus << 20 | device << 15 | function << 12 | offset),
// so each bus takes 1 MiB, and base itself is unused unless bus_start is 0.
// PCI Express Base Specification, "Enhanced Configuration Access Mechanism (ECAM)"
#define ECAM_BUS_SHIFT 20

typedef struct {
    uint64_t base_phys; // address of bus 0, as in mcfg_allocation_t
    uint16_t segment;
    uint8_t  bus_start;
    uint8_t  bus_end;   // inclusive
} mcfg_ecam_t;

// Checks and copies the windows in table order, not the checksum. out may be
// null with cap 0, to count first. If out is too small, it is filled and the
// call fails with KSTATUS_INVALID_ARGUMENT.
kstatus_t mcfg_parse(const acpi_mcfg_t *mcfg, mcfg_ecam_t *out, size_t cap, uint32_t *count_out);

#endif // ACPI_MCFG_H
