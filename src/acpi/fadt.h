#ifndef ACPI_FADT_H
#define ACPI_FADT_H

#include <stddef.h>
#include <stdint.h>
#include "acpi/tables.h"
#include "status.h"

// The FADT describes the fixed ACPI hardware: where the PM1 control registers
// are (writing SLP_TYP and SLP_EN there enters S5), the ACPI PM timer, the
// reset register, the SCI, and whether the platform is HW-reduced. The VMM
// traps guest writes to PM1 control and the reset register, and emulates the
// PM timer for Windows.

// ACPI 6.5, "Fixed ACPI Description Table (FADT)". The signature is older
// than the table's name.
#define ACPI_SIG_FADT "FACP"

// The ACPI 1.0 FADT ends after flags. Later revisions append fields, so a
// table may stop anywhere from here to sizeof(acpi_fadt_t).
#define FADT_ACPI1_SIZE 116

// ACPI 6.5, "Fixed ACPI Description Table (FADT)", the revision 6 layout. The
// 32-bit block addresses are I/O ports; each X_ field is the 64-bit GAS that
// replaces one of them.
typedef struct __attribute__((packed)) {
    acpi_sdt_header_t header;  // signature ACPI_SIG_FADT
    uint32_t firmware_ctrl;    // FACS, 32-bit
    uint32_t dsdt;             // DSDT, 32-bit
    uint8_t  reserved0;        // INT_MODEL in ACPI 1.0
    uint8_t  preferred_pm_profile;
    uint16_t sci_int;          // the SCI's 8259 IRQ, or its GSI when there is no 8259
    uint32_t smi_cmd;
    uint8_t  acpi_enable;
    uint8_t  acpi_disable;
    uint8_t  s4bios_req;
    uint8_t  pstate_cnt;
    uint32_t pm1a_evt_blk;
    uint32_t pm1b_evt_blk;
    uint32_t pm1a_cnt_blk;     // I/O port of the PM1a control registers
    uint32_t pm1b_cnt_blk;     // I/O port of the PM1b control registers, 0 if absent
    uint32_t pm2_cnt_blk;
    uint32_t pm_tmr_blk;       // I/O port of the PM timer
    uint32_t gpe0_blk;
    uint32_t gpe1_blk;
    uint8_t  pm1_evt_len;
    uint8_t  pm1_cnt_len;      // bytes in each PM1 control block, at least 2
    uint8_t  pm2_cnt_len;
    uint8_t  pm_tmr_len;       // bytes in the PM timer block, 4 when there is a timer
    uint8_t  gpe0_blk_len;
    uint8_t  gpe1_blk_len;
    uint8_t  gpe1_base;
    uint8_t  cst_cnt;
    uint16_t p_lvl2_lat;
    uint16_t p_lvl3_lat;
    uint16_t flush_size;
    uint16_t flush_stride;
    uint8_t  duty_offset;
    uint8_t  duty_width;
    uint8_t  day_alrm;
    uint8_t  mon_alrm;
    uint8_t  century;
    uint16_t iapc_boot_arch;   // FADT_BOOT_ARCH_*; reserved (0) in ACPI 1.0
    uint8_t  reserved1;
    uint32_t flags;            // FADT_FLAG_*
    // ACPI 1.0 ends here.
    acpi_gas_t reset_reg;      // meaningful only with FADT_FLAG_RESET_REG_SUP
    uint8_t  reset_value;      // what to write to reset_reg
    uint16_t arm_boot_arch;
    uint8_t  minor_version;
    uint64_t x_firmware_ctrl;
    uint64_t x_dsdt;
    acpi_gas_t x_pm1a_evt_blk;
    acpi_gas_t x_pm1b_evt_blk;
    acpi_gas_t x_pm1a_cnt_blk;
    acpi_gas_t x_pm1b_cnt_blk;
    acpi_gas_t x_pm2_cnt_blk;
    acpi_gas_t x_pm_tmr_blk;
    acpi_gas_t x_gpe0_blk;
    acpi_gas_t x_gpe1_blk;
    acpi_gas_t sleep_control_reg; // HW-reduced platforms: write SLP_TYP and SLP_EN here
    acpi_gas_t sleep_status_reg;  // HW-reduced platforms: WAK_STS
    uint64_t hypervisor_vendor_identity;
} acpi_fadt_t;

