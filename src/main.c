#include "kernel.h"
#include "arch/mmu.h"
#include "arch/percpu.h"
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

void kmain(boot_info_t *boot_info) {
    // The loader's tables. The return address is in loader code that only
    // they map, so they go back into CR3 before the return.
    uint64_t loader_cr3 = read_cr3();

    // Only the boot CPU sees false: the APs enter after it has returned.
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

    // The last CPU in reports for all of them, so SUCCESS is the boot's last
    // kernel line.
    uint32_t in_root = 0;
    for (uint32_t i = 0; i < percpu_count(); i++) {
        in_root += percpu_get(i)->vmxon_phys != 0;
    }
    if (in_root == percpu_count()) {
        puts("[vmx] ");
        putdec(in_root);
        puts(" of ");
        putdec(percpu_count());
        puts(" processors in VMX root operation.\n");
        puts("[kernel] SUCCESS: Kernel initialized successfully.\n");
    }

    // Back to the firmware, which runs on in VMX root operation, with
    // interrupts on again once the loader restores RFLAGS. The VMM keeps
    // interrupts off in VMX root, so this is a known, temporary state: VMLAUNCH
    // replaces this return once the firmware can run as guest 0.
    write_cr3(loader_cr3);
}
