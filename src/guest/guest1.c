#include "guest/guest1.h"
#include "acpi/build.h"
#include "arch/apic.h"
#include "arch/cr.h"
#include "arch/msr.h"
#include "arch/mtrr.h"
#include "console.h"
#include "guest/guest1_policy.h"
#include "guest/linux_boot.h"
#include "guest/ports.h"
#include "guest/state.h"
#include "guest/switch.h"
#include "guest/uart.h"
#include "lib/spinlock.h"
#include "mem.h"
#include "mm/hhdm.h"
#include "mm/pmm.h"
#include "pci/config.h"
#include "pci/filter.h"
#include "serial.h"
#include "vmx/caps.h"
#include "vmx/ept.h"
#include "vmx/instr.h"
#include "vmx/vmcs.h"
#include "vmx/vmm.h"

// Guest 1's ports. The sleep ports are the VMM's choice, and guest 1's FADT names
// them all.
#define PORT_COM1          0x3F8u
#define PORT_KEYBOARD      0x64u
#define PORT_SLEEP_CONTROL 0x600u
#define PORT_SLEEP_STATUS  0x601u
#define PORT_RESET         0xCF9u
#define KEYBOARD_RESET     0xFEu
#define RESET_CPU          (1u << 2)
#define RESET_VALUE        0x06u // a hard reset

static guest_t guest1 = {.id = GUEST_1, .vpid = GUEST_1 + 1};
static bool exists;
static bool running; // or frozen. Changes while no processor is in guest 1, or by one that then leaves it

static linux_config_t  config;
static linux_layout_t  layout;
static const uint8_t  *initramfs;
static uint8_t        *low;    // the memory behind the first 1 MiB
static uint8_t         apic_ids[UINT8_MAX];
static acpi_build_config_t tables;

static spinlock_t uart_lock;
static uart_t     uart;

static void print_line(const char *line) {
    console_lock();
    puts("[guest1] ");
    puts(line);
    puts("\n");
    console_unlock();
}

// The first 1 MiB of its RAM stands in for the addresses below 1 MiB, and the rest is
// mapped to itself. docs/architecture.md, "Memory"
static kstatus_t build_ept(const boot_guest1_t *boot) {
    const uint64_t flags = EPTE_RWX | (uint64_t)MTRR_TYPE_WB << EPTE_MEM_TYPE_SHIFT;
    kstatus_t status = vmm_new_ept(&guest1.ept);
    if (kstatus_succeeded(status)) {
        status = pagetable_map(&guest1.ept, 0, boot->low_ram.phys, LINUX_LOW_SIZE, flags);
    }
    if (kstatus_succeeded(status)) {
        status = pagetable_map(&guest1.ept, config.low_ram.base, config.low_ram.base, config.low_ram.size, flags);
    }
    if (kstatus_succeeded(status) && config.high_ram.size) {
        status = pagetable_map(&guest1.ept, config.high_ram.base, config.high_ram.base, config.high_ram.size, flags);
    }
    if (kstatus_succeeded(status)) {
        status = vmm_map_apic(&guest1);
    }
    guest1.eptp = ept_pointer(&guest1.ept);
    return status;
}

static kstatus_t build_msr_bitmap(void) {
    kstatus_t status = pmm_alloc(1, PAGE_SIZE, &guest1.msr_bitmap_phys);
    if (kstatus_failed(status)) {
        return status;
    }
    uint8_t *bitmap = phys_to_virt(guest1.msr_bitmap_phys);
    memset(bitmap, 0xFF, PAGE_SIZE);
    for (uint32_t i = 0; i < 2 * VMX_MSR_BITMAP_RANGE; i++) {
        bool high = i >= VMX_MSR_BITMAP_RANGE;
        uint32_t index = i % VMX_MSR_BITMAP_RANGE;
        msr_access_t access = guest1_msr_access((high ? VMX_MSR_BITMAP_HIGH_FIRST : 0) + index);
        if (access & MSR_READ) {
            bitmap[(high ? VMX_MSR_BITMAP_READ_HIGH : VMX_MSR_BITMAP_READ_LOW) + index / 8] &= ~(1u << (index % 8));
        }
        if (access & MSR_WRITE) {
            bitmap[(high ? VMX_MSR_BITMAP_WRITE_HIGH : VMX_MSR_BITMAP_WRITE_LOW) + index / 8] &= ~(1u << (index % 8));
        }
    }
    return KSTATUS_SUCCESS;
}

static kstatus_t new_vcpus(void) {
    kstatus_t status = percpu_count() <= sizeof apic_ids ? state_init() : KSTATUS_NOT_SUPPORTED;
    for (uint32_t i = 0; kstatus_succeeded(status) && i < percpu_count(); i++) {
        percpu_t *cpu = percpu_get(i);
        vcpu_t *vcpu;
        apic_ids[i] = (uint8_t)cpu->apic_id;
        status = vcpu_new(&guest1, cpu, &vcpu);
        if (kstatus_succeeded(status)) {
            status = state_new(&vcpu->state);
            cpu->vcpus[GUEST_1] = vcpu;
        }
    }
    return status;
}

