#ifndef ARCH_RESET_H
#define ARCH_RESET_H

// The PCH's Reset Control register, RST_CNT, at I/O port CF9h. Writing 06h,
// SYS_RST and RST_CPU, resets the host without a power cycle. Intel 300 Series
// Chipset Family PCH Datasheet Vol. 1, "Reset Behavior"; later PCHs keep the
// register, and the target's FADT names CF9h and 06h as its reset register.
#define RST_CNT_PORT    0xCF9u
#define RST_CNT_SYS_RST (1u << 1)
#define RST_CNT_RST_CPU (1u << 2)

// Resets the whole machine: through the FADT's reset register when the
// platform has one in I/O space (ACPI 6.5, "Reset Register"), then through
// RST_CNT. Never returns; halts this CPU if neither reset happened.
[[noreturn]] void platform_reset(void);

#endif // ARCH_RESET_H
