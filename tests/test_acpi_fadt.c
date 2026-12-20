#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "acpi/fadt.h"
#include "test.h"

// FADTs are built as a revision 6 acpi_fadt_t and cut to the length under
// test. fadt_parse() trusts the checksum acpi_table_find() already checked,
// so these tables don't set one.

static acpi_gas_t io_gas(uint8_t bit_width, uint8_t access_size, uint64_t port) {
    return (acpi_gas_t){
        .space_id = ACPI_GAS_SPACE_SYSTEM_IO, .bit_width = bit_width, .access_size = access_size, .address = port,
    };
}

static acpi_gas_t mem_gas(uint8_t bit_width, uint8_t access_size, uint64_t address) {
    return (acpi_gas_t){
        .space_id = ACPI_GAS_SPACE_SYSTEM_MEMORY, .bit_width = bit_width, .access_size = access_size, .address = address,
    };
}

static acpi_fadt_t new_fadt(uint8_t revision, uint32_t length) {
    acpi_fadt_t fadt;
    memset(&fadt, 0, sizeof fadt);
    memcpy(fadt.header.signature, ACPI_SIG_FADT, sizeof fadt.header.signature);
    fadt.header.revision = revision;
    fadt.header.length = length;
    return fadt;
}

// Copies the first fadt->header.length bytes to a heap block of exactly that
// size, so ASan catches a read past the table's end.
static acpi_sdt_header_t *heap_table(const acpi_fadt_t *fadt) {
    size_t length = fadt->header.length;
    acpi_sdt_header_t *table = malloc(length);
    CHECK(table != nullptr);
    memcpy(table, fadt, length < sizeof *fadt ? length : sizeof *fadt);
    return table;
}

static bool gas_eq(acpi_gas_t a, acpi_gas_t b) {
    return a.space_id == b.space_id && a.bit_width == b.bit_width && a.bit_offset == b.bit_offset
           && a.access_size == b.access_size && a.address == b.address;
}

#define GAS_ACCESS_UNDEFINED 0
#define GAS_ACCESS_BYTE      1
#define GAS_ACCESS_WORD      2
#define GAS_ACCESS_DWORD     3

// The target's FADT, dumped from /sys/firmware/acpi/tables/FACP on its Arch
// install: AMI firmware, OEM "ALASKA", revision 6, 276 bytes, the whole
// revision 6 layout. As AMI firmware does, it fills both the legacy and the X_
// fields with the same registers.
static const uint8_t target_fadt_bytes[] = {
#embed "fixtures/target-fadt.bin"
};

_Static_assert(sizeof target_fadt_bytes == sizeof(acpi_fadt_t), "the target's FADT is the full revision 6 layout");

// The target's values. TARGET_FLAGS has FADT_FLAG_RESET_REG_SUP set, and
// TMR_VAL_EXT, HW_REDUCED_ACPI and LOW_POWER_S0_IDLE_CAPABLE clear.
#define TARGET_PM1A_CNT  0x1804
#define TARGET_PM_TMR    0x1808
#define TARGET_RESET     0xCF9
#define TARGET_RESET_VAL 0x06
#define TARGET_SCI       9
#define TARGET_FLAGS     0x0003C6E5u
#define TARGET_BOOT_ARCH FADT_BOOT_ARCH_PCIE_ASPM_CONTROLS

// A copy of the target's FADT for a test to change. fadt_parse() doesn't check
// the checksum, so a change doesn't have to fix it.
static acpi_fadt_t target_fadt(void) {
    acpi_fadt_t fadt;
    memcpy(&fadt, target_fadt_bytes, sizeof fadt);
    return fadt;
}