_Static_assert(sizeof(acpi_fadt_t)                               == 276, "acpi_fadt_t size");
_Static_assert(offsetof(acpi_fadt_t, sci_int)                    == 46, "acpi_fadt_t sci_int offset");
_Static_assert(offsetof(acpi_fadt_t, pm1a_cnt_blk)               == 64, "acpi_fadt_t pm1a_cnt_blk offset");
_Static_assert(offsetof(acpi_fadt_t, pm_tmr_blk)                 == 76, "acpi_fadt_t pm_tmr_blk offset");
_Static_assert(offsetof(acpi_fadt_t, pm1_cnt_len)                == 89, "acpi_fadt_t pm1_cnt_len offset");
_Static_assert(offsetof(acpi_fadt_t, pm_tmr_len)                 == 91, "acpi_fadt_t pm_tmr_len offset");
_Static_assert(offsetof(acpi_fadt_t, iapc_boot_arch)             == 109, "acpi_fadt_t iapc_boot_arch offset");
_Static_assert(offsetof(acpi_fadt_t, flags)                      == 112, "acpi_fadt_t flags offset");
_Static_assert(offsetof(acpi_fadt_t, reset_reg)                  == FADT_ACPI1_SIZE, "acpi_fadt_t reset_reg offset");
_Static_assert(offsetof(acpi_fadt_t, reset_value)                == 128, "acpi_fadt_t reset_value offset");
_Static_assert(offsetof(acpi_fadt_t, x_pm1a_cnt_blk)             == 172, "acpi_fadt_t x_pm1a_cnt_blk offset");
_Static_assert(offsetof(acpi_fadt_t, x_pm1b_cnt_blk)             == 184, "acpi_fadt_t x_pm1b_cnt_blk offset");
_Static_assert(offsetof(acpi_fadt_t, x_pm_tmr_blk)               == 208, "acpi_fadt_t x_pm_tmr_blk offset");
_Static_assert(offsetof(acpi_fadt_t, sleep_control_reg)          == 244, "acpi_fadt_t sleep_control_reg offset");
_Static_assert(offsetof(acpi_fadt_t, sleep_status_reg)           == 256, "acpi_fadt_t sleep_status_reg offset");
_Static_assert(offsetof(acpi_fadt_t, hypervisor_vendor_identity) == 268, "acpi_fadt_t hypervisor_vendor_identity offset");

// ACPI 6.5, "Fixed ACPI Description Table Fixed Feature Flags".
#define FADT_FLAG_TMR_VAL_EXT               (1u << 8)  // the PM timer counts 32 bits, not 24
#define FADT_FLAG_RESET_REG_SUP             (1u << 10) // reset_reg and reset_value reset the system
#define FADT_FLAG_HW_REDUCED_ACPI           (1u << 20) // no fixed ACPI hardware: sleep through sleep_control_reg
#define FADT_FLAG_LOW_POWER_S0_IDLE_CAPABLE (1u << 21) // S0 idle is at least as efficient as S3

// ACPI 6.5, "IA-PC Boot Architecture Flags".
#define FADT_BOOT_ARCH_LEGACY_DEVICES       (1u << 0) // ISA devices the OS can't enumerate exist
#define FADT_BOOT_ARCH_8042                 (1u << 1) // an 8042 keyboard controller (ports 60h and 64h)
#define FADT_BOOT_ARCH_VGA_NOT_PRESENT      (1u << 2) // don't probe VGA ports and memory
#define FADT_BOOT_ARCH_MSI_NOT_SUPPORTED    (1u << 3)
#define FADT_BOOT_ARCH_PCIE_ASPM_CONTROLS   (1u << 4) // the OS must not enable ASPM
#define FADT_BOOT_ARCH_CMOS_RTC_NOT_PRESENT (1u << 5) // no RTC at ports 70h and 71h

// What the VMM keeps from the FADT, the same whatever its revision. A GAS
// whose address is 0 is a register the platform doesn't have.
typedef struct {
    uint8_t  revision;  // header revision
    uint32_t flags;     // FADT_FLAG_*
    uint16_t boot_arch; // IAPC_BOOT_ARCH, FADT_BOOT_ARCH_*
    uint16_t sci_irq;
    acpi_gas_t pm1a_cnt, pm1b_cnt, pm_tmr;
    acpi_gas_t reset_reg; // meaningful only with FADT_FLAG_RESET_REG_SUP
    uint8_t  reset_value;
    acpi_gas_t sleep_control, sleep_status; // the HW-reduced S5 path
} fadt_info_t;

// Reads the FADT into *info. table must be readable for table->length bytes,
// as acpi_table_find() returns it; this does not check the checksum again.
//
// A field past the end of an older, shorter FADT reads as 0. PM1a control,
// PM1b control and the PM timer come from their X_ GAS when its address is
// nonzero, and otherwise from the legacy I/O port fields.
//
// KSTATUS_MALFORMED when the table is shorter than the ACPI 1.0 FADT, or when
// a legacy block it has to convert is too long for a GAS's 8-bit width.
kstatus_t fadt_parse(const acpi_sdt_header_t *table, fadt_info_t *info);

#endif // ACPI_FADT_H
