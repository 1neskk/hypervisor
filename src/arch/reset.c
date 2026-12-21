#include "arch/reset.h"
#include "acpi/acpi.h"
#include "panic.h"
#include "serial.h"

// I/O ports are 16 bits wide.
#define IO_PORT_MAX 0xFFFFu

void platform_reset(void) {
    __asm__ volatile("cli" : : : "memory", "cc");

    const acpi_platform_t *platform = acpi_platform();
    if (platform) {
        const fadt_info_t *fadt = &platform->fadt;
        if ((fadt->flags & FADT_FLAG_RESET_REG_SUP) != 0
            && fadt->reset_reg.space_id == ACPI_GAS_SPACE_SYSTEM_IO
            && fadt->reset_reg.address != 0 && fadt->reset_reg.address <= IO_PORT_MAX) {
            outb((uint16_t)fadt->reset_reg.address, fadt->reset_value);
        }
    }

    outb(RST_CNT_PORT, RST_CNT_SYS_RST | RST_CNT_RST_CPU);
    panic("[reset] the machine did not reset");
}
