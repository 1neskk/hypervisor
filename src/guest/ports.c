#include "guest/ports.h"
#include "acpi/tables.h"
#include "arch/clock.h"
#include "arch/io.h"
#include "arch/pic.h"
#include "arch/tsc.h"
#include "console.h"
#include "guest/guest1.h"
#include "guest/interrupt.h"
#include "guest/uart.h"
#include "lib/muldiv.h"
#include "lib/spinlock.h"
#include "mem.h"
#include "mm/hhdm.h"
#include "mm/page.h"
#include "mm/pmm.h"
#include "pci/filter.h"
#include "serial.h"
#include "vmx/vmcs.h"

// PCI Local Bus Specification 3.0, "Software Generation of Configuration
// Transactions". The address register takes only dword accesses.
#define PORT_PCI_ADDRESS    0xCF8u
#define PORT_PCI_DATA       0xCFCu
#define PCI_ADDRESS_ENABLE  (1u << 31)

#define IO_BITMAP_PAGES 2u // ports 0 to 0x7FFF, then the rest

// Guest 0's PM timer, which runs on its TSC. So it stands still with the guest.
static struct {
    uint16_t port;
    uint32_t start;
    uint64_t start_tsc;
    uint32_t mask;
} pm_timer;

// Not to serial, which guest 0 has already sent the line to.
static void log_com1_line(const char *text) {
    console_lock();
    hvlog_write("[guest0] ");
    hvlog_write(text);
    hvlog_write("\n");
    console_unlock();
}

static spinlock_t  com1_lock;
static uart_line_t com1_line = {.emit = log_com1_line};

static void trap_ports(const guest_t *guest, uint32_t first, uint32_t count) {
    uint8_t *bitmap = phys_to_virt(guest->io_bitmap_phys);
    for (uint32_t port = first; port < first + count; port++) {
        bitmap[port / 8] |= 1u << (port % 8);
    }
}

kstatus_t ports_trap_all(guest_t *guest) {
    kstatus_t status = pmm_alloc(IO_BITMAP_PAGES, PAGE_SIZE, &guest->io_bitmap_phys);
    if (kstatus_succeeded(status)) {
        memset(phys_to_virt(guest->io_bitmap_phys), 0xFF, IO_BITMAP_PAGES * PAGE_SIZE);
    }
    return status;
}

kstatus_t ports_init(guest_t *guest0, const fadt_info_t *fadt) {
    kstatus_t status = pmm_alloc(IO_BITMAP_PAGES, PAGE_SIZE, &guest0->io_bitmap_phys);
    if (kstatus_failed(status)) {
        puts("[ports] ERROR: No memory for the I/O bitmaps.\n");
        return status;
    }
    // 0xCF9, the reset register, sits in between and is guest 0's.
    trap_ports(guest0, PORT_PCI_ADDRESS, 1);
    trap_ports(guest0, PORT_PCI_DATA, 4);
    trap_ports(guest0, COM1 + UART_THR, 1);
    trap_ports(guest0, PIC_MASTER_COMMAND, 1);
    trap_ports(guest0, PIC_SLAVE_COMMAND, 1);
    if (fadt->pm_tmr.address && fadt->pm_tmr.space_id == ACPI_GAS_SPACE_SYSTEM_IO) {
        pm_timer.port = (uint16_t)fadt->pm_tmr.address;
        pm_timer.mask = fadt->flags & FADT_FLAG_TMR_VAL_EXT ? UINT32_MAX : 0xFFFFFF;
        pm_timer.start = inl(pm_timer.port);
        pm_timer.start_tsc = rdtsc();
        trap_ports(guest0, pm_timer.port, 4);
    }
    return KSTATUS_SUCCESS;
}

static uint32_t read_pm_timer(const guest_t *guest) {
    uint64_t ticks = rdtsc() + guest->tsc_offset - pm_timer.start_tsc;
    return (pm_timer.start + (uint32_t)mul_div(ticks, PM_TIMER_HZ, clock_rates()->tsc_hz)) & pm_timer.mask;
}

// Where the config access through the data port goes, as pci_guest_read() takes it.
static bool pci_target(const guest_t *guest, uint16_t port, uint32_t size, uint64_t *at_out) {
    uint32_t address = __atomic_load_n(&guest->pci_address, __ATOMIC_RELAXED);
    uint32_t byte = port - PORT_PCI_DATA;
    *at_out = (uint64_t)(address >> 8 & 0xFFFF) << 12 | (address & 0xFC) | byte;
    return (address & PCI_ADDRESS_ENABLE) && byte + size <= 4;
}

