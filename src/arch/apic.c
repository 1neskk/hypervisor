#include "arch/apic.h"
#include "arch/msr.h"
#include "mm/hhdm.h"

bool apic_in_x2apic_mode(void) {
    return rdmsr(IA32_APIC_BASE) & IA32_APIC_BASE_EXTD;
}

// A WRMSR to an x2APIC register may complete before earlier stores are visible
// to other processors, unlike other WRMSRs. SDM Vol. 3A, "MSR Access in x2APIC
// Mode".
static void order_stores_before_icr(void) {
    __asm__ volatile("mfence; lfence" : : : "memory");
}

bool apic_write_guest_icr(uint64_t icr) {
    order_stores_before_icr();
    return wrmsr_checked(IA32_X2APIC_ICR, icr);
}

kstatus_t apic_send_ipi(uint32_t apic_id, uint32_t command) {
    uint32_t low = command | ICR_LEVEL_ASSERT;
    uint64_t base = rdmsr(IA32_APIC_BASE);
    if (base & IA32_APIC_BASE_EXTD) {
        order_stores_before_icr();
        wrmsr(IA32_X2APIC_ICR, ((uint64_t)apic_id << ICR_X2APIC_DEST_SHIFT) | low);
        return KSTATUS_SUCCESS;
    }

    // The MTRRs make this page uncacheable, which wins over the HHDM's
    // write-back mapping.
    uint64_t apic_phys = base & IA32_APIC_BASE_ADDR_MASK;
    if (apic_id > UINT8_MAX || !hhdm_covers(apic_phys, XAPIC_SIZE)) {
        return KSTATUS_NOT_SUPPORTED;
    }
    volatile uint32_t *icr_low = phys_to_virt(apic_phys + XAPIC_ICR_LOW);
    volatile uint32_t *icr_high = phys_to_virt(apic_phys + XAPIC_ICR_HIGH);
    while (*icr_low & ICR_XAPIC_SEND_PENDING) {
        __builtin_ia32_pause();
    }
    *icr_high = apic_id << ICR_XAPIC_DEST_SHIFT;
    *icr_low = low;
    return KSTATUS_SUCCESS;
}