static kstatus_t plan(const boot_guest1_t *boot) {
    if (boot->low_ram.size <= LINUX_LOW_SIZE || !hhdm_covers(boot->low_ram.phys, boot->low_ram.size)
        || !hhdm_covers(boot->kernel.phys, boot->kernel.size)
        || (boot->high_ram.size && !hhdm_covers(boot->high_ram.phys, boot->high_ram.size))
        || (boot->initramfs.size && !hhdm_covers(boot->initramfs.phys, boot->initramfs.size))
        || (boot->cmdline.size && !hhdm_covers(boot->cmdline.phys, boot->cmdline.size))) {
        return KSTATUS_MALFORMED;
    }
    low = phys_to_virt(boot->low_ram.phys);
    initramfs = phys_to_virt(boot->initramfs.phys);
    const mcfg_ecam_t *ecam = pci_ecam();
    config = (linux_config_t){
        .image = phys_to_virt(boot->kernel.phys),
        .image_size = boot->kernel.size,
        .initramfs_size = boot->initramfs.size,
        .cmdline = phys_to_virt(boot->cmdline.phys),
        .cmdline_size = boot->cmdline.size,
        .low_ram = {boot->low_ram.phys + LINUX_LOW_SIZE, boot->low_ram.size - LINUX_LOW_SIZE},
        .high_ram = {boot->high_ram.phys, boot->high_ram.size},
        .ecam = {ecam->base_phys, (ecam->bus_end + 1ull) << ECAM_BUS_SHIFT},
    };
    tables = (acpi_build_config_t){
        .apic_ids = apic_ids,
        .cpu_count = percpu_count(),
        .lapic_phys = XAPIC_DEFAULT_PHYS,
        .ecam = *ecam,
        .reset_port = PORT_RESET,
        .reset_value = RESET_VALUE,
        .sleep_control_port = PORT_SLEEP_CONTROL,
        .sleep_status_port = PORT_SLEEP_STATUS,
    };
    return linux_plan(&config, &layout);
}

void guest1_init(const boot_info_t *boot_info) {
    const boot_guest1_t *boot = &boot_info->guest1;
    if (!boot->low_ram.size) {
        puts("[guest1] hv.cfg defines no guest 1.\n");
        return;
    }
    kstatus_t status = plan(boot);
    if (kstatus_succeeded(status)) {
        status = build_ept(boot);
    }
    if (kstatus_succeeded(status)) {
        status = build_msr_bitmap();
    }
    if (kstatus_succeeded(status)) {
        status = ports_trap_all(&guest1);
    }
    if (kstatus_succeeded(status)) {
        status = pci_filter_add(&guest1);
    }
    if (kstatus_succeeded(status)) {
        status = new_vcpus();
    }
    if (kstatus_failed(status)) {
        for (uint32_t i = 0; i < percpu_count(); i++) {
            percpu_get(i)->vcpus[GUEST_1] = nullptr;
        }
        puts("[guest1] ERROR: There is no guest 1, because hv.cfg's can't run: ");
        puts(kstatus_str(status));
        puts("\n");
        return;
    }
    exists = true;
    puts("[guest1] Linux ");
    putdec(config.image_size / 1024);
    puts(" KiB, initramfs ");
    putdec(config.initramfs_size / 1024);
    puts(" KiB, RAM ");
    putdec((boot->low_ram.size + boot->high_ram.size) / 1024);
    puts(" KiB. It boots on the first switch.\n");
    kv("[guest1] RAM below 4 GiB at ", boot->low_ram.phys);
    kv("[guest1] kernel goes to     ", layout.load_phys);
}

bool guest1_exists(void) {
    return exists;
}

bool guest1_load(void) {
    if (running) {
        return false;
    }
    running = true;
    memset(low, 0, LINUX_LOW_SIZE);
    uint64_t rsdp_phys = 0;
    if (kstatus_failed(acpi_build(&tables, low + LINUX_LOW_ACPI, LINUX_LOW_ACPI_SIZE, LINUX_LOW_ACPI, &rsdp_phys))) {
        print_line("no room for the ACPI tables"); // Linux then finds one processor
    }
    linux_fill_low(&config, &layout, rsdp_phys, low);
    memcpy(phys_to_virt(layout.load_phys), config.image + layout.payload_offset, layout.payload_size);
    if (config.initramfs_size) {
        memcpy(phys_to_virt(layout.initramfs_phys), initramfs, config.initramfs_size);
    }
    guest1.pci_address = 0;
    guest1.frozen_tsc = 0;
    uart_reset(&uart, print_line);
    print_line("booting Linux");
    return true;
}