static void test_target(void) {
    CHECK(acpi_checksum_ok(target_fadt_bytes, sizeof target_fadt_bytes));
    acpi_fadt_t fadt = target_fadt();
    CHECK_EQ(fadt.header.length, sizeof target_fadt_bytes);
    acpi_sdt_header_t *table = heap_table(&fadt);
    fadt_info_t info;
    memset(&info, 0xA5, sizeof info);

    CHECK_EQ(fadt_parse(table, &info), KSTATUS_SUCCESS);
    CHECK_EQ(info.revision, 6);
    CHECK_EQ(info.flags, TARGET_FLAGS);
    // The reset register works, the PM timer counts 24 bits, the platform has
    // fixed ACPI hardware, and S0 idle is not preferred over S3.
    CHECK_EQ(info.flags & FADT_FLAG_RESET_REG_SUP, FADT_FLAG_RESET_REG_SUP);
    CHECK_EQ(info.flags & FADT_FLAG_TMR_VAL_EXT, 0);
    CHECK_EQ(info.flags & FADT_FLAG_HW_REDUCED_ACPI, 0);
    CHECK_EQ(info.flags & FADT_FLAG_LOW_POWER_S0_IDLE_CAPABLE, 0);
    CHECK_EQ(info.boot_arch, TARGET_BOOT_ARCH);
    CHECK_EQ(info.sci_irq, TARGET_SCI);
    CHECK(gas_eq(info.pm1a_cnt, io_gas(16, GAS_ACCESS_WORD, TARGET_PM1A_CNT)));
    CHECK(gas_eq(info.pm_tmr, io_gas(32, GAS_ACCESS_DWORD, TARGET_PM_TMR)));
    CHECK(gas_eq(info.reset_reg, io_gas(8, GAS_ACCESS_BYTE, TARGET_RESET)));
    CHECK_EQ(info.reset_value, TARGET_RESET_VAL);
    CHECK(gas_eq(info.sleep_control, (acpi_gas_t){0}));
    CHECK(gas_eq(info.sleep_status, (acpi_gas_t){0}));
    // X_PM1b_CNT_BLK has a space ID and an access size, but address 0, and
    // the legacy PM1b port is 0 too: there is no PM1b block.
    CHECK(fadt.x_pm1b_cnt_blk.space_id == ACPI_GAS_SPACE_SYSTEM_IO && fadt.x_pm1b_cnt_blk.address == 0);
    CHECK(gas_eq(info.pm1b_cnt, (acpi_gas_t){0}));
    free(table);

    CHECK_EQ(fadt_parse(nullptr, &info), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(fadt_parse(&fadt.header, nullptr), KSTATUS_INVALID_ARGUMENT);
}

// When an X_ field's address is nonzero it wins, even when the legacy field
// names a different port.
static void test_x_fields_win(void) {
    acpi_fadt_t fadt = target_fadt();
    fadt.x_pm1a_cnt_blk = io_gas(16, GAS_ACCESS_WORD, 0x404);
    fadt.pm1b_cnt_blk = 0x2004;
    fadt.x_pm1b_cnt_blk = mem_gas(16, GAS_ACCESS_WORD, 0xFED80404ull);
    fadt.x_pm_tmr_blk = mem_gas(32, GAS_ACCESS_DWORD, 0xFED80408ull);

    fadt_info_t info;
    CHECK_EQ(fadt_parse(&fadt.header, &info), KSTATUS_SUCCESS);
    CHECK(gas_eq(info.pm1a_cnt, io_gas(16, GAS_ACCESS_WORD, 0x404)));
    CHECK(gas_eq(info.pm1b_cnt, mem_gas(16, GAS_ACCESS_WORD, 0xFED80404ull)));
    CHECK(gas_eq(info.pm_tmr, mem_gas(32, GAS_ACCESS_DWORD, 0xFED80408ull)));
}

// With the X_ fields zeroed, the legacy ports become System I/O GAS, as wide
// as their LEN fields say, with an undefined access size.
static void test_legacy_fields(void) {
    acpi_fadt_t fadt = target_fadt();
    fadt.x_pm1a_cnt_blk = (acpi_gas_t){0};
    fadt.x_pm_tmr_blk = (acpi_gas_t){0};
    fadt.pm1b_cnt_blk = 0x2004;

    fadt_info_t info;
    CHECK_EQ(fadt_parse(&fadt.header, &info), KSTATUS_SUCCESS);
    CHECK(gas_eq(info.pm1a_cnt, io_gas(16, GAS_ACCESS_UNDEFINED, TARGET_PM1A_CNT)));
    CHECK(gas_eq(info.pm1b_cnt, io_gas(16, GAS_ACCESS_UNDEFINED, 0x2004)));
    CHECK(gas_eq(info.pm_tmr, io_gas(32, GAS_ACCESS_UNDEFINED, TARGET_PM_TMR)));

    // A legacy block too long for the GAS's 8-bit width can't be converted.
    fadt.pm1_cnt_len = 32;
    CHECK_EQ(fadt_parse(&fadt.header, &info), KSTATUS_MALFORMED);
    // 31 bytes is 248 bits, which still fits.
    fadt.pm1_cnt_len = 31;
    CHECK_EQ(fadt_parse(&fadt.header, &info), KSTATUS_SUCCESS);
    CHECK_EQ(info.pm1a_cnt.bit_width, 248);
    // With the X_ field set, the legacy length is never read.
    fadt.pm1_cnt_len = 32;
    fadt.x_pm1a_cnt_blk = io_gas(16, GAS_ACCESS_WORD, TARGET_PM1A_CNT);
    fadt.x_pm1b_cnt_blk = io_gas(16, GAS_ACCESS_WORD, 0x2004);
    CHECK_EQ(fadt_parse(&fadt.header, &info), KSTATUS_SUCCESS);
    CHECK_EQ(info.pm1a_cnt.bit_width, 16);
}

// An ACPI 1.0 FADT ends after flags: no reset register, no X_ fields, no sleep
// registers. The bytes after it in memory hold values that belong to no table
// and must not be read.
static void check_acpi1(const acpi_sdt_header_t *table) {
    fadt_info_t info;
    CHECK_EQ(fadt_parse(table, &info), KSTATUS_SUCCESS);
    CHECK_EQ(info.revision, 1);
    CHECK_EQ(info.flags, TARGET_FLAGS);
    CHECK_EQ(info.sci_irq, TARGET_SCI);
    CHECK(gas_eq(info.pm1a_cnt, io_gas(16, GAS_ACCESS_UNDEFINED, TARGET_PM1A_CNT)));
    CHECK(gas_eq(info.pm_tmr, io_gas(32, GAS_ACCESS_UNDEFINED, TARGET_PM_TMR)));
    CHECK(gas_eq(info.reset_reg, (acpi_gas_t){0}));
    CHECK_EQ(info.reset_value, 0);
    CHECK(gas_eq(info.sleep_control, (acpi_gas_t){0}));
}

static void test_acpi1(void) {
    acpi_fadt_t fadt = target_fadt();
    fadt.header.revision = 1;
    fadt.header.length = FADT_ACPI1_SIZE;
    fadt.iapc_boot_arch = 0; // reserved in ACPI 1.0
    fadt.x_pm1a_cnt_blk = io_gas(16, GAS_ACCESS_WORD, 0x404);
    fadt.sleep_control_reg = io_gas(8, GAS_ACCESS_BYTE, 0x500);

    // The full structure is in memory, X_ values included, past the 116
    // bytes the header claims.
    check_acpi1(&fadt.header);

    // A heap copy of exactly 116 bytes, so ASan catches any read past the end.
    acpi_sdt_header_t *table = heap_table(&fadt);
    check_acpi1(table);
    free(table);

    // One byte shorter cuts into flags.
    fadt.header.length = FADT_ACPI1_SIZE - 1;
    table = heap_table(&fadt);
    fadt_info_t info;
    CHECK_EQ(fadt_parse(table, &info), KSTATUS_MALFORMED);
    free(table);
}

// An ACPI 2.0 FADT (revision 3, 244 bytes) has the X_ fields but stops before
// the sleep registers.
static void test_acpi2(void) {
    acpi_fadt_t fadt = target_fadt();
    fadt.header.revision = 3;
    fadt.header.length = offsetof(acpi_fadt_t, sleep_control_reg);
    fadt.sleep_control_reg = io_gas(8, GAS_ACCESS_BYTE, 0x500);

    acpi_sdt_header_t *table = heap_table(&fadt);
    fadt_info_t info;
    CHECK_EQ(fadt_parse(table, &info), KSTATUS_SUCCESS);
    CHECK(gas_eq(info.pm1a_cnt, io_gas(16, GAS_ACCESS_WORD, TARGET_PM1A_CNT)));
    CHECK(gas_eq(info.reset_reg, io_gas(8, GAS_ACCESS_BYTE, TARGET_RESET)));
    CHECK(gas_eq(info.sleep_control, (acpi_gas_t){0}));
    free(table);
}

// A HW-reduced platform has no fixed ACPI hardware: it sleeps through the
// sleep control and status registers, and every PM block is absent.
static void test_hw_reduced(void) {
    acpi_fadt_t fadt = new_fadt(6, sizeof(acpi_fadt_t));
    fadt.flags = FADT_FLAG_HW_REDUCED_ACPI | FADT_FLAG_LOW_POWER_S0_IDLE_CAPABLE;
    fadt.iapc_boot_arch = FADT_BOOT_ARCH_VGA_NOT_PRESENT | FADT_BOOT_ARCH_CMOS_RTC_NOT_PRESENT;
    fadt.sleep_control_reg = mem_gas(8, GAS_ACCESS_BYTE, 0xFE000000ull);
    fadt.sleep_status_reg = mem_gas(8, GAS_ACCESS_BYTE, 0xFE000001ull);

    fadt_info_t info;
    CHECK_EQ(fadt_parse(&fadt.header, &info), KSTATUS_SUCCESS);
    CHECK_EQ(info.flags, FADT_FLAG_HW_REDUCED_ACPI | FADT_FLAG_LOW_POWER_S0_IDLE_CAPABLE);
    CHECK_EQ(info.boot_arch, FADT_BOOT_ARCH_VGA_NOT_PRESENT | FADT_BOOT_ARCH_CMOS_RTC_NOT_PRESENT);
    CHECK(gas_eq(info.pm1a_cnt, (acpi_gas_t){0}));
    CHECK(gas_eq(info.pm1b_cnt, (acpi_gas_t){0}));
    CHECK(gas_eq(info.pm_tmr, (acpi_gas_t){0}));
    CHECK(gas_eq(info.sleep_control, mem_gas(8, GAS_ACCESS_BYTE, 0xFE000000ull)));
    CHECK(gas_eq(info.sleep_status, mem_gas(8, GAS_ACCESS_BYTE, 0xFE000001ull)));
}

// The table may sit at any address: one byte past an aligned one, every
// multi-byte field is misaligned, and UBSan would flag a non-packed read.
static void test_misaligned(void) {
    acpi_fadt_t fadt = target_fadt();
    uint8_t *block = malloc(sizeof fadt + 1);
    CHECK(block != nullptr);
    memcpy(block + 1, &fadt, sizeof fadt);

    fadt_info_t info;
    CHECK_EQ(fadt_parse((const acpi_sdt_header_t *)(block + 1), &info), KSTATUS_SUCCESS);
    CHECK_EQ(info.sci_irq, TARGET_SCI);
    CHECK(gas_eq(info.pm_tmr, io_gas(32, GAS_ACCESS_DWORD, TARGET_PM_TMR)));
    free(block);
}

int main(void) {
    test_target();
    test_x_fields_win();
    test_legacy_fields();
    test_acpi1();
    test_acpi2();
    test_hw_reduced();
    test_misaligned();
    return test_result();
}
