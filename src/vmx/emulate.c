#include "vmx/emulate.h"
#include "arch/cr.h"
#include "arch/msr.h"
#include "vmx/vmcs.h"

// Hides VMX and SMX, whose instructions raise #UD under this VMM, and x2APIC mode,
// which the virtual APIC doesn't have. OSXSAVE and OSPKE follow the guest's CR4.
// SDM Vol. 2A, "CPUID—CPU Identification"
cpuid_regs_t guest_cpuid(uint32_t leaf, uint32_t subleaf, uint64_t guest_cr4, cpuid_regs_t cpu) {
    if (leaf == CPUID_LEAF_FEATURES) {
        cpu.ecx &= ~(CPUID_FEATURES_ECX_VMX | CPUID_FEATURES_ECX_SMX | CPUID_FEATURES_ECX_X2APIC
                     | CPUID_FEATURES_ECX_OSXSAVE);
        if (guest_cr4 & CR4_OSXSAVE) {
            cpu.ecx |= CPUID_FEATURES_ECX_OSXSAVE;
        }
    } else if (leaf == CPUID_LEAF_STRUCTURED_EXT && subleaf == 0) {
        cpu.ecx &= ~CPUID_STRUCTURED_EXT_ECX_OSPKE;
        if (guest_cr4 & CR4_PKE) {
            cpu.ecx |= CPUID_STRUCTURED_EXT_ECX_OSPKE;
        }
    }
    return cpu;
}

// Real mode pushes no error codes, and VM entry fails if asked for one there.
// SDM Vol. 3C, "VM-Entry Control Fields"
uint32_t hw_exception_info(uint8_t vector, bool has_error, uint64_t guest_cr0) {
    uint32_t info = vector | (VMX_INTR_TYPE_HW_EXCEPTION << VMX_INTR_INFO_TYPE_SHIFT) | VMX_INTR_INFO_VALID;
    if (has_error && (guest_cr0 & CR0_PE)) {
        info |= VMX_INTR_INFO_ERROR_CODE;
    }
    return info;
}

// Makes the #GP checks of MOV to CR0, and enters or leaves IA-32e mode when PG
// changes. SDM Vol. 2B, "MOV—Move to/from Control Registers", Vol. 3A,
// "Initializing IA-32e Mode", "Switching Out of IA-32e Mode Operation"
cr0_write_t guest_write_cr0(const guest_mode_t *guest, uint64_t operand, guest_cr0_t *out) {
    // Outside 64-bit mode the operand is 32 bits wide. The register's upper half
    // is left over from 64-bit code. SDM Vol. 3A, "Control Registers"
    bool code_64 = (guest->efer & IA32_EFER_LMA) && (guest->cs_ar & VMX_AR_L);
    uint64_t value = code_64 ? operand : (uint32_t)operand;

    if ((value >> 32) != 0 || ((value & CR0_PG) && !(value & CR0_PE))
        || ((value & CR0_NW) && !(value & CR0_CD))) {
        return CR0_WRITE_GP;
    }

    uint64_t efer = guest->efer;
    bool paging_on = (value & CR0_PG) && !(guest->cr0 & CR0_PG);
    bool paging_off = !(value & CR0_PG) && (guest->cr0 & CR0_PG);
    // PCIDs need IA-32e mode, and CET needs write protection. VM entry fails on
    // either combination too. SDM Vol. 3A, "Process-Context Identifiers (PCIDs)",
    // "Control Registers"
    if ((paging_off && (guest->cr4 & CR4_PCIDE)) || (!(value & CR0_WP) && (guest->cr4 & CR4_CET))) {
        return CR0_WRITE_GP;
    }
    if (paging_on && (efer & IA32_EFER_LME)) {
        if (!(guest->cr4 & CR4_PAE)) {
            return CR0_WRITE_GP;
        }
        efer |= IA32_EFER_LMA;
    } else if (paging_off && (efer & IA32_EFER_LMA)) {
        if (code_64) {
            return CR0_WRITE_GP; // leaving IA-32e mode from 64-bit code
        }
        efer &= ~IA32_EFER_LMA;
    }

    // The CPU would load the PDPTEs of 32-bit PAE paging into the VMCS here. Not
    // emulated, because 64-bit guests never use that mode.
    // SDM Vol. 3C, "Loading Page-Directory-Pointer-Table Entries"
    uint64_t changed = value ^ guest->cr0;
    bool pae_paging = (value & CR0_PG) && (guest->cr4 & CR4_PAE) && !(efer & IA32_EFER_LMA);
    if (pae_paging && (changed & (CR0_PG | CR0_CD | CR0_NW))) {
        return CR0_WRITE_PAE_PAGING;
    }

    // Changing PG or WP flushes the TLB.
    // SDM Vol. 3A, "Invalidation of TLBs and Paging-Structure Caches"
    *out = (guest_cr0_t){
        .cr0 = value,
        .efer = efer,
        .flush_tlb = (changed & (CR0_PG | CR0_WP)) != 0,
    };
    return CR0_WRITE_DONE;
}