// boot.rst, "64-bit Boot Protocol": paging on, flat segments, RSI at the zero page.
static void enter_linux(vcpu_t *vcpu, guest_regs_t *regs) {
    const vmx_caps_t *caps = vmm_caps();
    const uint64_t cr0 = CR0_PE | CR0_MP | CR0_ET | CR0_NE | CR0_WP | CR0_PG;
    const uint32_t flat = VMX_AR_P | VMX_AR_S | VMX_AR_G | VMX_AR_TYPE_WRITABLE | VMX_AR_TYPE_ACCESSED;
    vmcs_write(VMCS_GUEST_CR0, vmx_cr_value(cr0, caps->cr0_fixed0, caps->cr0_fixed1));
    vmcs_write(VMCS_CR0_READ_SHADOW, cr0);
    vmcs_write(VMCS_GUEST_CR3, LINUX_LOW_PAGETABLES);
    vmcs_write(VMCS_GUEST_CR4, vmx_cr_value(CR4_PAE, caps->cr4_fixed0, caps->cr4_fixed1));
    vmcs_write(VMCS_CR4_READ_SHADOW, CR4_PAE);
    vmcs_write(VMCS_GUEST_EFER, IA32_EFER_LME | IA32_EFER_LMA);
    vmcs_write(VMCS_ENTRY_CONTROLS, vmcs_read(VMCS_ENTRY_CONTROLS) | VMX_ENTRY_IA32E_MODE_GUEST);
    vmcs_write(VMCS_GUEST_GDTR_BASE, LINUX_LOW_GDT);
    vmcs_write(VMCS_GUEST_GDTR_LIMIT, LINUX_GDT_ENTRIES * sizeof(uint64_t) - 1);

    // The writable type bit means readable for a code segment.
    vcpu_set_segment(VMCS_GUEST_CS_SEL, LINUX_CODE_SELECTOR, 0, UINT32_MAX, flat | VMX_AR_TYPE_CODE | VMX_AR_L);
    vcpu_set_segment(VMCS_GUEST_SS_SEL, LINUX_DATA_SELECTOR, 0, UINT32_MAX, flat | VMX_AR_DB);
    vcpu_set_segment(VMCS_GUEST_DS_SEL, LINUX_DATA_SELECTOR, 0, UINT32_MAX, flat | VMX_AR_DB);
    vcpu_set_segment(VMCS_GUEST_ES_SEL, LINUX_DATA_SELECTOR, 0, UINT32_MAX, flat | VMX_AR_DB);
    vmcs_write(VMCS_GUEST_RIP, layout.entry_phys);
    regs->gpr[GPR_RSI] = LINUX_LOW_PARAMS;
    vmcs_write(VMCS_GUEST_ACTIVITY, VMX_ACTIVITY_ACTIVE);
    vcpu->parked = false;
}

void guest1_start_vcpu(vcpu_t *vcpu, guest_regs_t *regs) {
    vcpu->posted = (posted_t){0};
    vcpu->events = (vcpu_events_t){0};
    vcpu->tsc_adjust = 0;
    vcpu->tsc_offset = 0;
    vcpu_init(vcpu, regs);
    // What a reset changes and an INIT doesn't.
    vmcs_write(VMCS_GUEST_PAT, IA32_PAT_RESET_VALUE);
    vmcs_write(VMCS_GUEST_SYSENTER_CS, 0);
    vmcs_write(VMCS_GUEST_SYSENTER_ESP, 0);
    vmcs_write(VMCS_GUEST_SYSENTER_EIP, 0);
    if (vmm_loads_cet()) {
        vmcs_write(VMCS_GUEST_SSP_TABLE, 0);
    }
    if (vcpu->boot) {
        enter_linux(vcpu, regs);
    }
}

void guest1_stop(const char *why) {
    console_lock();
    puts("[guest1] stopped: ");
    puts(why);
    puts("\n");
    console_unlock();
    running = false;
    if (kstatus_failed(switch_request(0))) {
        puts("[guest1] ERROR: Can't switch to guest 0.\n");
    }
}

uint32_t guest1_port_read(uint16_t port, uint32_t size) {
    if (size == 1 && port - PORT_COM1 < 8u) {
        spin_lock(&uart_lock);
        uint32_t value = uart_read(&uart, port - PORT_COM1);
        spin_unlock(&uart_lock);
        return value;
    }
    if (port == PORT_SLEEP_STATUS) {
        return 0;
    }
    return UINT32_MAX >> (32 - 8 * size);
}

void guest1_port_write(uint16_t port, uint32_t size, uint32_t value) {
    if (size == 1 && port - PORT_COM1 < 8u) {
        spin_lock(&uart_lock);
        uart_write(&uart, port - PORT_COM1, (uint8_t)value);
        spin_unlock(&uart_lock);
    } else if ((port == PORT_RESET && (value & RESET_CPU)) || (port == PORT_KEYBOARD && value == KEYBOARD_RESET)) {
        guest1_stop("it reset itself");
    } else if (port == PORT_SLEEP_CONTROL && (value & ACPI_SLEEP_CONTROL_ENABLE)
               && (value >> ACPI_SLEEP_CONTROL_TYPE_SHIFT & 7) == GUEST1_S5_TYPE) {
        guest1_stop("it turned itself off");
    }
}
