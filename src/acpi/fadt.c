#include "acpi/fadt.h"
#include "mem.h"

// ACPI 6.5, "Fixed ACPI Description Table (FADT)": when an X_ field's address
// is nonzero, OSPM must ignore the 32-bit field it replaces. Otherwise the
// legacy field is an I/O port, len bytes wide; it becomes a System I/O GAS
// with an undefined access size, as ACPICA converts it. False when len bytes
// don't fit the GAS's 8-bit width, which no real register block needs.
static bool pick_block(const acpi_gas_t *x_block, uint32_t port, uint8_t len, acpi_gas_t *out) {
    if (x_block->address != 0) {
        *out = *x_block;
        return true;
    }
    if (port == 0) {
        *out = (acpi_gas_t){0};
        return true;
    }
    if (len > UINT8_MAX / 8) {
        return false;
    }
    *out = (acpi_gas_t){
        .space_id = ACPI_GAS_SPACE_SYSTEM_IO,
        .bit_width = (uint8_t)(len * 8),
        .address = port,
    };
    return true;
}

kstatus_t fadt_parse(const acpi_sdt_header_t *table, fadt_info_t *info) {
    if (!table || !info) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    uint32_t length = table->length;
    if (length < FADT_ACPI1_SIZE) {
        return KSTATUS_MALFORMED;
    }

    // Older revisions are shorter: copy what the table has into a zeroed
    // revision 6 layout, so a field it doesn't have reads as 0.
    acpi_fadt_t fadt;
    memset(&fadt, 0, sizeof fadt);
    memcpy(&fadt, table, length < sizeof fadt ? length : sizeof fadt);

    fadt_info_t found = {
        .revision = fadt.header.revision,
        .flags = fadt.flags,
        .boot_arch = fadt.iapc_boot_arch,
        .sci_irq = fadt.sci_int,
        .reset_reg = fadt.reset_reg,
        .reset_value = fadt.reset_value,
        .sleep_control = fadt.sleep_control_reg,
        .sleep_status = fadt.sleep_status_reg,
    };
    if (!pick_block(&fadt.x_pm1a_cnt_blk, fadt.pm1a_cnt_blk, fadt.pm1_cnt_len, &found.pm1a_cnt)
        || !pick_block(&fadt.x_pm1b_cnt_blk, fadt.pm1b_cnt_blk, fadt.pm1_cnt_len, &found.pm1b_cnt)
        || !pick_block(&fadt.x_pm_tmr_blk, fadt.pm_tmr_blk, fadt.pm_tmr_len, &found.pm_tmr)) {
        return KSTATUS_MALFORMED;
    }

    *info = found;
    return KSTATUS_SUCCESS;
}
