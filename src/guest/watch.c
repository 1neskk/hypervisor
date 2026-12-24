#include "guest/watch.h"
#include "arch/apic.h"
#include "arch/clock.h"
#include "arch/msr.h"
#include "arch/tsc.h"
#include "console.h"
#include "guest/interrupt.h"
#include "guest/mmio.h"
#include "guest/vcpu.h"
#include "serial.h"
#include "vmx/insn.h"
#include "vmx/instr.h"
#include "vmx/vmcs.h"

// The first reports cover five minutes. After that a boot menu may just be open, and
// it must not fill the log ring.
#define REPORT_SECONDS      5
#define REPORT_SECONDS_LATE 60
#define REPORTS_EARLY       60

// The boot CPU's preemption timer makes it exit several times a second.
#define CHECK_SECONDS   10
#define NMI_WAIT_MS     10

#define CODE_SIZE   16  // bytes printed on each side of RIP
#define STACK_WORDS 256 // searched for return addresses
#define CALLERS_MAX 10

// Only the boot CPU touches it, except that others read what needs __atomic.
static struct {
    uint64_t start, last; // TSC
    uint32_t reports;
    uint32_t exits[VMX_EXIT_REASON_COUNT]; // since the last report
    uint64_t smis; // at the last report
    uint64_t total; // exits since launch. Use __atomic
    uint32_t reason; // of the last exit. Use __atomic
} watch;

// Only the processor that checks on the boot CPU touches it.
static struct {
    uint64_t next; // TSC
    uint64_t total; // at the last check
} check;

static bool ended; // use __atomic

// Always 0 on a CPU that doesn't count them.
static uint64_t smi_count(void) {
    uint64_t count = 0;
    return rdmsr_checked(MSR_SMI_COUNT, &count) ? count : 0;
}

void watch_count_exit(uint32_t reason) {
    if (reason < VMX_EXIT_REASON_COUNT) {
        watch.exits[reason]++;
    }
    __atomic_store_n(&watch.reason, reason, __ATOMIC_RELAXED);
    __atomic_store_n(&watch.total, watch.total + 1, __ATOMIC_RELEASE);
}

void watch_end(void) {
    __atomic_store_n(&ended, true, __ATOMIC_RELAXED);
}

static void put_code(uint64_t linear) {
    uint8_t bytes[CODE_SIZE];
    size_t count = mmio_read_guest(linear, bytes, sizeof bytes);
    for (size_t i = 0; i < count; i++) {
        putc(' ');
        puthex_byte(bytes[i]);
    }
}

// A guess, because the stack also holds what is left of calls that returned.
static void put_callers(uint64_t rsp) {
    uint32_t found = 0;
    for (uint32_t i = 0; i < STACK_WORDS && found < CALLERS_MAX; i++) {
        uint64_t word;
        uint8_t before[INSN_CALL_SIZE_MAX];
        if (mmio_read_guest(rsp + i * sizeof word, &word, sizeof word) != sizeof word) {
            return;
        }
        if (mmio_read_guest(word - sizeof before, before, sizeof before) == sizeof before && insn_ends_call(before)) {
            putc(' ');
            puthex(word);
            found++;
        }
    }
}

static void put_exits(void) {
    uint64_t total = 0;
    uint32_t top = 0;
    for (uint32_t reason = 0; reason < VMX_EXIT_REASON_COUNT; reason++) {
        total += watch.exits[reason];
        top = watch.exits[reason] > watch.exits[top] ? reason : top;
    }
    putdec(total);
    puts(" exits since the last report, ");
    putdec(watch.exits[top]);
    puts(" of them for reason ");
    putdec(top);
    for (uint32_t reason = 0; reason < VMX_EXIT_REASON_COUNT; reason++) {
        watch.exits[reason] = 0;
    }
    uint64_t smis = smi_count();
    puts(", and ");
    putdec(smis - watch.smis);
    puts(" SMIs");
    watch.smis = smis;
}

// Guest 0 waits seconds for each one that doesn't.
static void put_unstarted(void) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < percpu_count(); i++) {
        const vcpu_t *vcpu = percpu_get(i)->vcpus[GUEST_0];
        count += vcpu && events_pending(&vcpu->events);
    }
    if (count) {
        puts("[watch]   processors that have not taken an INIT, SIPI or NMI from guest 0: ");
        putdec(count);
        puts("\n");
    }
}

