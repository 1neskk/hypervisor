#ifndef ACPI_TABLES_H
#define ACPI_TABLES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "status.h"

// RSDP -> XSDT (or RSDT on ACPI 1.0) -> each table. All reads go through the
// caller's acpi_map_fn, so host tests can serve tables from a buffer.
// ACPI 6.5, "Finding the RSDP on UEFI Enabled Systems"

// ACPI 6.5, "Root System Description Pointer (RSDP) Structure".
#define ACPI_RSDP_SIGNATURE  "RSD PTR " // eight bytes, trailing space included, no NUL
#define ACPI_RSDP_V1_SIZE    20         // the ACPI 1.0 structure ends after rsdt_phys
#define ACPI_RSDP_REVISION_2 2          // from here on, length, xsdt_phys and ext_checksum exist

typedef struct __attribute__((packed)) {
    char     signature[8];
    uint8_t  checksum;     // makes bytes 0-19 sum to 0 (mod 256)
    char     oem_id[6];
    uint8_t  revision;     // 0 for ACPI 1.0, 2 for ACPI 2.0 and later
    uint32_t rsdt_phys;
    uint32_t length;       // of the whole structure; this and the rest need revision 2
    uint64_t xsdt_phys;
    uint8_t  ext_checksum; // makes all `length` bytes sum to 0
    uint8_t  reserved[3];
} acpi_rsdp_t;

_Static_assert(sizeof(acpi_rsdp_t)                 == 36, "acpi_rsdp_t size");
_Static_assert(offsetof(acpi_rsdp_t, revision)     == 15, "acpi_rsdp_t revision offset");
_Static_assert(offsetof(acpi_rsdp_t, rsdt_phys)    == 16, "acpi_rsdp_t rsdt_phys offset");
_Static_assert(offsetof(acpi_rsdp_t, length)       == ACPI_RSDP_V1_SIZE, "acpi_rsdp_t length offset");
_Static_assert(offsetof(acpi_rsdp_t, xsdt_phys)    == 24, "acpi_rsdp_t xsdt_phys offset");
_Static_assert(offsetof(acpi_rsdp_t, ext_checksum) == 32, "acpi_rsdp_t ext_checksum offset");

// Starts every table, the root included. The checksum covers the whole table.
// ACPI 6.5, "System Description Table Header"
typedef struct __attribute__((packed)) {
    char     signature[4];     // "APIC" for the MADT, for example
    uint32_t length;           // of the whole table, header included
    uint8_t  revision;         // of this table's layout, not of ACPI
    uint8_t  checksum;         // makes all `length` bytes sum to 0
    char     oem_id[6];
    char     oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} acpi_sdt_header_t;

_Static_assert(sizeof(acpi_sdt_header_t)                 == 36, "acpi_sdt_header_t size");
_Static_assert(offsetof(acpi_sdt_header_t, length)       == 4, "acpi_sdt_header_t length offset");
_Static_assert(offsetof(acpi_sdt_header_t, checksum)     == 9, "acpi_sdt_header_t checksum offset");
_Static_assert(offsetof(acpi_sdt_header_t, oem_revision) == 24, "acpi_sdt_header_t oem_revision offset");

// Where a register lives and how wide it is. Tables embed it at any offset, so
// address is often misaligned. ACPI 6.5, "Generic Address Structure (GAS)"
#define ACPI_GAS_SPACE_SYSTEM_MEMORY 0
#define ACPI_GAS_SPACE_SYSTEM_IO     1

typedef struct __attribute__((packed)) {
    uint8_t  space_id;    // ACPI_GAS_SPACE_*
    uint8_t  bit_width;   // of the register, 0 for a structure of registers
    uint8_t  bit_offset;  // of the register within the address
    uint8_t  access_size; // 0 undefined (legacy), 1 byte, 2 word, 3 dword, 4 qword
    uint64_t address;     // 0 means the register is absent
} acpi_gas_t;

_Static_assert(sizeof(acpi_gas_t)            == 12, "acpi_gas_t size");
_Static_assert(offsetof(acpi_gas_t, address) == 4, "acpi_gas_t address offset");

// A header, then table addresses from offset 36: 32-bit in the RSDT, 64-bit and
// never 8-byte aligned in the XSDT. ACPI 6.5, "Root System Description Table
// (RSDT)" and "Extended System Description Table (XSDT)"
#define ACPI_SIG_RSDT        "RSDT"
#define ACPI_SIG_XSDT        "XSDT"
#define ACPI_RSDT_ENTRY_SIZE 4
#define ACPI_XSDT_ENTRY_SIZE 8

// Returns a pointer to physical [phys, phys + len), or null when that range
// can't be reached.
typedef const void *(*acpi_map_fn)(void *ctx, uint64_t phys, uint64_t len);

typedef struct {
    acpi_map_fn map;
    void *map_ctx;
    uint64_t rsdp_phys;
    uint8_t rsdp_revision;
    char oem_id[7];                // NUL-terminated
    bool xsdt;                     // the root table is the XSDT, not the RSDT
    uint64_t root_phys;
    const acpi_sdt_header_t *root; // readable for root->length bytes
    uint32_t count;
} acpi_tables_t;

// Checks the RSDP and the root table. Uses the XSDT whenever the RSDP has one,
// as ACPI requires.
kstatus_t acpi_tables_init(acpi_tables_t *tables, uint64_t rsdp_phys, acpi_map_fn map, void *map_ctx);

// 0 past the end. An entry can also be 0 on its own, because firmware sometimes
// leaves one empty.
uint64_t acpi_table_phys(const acpi_tables_t *tables, uint32_t index);

// Checks the signature (unless sig is null), length and checksum. On success
// *table_out is readable for its whole length.
kstatus_t acpi_table_map(const acpi_tables_t *tables, uint64_t phys, const char *sig,
                         const acpi_sdt_header_t **table_out);

// Finds the instance-th table with this signature, counting from 0, for tables
// that repeat, such as SSDTs. Checks it as acpi_table_map() does.
kstatus_t acpi_table_find(const acpi_tables_t *tables, const char *sig, uint32_t instance,
                          const acpi_sdt_header_t **table_out);

// Gives every table signed `from` the signature `to`, in place, and returns how many
// it renamed. Checksums move along, so a good one stays good. The map function has
// to return writable memory.
uint32_t acpi_tables_rename(const acpi_tables_t *tables, const char *from, const char *to);

// Every ACPI checksum requires the bytes to sum to 0 (mod 256).
bool acpi_checksum_ok(const void *data, uint64_t len);

#endif // ACPI_TABLES_H
