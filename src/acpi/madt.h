#ifndef ACPI_MADT_H
#define ACPI_MADT_H

#include <stddef.h>
#include <stdint.h>
#include "acpi/tables.h"
#include "status.h"

// The MADT lists the local APICs, the IOAPICs and the legacy IRQ and NMI wiring.
// Only here does the VMM learn the APIC IDs, which have gaps on hybrid CPUs.

// ACPI 6.5, "Multiple APIC Description Table (MADT)"
#define ACPI_SIG_MADT "APIC"

typedef struct __attribute__((packed)) {
    acpi_sdt_header_t header;
    uint32_t lapic_phys;      // where each CPU sees its own local APIC (xAPIC mode)
    uint32_t flags;
} acpi_madt_t;

_Static_assert(sizeof(acpi_madt_t)               == 44, "acpi_madt_t size");
_Static_assert(offsetof(acpi_madt_t, lapic_phys) == 36, "acpi_madt_t lapic_phys offset");

// The board also has two 8259 PICs, which must be masked before the IOAPIC
// takes over. ACPI 6.5, "Platforms with APIC and Dual 8259 Support"
#define MADT_FLAG_PCAT_COMPAT (1u << 0)

// ACPI 6.3, the first with MADT_LAPIC_ONLINE_CAPABLE.
#define MADT_REVISION_ONLINE_CAPABLE 5

// Types not named here (SAPIC, GIC, OEM types from 0x80) are skipped.
// ACPI 6.5, "Multiple APIC Description Table (MADT)", Interrupt Controller
// Structure Types
#define MADT_TYPE_LOCAL_APIC          0x00
#define MADT_TYPE_IO_APIC             0x01
#define MADT_TYPE_INT_SOURCE_OVERRIDE 0x02
#define MADT_TYPE_NMI_SOURCE          0x03
#define MADT_TYPE_LOCAL_APIC_NMI      0x04
#define MADT_TYPE_LOCAL_APIC_OVERRIDE 0x05
#define MADT_TYPE_LOCAL_X2APIC        0x09
#define MADT_TYPE_LOCAL_X2APIC_NMI    0x0A

// length covers the whole structure. The next one starts right after it, with
// no alignment.
typedef struct __attribute__((packed)) {
    uint8_t type;
    uint8_t length;
} madt_entry_t;

// ACPI 6.5, "Processor Local APIC Structure"
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_LOCAL_APIC
    uint8_t  uid;       // ties the entry to a processor object in the DSDT
    uint8_t  apic_id;
    uint32_t flags;
} madt_local_apic_t;

_Static_assert(sizeof(madt_local_apic_t) == 8, "madt_local_apic_t size");

// Both processor structures use these flags.
// ACPI 6.5, "Processor Local APIC Structure", Local APIC Flags
#define MADT_LAPIC_ENABLED        (1u << 0) // the processor is usable
#define MADT_LAPIC_ONLINE_CAPABLE (1u << 1) // the platform can enable it at OS runtime (revision 5 and up)

// Firmware marks absent processors with the broadcast APIC ID. SDM Vol. 3A,
// "Physical Destination Mode" and "ICR Operation in x2APIC Mode"
#define MADT_LAPIC_ID_BROADCAST  0xFFu
#define MADT_X2APIC_ID_BROADCAST 0xFFFFFFFFu

// ACPI 6.5, "I/O APIC Structure".
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_IO_APIC
    uint8_t  ioapic_id;
    uint8_t  reserved;
    uint32_t address;
    uint32_t gsi_base;  // global system interrupt number of its first input
} madt_io_apic_t;

_Static_assert(sizeof(madt_io_apic_t)             == 12, "madt_io_apic_t size");
_Static_assert(offsetof(madt_io_apic_t, address)  == 4, "madt_io_apic_t address offset");
_Static_assert(offsetof(madt_io_apic_t, gsi_base) == 8, "madt_io_apic_t gsi_base offset");

// An ISA IRQ that reaches the IOAPIC on another input, or with a non-ISA
// polarity or trigger mode. The PIT's IRQ 0 on GSI 2 is the classic one.
// ACPI 6.5, "Interrupt Source Override Structure"
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_INT_SOURCE_OVERRIDE
    uint8_t  bus;       // 0, for ISA
    uint8_t  source;
    uint32_t gsi;
    uint16_t flags;     // MPS INTI flags: polarity and trigger mode
} madt_int_source_override_t;