static bool touches(uint16_t port, uint32_t size, uint32_t reg) {
    return port <= reg && reg < port + size;
}

static uint32_t port_in(uint16_t port, uint32_t size) {
    return size == 1 ? inb(port) : size == 2 ? inw(port) : inl(port);
}

static void port_out(uint16_t port, uint32_t size, uint32_t value) {
    if (size == 1) {
        outb(port, (uint8_t)value);
    } else if (size == 2) {
        outw(port, (uint16_t)value);
    } else {
        outl(port, value);
    }
}

// The port stays guest 0's. The target has no connector for it, so what a guest 0 that
// hangs or panics last sent would reach nobody without the copy.
static void write_com1(uint16_t port, uint32_t size, uint32_t value) {
    if (size == 1 && !(inb(COM1 + UART_LCR) & UART_LCR_DLAB)) {
        spin_lock(&com1_lock);
        uart_line_add(&com1_line, (uint8_t)value);
        spin_unlock(&com1_lock);
    }
    port_out(port, size, value);
}

static bool touches_pic(uint16_t port, uint32_t size) {
    return touches(port, size, PIC_MASTER_COMMAND) || touches(port, size, PIC_SLAVE_COMMAND);
}

// The 8259s stay guest 0's too. The VMM only has to know when they start over.
static void write_pic(vcpu_t *vcpu, uint16_t port, uint32_t size, uint32_t value) {
    if ((port == PIC_MASTER_COMMAND || port == PIC_SLAVE_COMMAND) && (value & PIC_ICW1)) {
        interrupt_hold_pic(vcpu, port);
    }
    port_out(port, size, value);
}

static uint32_t port_read(guest_t *guest, uint16_t port, uint32_t size) {
    uint32_t mask = UINT32_MAX >> (32 - 8 * size);
    uint64_t at;
    if (port >= PORT_PCI_DATA && port < PORT_PCI_DATA + 4) {
        return pci_target(guest, port, size, &at) ? (uint32_t)pci_guest_read(guest, at, size) : mask;
    }
    if (port == PORT_PCI_ADDRESS && size == 4) {
        return __atomic_load_n(&guest->pci_address, __ATOMIC_RELAXED);
    }
    if (guest->id == GUEST_1) {
        return guest1_port_read(port, size);
    }
    if (touches(port, size, COM1) || touches_pic(port, size)) {
        return port_in(port, size);
    }
    if (pm_timer.port && (uint32_t)(port - pm_timer.port) < 4) {
        return read_pm_timer(guest) >> (8 * (port - pm_timer.port)) & mask;
    }
    return mask;
}

static void port_write(vcpu_t *vcpu, uint16_t port, uint32_t size, uint32_t value) {
    guest_t *guest = vcpu->guest;
    uint64_t at;
    if (port >= PORT_PCI_DATA && port < PORT_PCI_DATA + 4) {
        if (pci_target(guest, port, size, &at)) {
            pci_guest_write(guest, at, size, value);
        }
    } else if (port == PORT_PCI_ADDRESS && size == 4) {
        __atomic_store_n(&guest->pci_address, value, __ATOMIC_RELAXED);
    } else if (guest->id == GUEST_1) {
        guest1_port_write(port, size, value);
    } else if (touches(port, size, COM1)) {
        write_com1(port, size, value);
    } else if (touches_pic(port, size)) {
        write_pic(vcpu, port, size, value);
    }
}

bool ports_exit(vcpu_t *vcpu, guest_regs_t *regs, uint64_t qualification) {
    if (qualification & VMX_IO_QUAL_STRING) {
        return false;
    }
    uint16_t port = (uint16_t)(qualification >> VMX_IO_QUAL_PORT_SHIFT);
    uint32_t size = (uint32_t)(qualification & VMX_IO_QUAL_SIZE_MASK) + 1;
    uint64_t rax = regs->gpr[GPR_RAX];
    uint64_t mask = UINT64_MAX >> (64 - 8 * size);
    if (!(qualification & VMX_IO_QUAL_IN)) {
        port_write(vcpu, port, size, (uint32_t)(rax & mask));
        return true;
    }
    uint32_t value = port_read(vcpu->guest, port, size);
    // IN to EAX clears the upper half of RAX. The narrower ones leave the rest alone.
    regs->gpr[GPR_RAX] = size == 4 ? value : (rax & ~mask) | value;
    return true;
}
