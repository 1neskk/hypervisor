#ifndef ARCH_RESET_H
#define ARCH_RESET_H

// The PCH's Reset Control register. Writing 06h resets the host without a power
// cycle, and the target's FADT names it as the reset register.
// Intel 300 Series Chipset Family PCH Datasheet Vol. 1, "Reset Behavior"
#define RST_CNT_PORT    0xCF9u
#define RST_CNT_SYS_RST (1u << 1)
#define RST_CNT_RST_CPU (1u << 2)

// Tries the FADT's reset register if it is in I/O space, then RST_CNT. Halts
// this CPU if neither resets. ACPI 6.5, "Reset Register"
[[noreturn]] void platform_reset(void);

#endif // ARCH_RESET_H