_Static_assert(sizeof(madt_int_source_override_t) == 10, "madt_int_source_override_t size");

// An IOAPIC input that carries NMI.
// ACPI 6.5, "Non-Maskable Interrupt (NMI) Source Structure"
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_NMI_SOURCE
    uint16_t flags;     // MPS INTI flags
    uint32_t gsi;
} madt_nmi_source_t;

_Static_assert(sizeof(madt_nmi_source_t) == 8, "madt_nmi_source_t size");

// Which local APIC input, LINT0 or LINT1, is wired to NMI.
// ACPI 6.5, "Local APIC NMI Structure"
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_LOCAL_APIC_NMI
    uint8_t  uid;       // 0xFF for every processor
    uint16_t flags;     // MPS INTI flags
    uint8_t  lint;
} madt_local_apic_nmi_t;

_Static_assert(sizeof(madt_local_apic_nmi_t) == 6, "madt_local_apic_nmi_t size");

// A 64-bit replacement for acpi_madt_t.lapic_phys. At most one may appear.
// ACPI 6.5, "Local APIC Address Override Structure"
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_LOCAL_APIC_OVERRIDE
    uint16_t reserved;
    uint64_t address;
} madt_local_apic_override_t;

_Static_assert(sizeof(madt_local_apic_override_t)            == 12, "madt_local_apic_override_t size");
_Static_assert(offsetof(madt_local_apic_override_t, address) == 4, "madt_local_apic_override_t address offset");

// For IDs of 255 and up. Processors below 255 belong in Local APIC structures.
// ACPI 6.5, "Processor Local x2APIC Structure"
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_LOCAL_X2APIC
    uint16_t reserved;
    uint32_t x2apic_id;
    uint32_t flags;
    uint32_t uid;
} madt_local_x2apic_t;

_Static_assert(sizeof(madt_local_x2apic_t)              == 16, "madt_local_x2apic_t size");
_Static_assert(offsetof(madt_local_x2apic_t, x2apic_id) == 4, "madt_local_x2apic_t x2apic_id offset");
_Static_assert(offsetof(madt_local_x2apic_t, uid)       == 12, "madt_local_x2apic_t uid offset");

// ACPI 6.5, "Local x2APIC NMI Structure".
typedef struct __attribute__((packed)) {
    madt_entry_t entry; // MADT_TYPE_LOCAL_X2APIC_NMI
    uint16_t flags;     // MPS INTI flags
    uint32_t uid;       // 0xFFFFFFFF for every processor
    uint8_t  lint;
    uint8_t  reserved[3];
} madt_local_x2apic_nmi_t;

_Static_assert(sizeof(madt_local_x2apic_nmi_t) == 12, "madt_local_x2apic_nmi_t size");

typedef struct {
    uint32_t apic_id;
    uint32_t uid;
} madt_cpu_t;

typedef struct {
    uint64_t phys;
    uint32_t gsi_base;
    uint8_t  id;
} madt_ioapic_t;

typedef struct {
    uint64_t lapic_phys;         // after any Local APIC Address Override
    uint32_t flags;
    uint32_t cpu_count;          // usable: enabled, a real APIC ID, listed once
    uint32_t cpu_online_capable; // the platform could enable them at runtime
    uint32_t cpu_disabled;       // not enabled, not online capable, or the broadcast APIC ID
    uint32_t cpu_duplicate;
    uint32_t ioapic_count;
    uint32_t override_count;
    uint32_t nmi_count;
    uint32_t other_count;        // structures this parser doesn't read
} madt_info_t;

// Copies usable CPUs, each once, in MADT order, so cpus[0] should be the boot
// CPU. x2APIC entries below 255 are skipped if Local APIC ones exist, as Linux
// does. Null arrays with cap 0 only count. Doesn't check the checksum.
kstatus_t madt_parse(const acpi_madt_t *madt, madt_info_t *info, madt_cpu_t *cpus, size_t cpu_cap,
                     madt_ioapic_t *ioapics, size_t ioapic_cap);

#endif // ACPI_MADT_H
