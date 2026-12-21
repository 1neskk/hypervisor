#include "kernel.h"
#include "arch/mmu.h"
#include "console.h"
#include "mm/hhdm.h"
#include "panic.h"
#include "serial.h"
#include "vmx/vmm.h"

// Bounds of .init_array, see link.ld.
extern void (*const __init_array_start[])(void);
extern void (*const __init_array_end[])(void);

static void run_constructors(void) {
    for (void (*const *ctor)(void) = __init_array_start; ctor != __init_array_end; ctor++)
        (*ctor)();
}

static void init_boot_cpu(boot_info_t *boot_info, uint64_t cr3) {
    uart_init();

    uint64_t rsp;
    __asm__ volatile("mov %%rsp, %0" : "=r"(rsp));

    run_constructors();

    puts("[kernel] Hello, kernel World!\n");

    kstatus_t status = kernel_init(boot_info, rsp, cr3);
    if (kstatus_failed(status)) {
        puts("[kernel] ERROR: Kernel initialization failed: ");
        puts(kstatus_str(status));
        puts("\n");
        panic("[kernel] kernel_init failed");
    }
}

[[noreturn]] void kmain(boot_info_t *boot_info, uint64_t caller_phys) {
    // The loader's tables, which the boot CPU's checks still read.
    uint64_t loader_cr3 = read_cr3();

    // The CPUs before this one run guest 0 already, and their exit handlers
    // may print. Held until VMLAUNCH, so this CPU's bring-up prints whole.
    console_lock();

    // Only the boot CPU sees false: the APs enter after it has launched.
    static bool kernel_ready;
    kstatus_t status;
    if (!kernel_ready) {
        init_boot_cpu(boot_info, loader_cr3);
        kernel_ready = true;
    } else {
        status = kernel_init_ap();
        if (kstatus_failed(status)) {
            puts("[kernel] ERROR: AP bring-up failed: ");
            puts(kstatus_str(status));
            puts("\n");
            panic("[kernel] kernel_init_ap failed");
        }
    }

    status = vmm_cpu_on();
    if (kstatus_failed(status)) {
        puts("[kernel] ERROR: VMXON failed: ");
        puts(kstatus_str(status));
        puts("\n");
        panic("[kernel] vmm_cpu_on failed");
    }

    // hvboot's save area, on the firmware stack of this CPU. The firmware's
    // identity map put it there, so its virtual address is physical.
    if (!hhdm_covers(caller_phys, sizeof(boot_caller_state_t))) {
        kv("[kernel] ERROR: The caller state is outside the HHDM: ", caller_phys);
        panic("[kernel] bad caller state");
    }
    status = vmm_cpu_launch(phys_to_virt(caller_phys));
    puts("[kernel] ERROR: Could not launch guest 0: ");
    puts(kstatus_str(status));
    puts("\n");
    panic("[kernel] vmm_cpu_launch failed");
}
