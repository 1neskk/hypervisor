#ifndef ACPI_MADT_H
#define ACPI_MADT_H

#include <stddef.h>
#include <stdint.h>
#include "acpi/tables.h"
#include "status.h"

// The MADT lists the platform's interrupt controllers: one local APIC per
// logical processor, the IOAPICs, and how legacy ISA IRQs and NMIs are wired.
// It is the only place the VMM learns which processors exist and their APIC
// IDs, which are not contiguous on a hybrid part like the i7-12700K.

// ACPI 6.5, "Multiple APIC Description Table (MADT)". The signature is older
// than the table's current name.
#define ACPI_SIG_MADT "APIC"

typedef struct __attribute__((packed)) {
    acpi_sdt_header_t header; // signature ACPI_SIG_MADT
    uint32_t lapic_phys;      // Local Interrupt Controller Address: where each CPU sees its own local APIC (xAPIC mode)
    uint32_t flags;           // MADT_FLAG_*
    // Interrupt controller structures follow, up to header.length.
} acpi_madt_t;

_Static_assert(sizeof(acpi_madt_t)               == 44, "acpi_madt_t size");
_Static_assert(offsetof(acpi_madt_t, lapic_phys) == 36, "acpi_madt_t lapic_phys offset");

// The board also has the two legacy 8259 PICs, which must be masked before the
// IOAPIC takes over (ACPI 6.5, "Platforms with APIC and Dual 8259 Support").
#define MADT_FLAG_PCAT_COMPAT (1u << 0)

// The first MADT revision (ACPI 6.3) that defines MADT_LAPIC_ONLINE_CAPABLE.
#define MADT_REVISION_ONLINE_CAPABLE 5

// ACPI 6.5, "Multiple APIC Description Table (MADT)", Interrupt Controller
// Structure Types. Types this parser doesn't name (SAPIC, GIC, LoongArch PICs,
// multiprocessor wakeup, OEM types from 0x80) are skipped and counted.
#define MADT_TYPE_LOCAL_APIC          0x00
#define MADT_TYPE_IO_APIC             0x01
#define MADT_TYPE_INT_SOURCE_OVERRIDE 0x02
#define MADT_TYPE_NMI_SOURCE          0x03
#define MADT_TYPE_LOCAL_APIC_NMI      0x04
#define MADT_TYPE_LOCAL_APIC_OVERRIDE 0x05
#define MADT_TYPE_LOCAL_X2APIC        0x09
#define MADT_TYPE_LOCAL_X2APIC_NMI    0x0A

// Every structure starts with these two bytes; length covers the whole
// structure, and the next one starts right after it, with no alignment.
typedef struct __attribute__((packed)) {
    uint8_t type;
    uint8_t length;
} madt_entry_t;

// ACPI 6.5, "Processor Local APIC Structure": one logical processor whose
// APIC ID fits in 8 bits.
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_LOCAL_APIC
    uint8_t  uid;       // ACPI Processor UID: ties the entry to a processor object in the DSDT
    uint8_t  apic_id;
    uint32_t flags;     // MADT_LAPIC_*
} madt_local_apic_t;

_Static_assert(sizeof(madt_local_apic_t) == 8, "madt_local_apic_t size");

// ACPI 6.5, "Processor Local APIC Structure", Local APIC Flags. The x2APIC
// structure uses the same flags.
#define MADT_LAPIC_ENABLED        (1u << 0) // the processor is usable
#define MADT_LAPIC_ONLINE_CAPABLE (1u << 1) // not enabled, but the platform can enable it at OS runtime;
                                            // reserved when ENABLED is set, and before MADT revision 5

// No processor can have the broadcast APIC ID, so firmware uses it to fill
// entries for processors that are not there: FFH in xAPIC mode (SDM Vol. 3A,
// "Physical Destination Mode"), FFFF_FFFFH in x2APIC mode (SDM Vol. 3A, "ICR
// Operation in x2APIC Mode").
#define MADT_LAPIC_ID_BROADCAST  0xFFu
#define MADT_X2APIC_ID_BROADCAST 0xFFFFFFFFu

// ACPI 6.5, "I/O APIC Structure".
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_IO_APIC
    uint8_t  ioapic_id;
    uint8_t  reserved;
    uint32_t address;   // physical base of its register window
    uint32_t gsi_base;  // global system interrupt number of its first input
} madt_io_apic_t;

_Static_assert(sizeof(madt_io_apic_t)             == 12, "madt_io_apic_t size");
_Static_assert(offsetof(madt_io_apic_t, address)  == 4, "madt_io_apic_t address offset");
_Static_assert(offsetof(madt_io_apic_t, gsi_base) == 8, "madt_io_apic_t gsi_base offset");

// ACPI 6.5, "Interrupt Source Override Structure": an ISA IRQ that reaches the
// IOAPIC on a different input than its number, or with a non-ISA polarity or
// trigger mode. The PIT's IRQ 0 on GSI 2 is the classic one.
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_INT_SOURCE_OVERRIDE
    uint8_t  bus;       // 0, for ISA
    uint8_t  source;    // the ISA IRQ
    uint32_t gsi;       // the global system interrupt it arrives on
    uint16_t flags;     // MPS INTI flags: polarity and trigger mode
} madt_int_source_override_t;

