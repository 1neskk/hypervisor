#include "kernel.h"
#include "serial.h"

static __attribute__((noreturn)) void halt(void) { for(;;) __asm__ volatile("cli; hlt"); }

// Bounds of .init_array, see link.ld.
extern void (*const __init_array_start[])(void);
extern void (*const __init_array_end[])(void);

static void run_constructors(void) {
    for (void (*const *ctor)(void) = __init_array_start; ctor != __init_array_end; ctor++)
        (*ctor)();
}

void kmain(boot_info_t *boot_info) {
    uart_init();

    uint64_t rsp, cr3;
    __asm__ volatile( "mov %%rsp, %0;"
                      "mov %%cr3, %1;"
                      : "=r"(rsp), "=r"(cr3));

    run_constructors();

    puts("[kernel] Hello, kernel World!\n");

    kstatus_t status = kernel_init(boot_info, rsp, cr3);
    if (kstatus_failed(status)) {
        puts("[kernel] ERROR: Kernel initialization failed: ");
        puts(kstatus_str(status));
        puts("\n");
        halt();
    }

    // Fills the framebuffer with a color if available.
    if (boot_info->framebuffer.base) {
        volatile uint32_t *fb = (volatile uint32_t *)(boot_info->framebuffer.base + boot_info->hhdm_offset);
        for (uint32_t y = 0; y < boot_info->framebuffer.height; y++) {
            for (uint32_t x = 0; x < boot_info->framebuffer.width; x++) {
                fb[y * (boot_info->framebuffer.pitch / (boot_info->framebuffer.bpp / 8)) + x] = 0xFFFFFFFF; // ARGB
            }
        }
    }

    // "FAIL" branch is never reached since kernel_init() halts on failure, but this is here for completeness.
    puts(kstatus_succeeded(status) ? "[kernel] SUCCESS: Kernel initialized successfully.\n" : "[kernel] FAIL: Kernel initialization failed.\n");
    halt();
}