void watch_report(void) {
    if (__atomic_load_n(&ended, __ATOMIC_RELAXED) || this_vcpu()->guest->id != GUEST_0) {
        return;
    }
    uint64_t now = rdtsc(), hz = clock_rates()->tsc_hz;
    if (!watch.start) {
        watch.start = watch.last = now;
        watch.smis = smi_count();
    }
    if (now - watch.last < (watch.reports < REPORTS_EARLY ? REPORT_SECONDS : REPORT_SECONDS_LATE) * hz) {
        return;
    }
    watch.last = now;
    watch.reports++;

    uint64_t rip = vmcs_read(VMCS_GUEST_RIP), rsp = vmcs_read(VMCS_GUEST_RSP);
    uint64_t vectors = vmcs_read(VMCS_GUEST_INTR_STATUS);
    console_lock();
    puts("[watch] ");
    putdec((now - watch.start) / hz);
    puts(" s, and guest 0 still runs on one processor. RIP ");
    puthex(rip);
    puts(", RSP ");
    puthex(rsp);
    puts(", CR0 ");
    puthex(vmcs_read(VMCS_GUEST_CR0));
    puts(", CR3 ");
    puthex(vmcs_read(VMCS_GUEST_CR3));
    puts(", RFLAGS ");
    puthex(vmcs_read(VMCS_GUEST_RFLAGS));
    puts("\n[watch]   ");
    put_exits();
    puts(". Interrupt vector in service ");
    puthex_byte((uint8_t)(vectors >> 8));
    puts(", requested ");
    puthex_byte((uint8_t)vectors);
    puts("\n");
    put_unstarted();
    puts("[watch]   code before RIP:");
    put_code(rip - CODE_SIZE);
    puts(", at RIP:");
    put_code(rip);
    puts("\n[watch]   called from");
    put_callers(rsp);
    puts("\n");
    console_unlock();
}

static percpu_t *boot_cpu(void) {
    uint32_t i = 0;
    while (!percpu_get(i)->boot_cpu) {
        i++;
    }
    return percpu_get(i);
}

// The processor after the boot CPU, if there is one.
static bool is_checker(void) {
    const percpu_t *boot = boot_cpu();
    return this_cpu() != boot && this_cpu()->index == (boot->index + 1) % percpu_count();
}

// Where another processor is in the VMM, or 0 if it takes no NMI.
static uint64_t ask_rip(percpu_t *cpu) {
    __atomic_store_n(&cpu->nmi_rip, NMI_ASKS_RIP, __ATOMIC_RELEASE);
    apic_send_ipi(cpu->apic_id, APIC_DELIVERY_NMI << ICR_DELIVERY_SHIFT);
    uint64_t rip, start = rdtsc(), wait = clock_rates()->tsc_hz / 1000 * NMI_WAIT_MS;
    while ((rip = __atomic_load_n(&cpu->nmi_rip, __ATOMIC_ACQUIRE)) == NMI_ASKS_RIP) {
        if (rdtsc() - start > wait) {
            return 0;
        }
        __builtin_ia32_pause();
    }
    return rip;
}

void watch_check(void) {
    uint64_t now = rdtsc();
    if (__atomic_load_n(&ended, __ATOMIC_RELAXED) || !is_checker() || now < check.next) {
        return;
    }
    check.next = now + CHECK_SECONDS * clock_rates()->tsc_hz;
    uint64_t total = __atomic_load_n(&watch.total, __ATOMIC_ACQUIRE);
    bool stuck = total == check.total;
    check.total = total;
    if (!stuck) {
        return;
    }

    percpu_t *boot = boot_cpu();
    bool in_guest = __atomic_load_n(&boot->in_guest, __ATOMIC_ACQUIRE);
    uint64_t rip = in_guest ? 0 : ask_rip(boot);
    console_lock();
    puts("[watch] The boot processor has not come back to the VMM for ");
    putdec(CHECK_SECONDS);
    puts(" s. Its last exit was for reason ");
    putdec(__atomic_load_n(&watch.reason, __ATOMIC_RELAXED));
    if (in_guest) {
        puts(", and it is in guest 0 or in SMM.\n");
    } else if (rip) {
        puts(", and it is still in the VMM, at ");
        puthex(rip);
        puts(".\n");
    } else {
        puts(", and it is in the VMM but takes no NMI.\n");
    }
    console_unlock();
    interrupt_kick(boot); // in case it only sleeps, too deeply for its timer
}

uint64_t watch_deadline(uint64_t vcpu_deadline) {
    if (__atomic_load_n(&ended, __ATOMIC_RELAXED) || !is_checker()) {
        return vcpu_deadline;
    }
    if (!check.next) {
        check.next = rdtsc() + CHECK_SECONDS * clock_rates()->tsc_hz;
    }
    return vcpu_deadline && vcpu_deadline < check.next ? vcpu_deadline : check.next;
}