_Static_assert(sizeof(madt_int_source_override_t) == 10, "madt_int_source_override_t size");

// ACPI 6.5, "Non-Maskable Interrupt (NMI) Source Structure": an IOAPIC input
// that carries NMI.
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_NMI_SOURCE
    uint16_t flags;     // MPS INTI flags
    uint32_t gsi;
} madt_nmi_source_t;

_Static_assert(sizeof(madt_nmi_source_t) == 8, "madt_nmi_source_t size");

// ACPI 6.5, "Local APIC NMI Structure": which local APIC input (LINT0 or
// LINT1) is wired to NMI.
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_LOCAL_APIC_NMI
    uint8_t  uid;       // processor UID, or 0xFF for every processor
    uint16_t flags;     // MPS INTI flags
    uint8_t  lint;      // 0 or 1
} madt_local_apic_nmi_t;

_Static_assert(sizeof(madt_local_apic_nmi_t) == 6, "madt_local_apic_nmi_t size");

// ACPI 6.5, "Local APIC Address Override Structure": a 64-bit replacement for
// acpi_madt_t.lapic_phys. At most one may appear.
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_LOCAL_APIC_OVERRIDE
    uint16_t reserved;
    uint64_t address;
} madt_local_apic_override_t;

_Static_assert(sizeof(madt_local_apic_override_t)            == 12, "madt_local_apic_override_t size");
_Static_assert(offsetof(madt_local_apic_override_t, address) == 4, "madt_local_apic_override_t address offset");

// ACPI 6.5, "Processor Local x2APIC Structure": one logical processor with a
// 32-bit x2APIC ID. Firmware must use it for IDs of 255 and up, and the spec's
// compatibility note keeps processors below 255 in Local APIC structures.
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_LOCAL_X2APIC
    uint16_t reserved;
    uint32_t x2apic_id;
    uint32_t flags;     // MADT_LAPIC_*
    uint32_t uid;
} madt_local_x2apic_t;

_Static_assert(sizeof(madt_local_x2apic_t)              == 16, "madt_local_x2apic_t size");
_Static_assert(offsetof(madt_local_x2apic_t, x2apic_id) == 4, "madt_local_x2apic_t x2apic_id offset");
_Static_assert(offsetof(madt_local_x2apic_t, uid)       == 12, "madt_local_x2apic_t uid offset");

// ACPI 6.5, "Local x2APIC NMI Structure".
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_LOCAL_X2APIC_NMI
    uint16_t flags;     // MPS INTI flags
    uint32_t uid;       // processor UID, or 0xFFFFFFFF for every processor
    uint8_t  lint;
    uint8_t  reserved[3];
} madt_local_x2apic_nmi_t;

_Static_assert(sizeof(madt_local_x2apic_nmi_t) == 12, "madt_local_x2apic_nmi_t size");

// A usable logical processor, from a Local APIC or a Local x2APIC structure.
typedef struct {
    uint32_t apic_id;
    uint32_t uid;
} madt_cpu_t;

typedef struct {
    uint64_t phys;     // register window
    uint32_t gsi_base;
    uint8_t  id;
} madt_ioapic_t;

typedef struct {
    uint64_t lapic_phys;         // after any Local APIC Address Override
    uint32_t flags;              // MADT_FLAG_*
    uint32_t cpu_count;          // usable processors: enabled, a real APIC ID, listed once
    uint32_t cpu_online_capable; // not usable now, but the platform could enable them at runtime
    uint32_t cpu_disabled;       // neither enabled nor online capable, or with the broadcast APIC ID
    uint32_t cpu_duplicate;      // entries for a processor that another entry already lists
    uint32_t ioapic_count;
    uint32_t override_count;     // Interrupt Source Overrides
    uint32_t nmi_count;          // Local APIC NMI and Local x2APIC NMI structures
    uint32_t other_count;        // structures this parser does not read, NMI Sources included
} madt_info_t;

// Checks every structure in the MADT and fills *info. madt must be readable
// for madt->header.length bytes, as acpi_table_find() returns it; this does
// not check the checksum again.
//
// cpus receives the usable processors in MADT order, and ioapics the IOAPICs.
// Either may be null with a capacity of 0, to count first and allocate after;
// when an array is given and too small, the call fails with
// KSTATUS_INVALID_ARGUMENT after filling it. ACPI asks firmware to list the
// boot processor first (ACPI 6.5, "MADT Processor Local APIC / SAPIC Structure
// Entry Order"), so cpus[0] should be the CPU the VMM booted on.
//
// A processor in both a Local APIC and an x2APIC structure is listed once.
// When the MADT has usable Local APIC structures, x2APIC structures for IDs
// below 255 are skipped as well, as Linux does: per the compatibility note,
// those processors belong in Local APIC structures, so such an entry is a
// duplicate or a firmware mistake.
kstatus_t madt_parse(const acpi_madt_t *madt, madt_info_t *info, madt_cpu_t *cpus, size_t cpu_cap,
                     madt_ioapic_t *ioapics, size_t ioapic_cap);

#endif // ACPI_MADT_H
