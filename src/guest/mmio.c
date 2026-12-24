#include "guest/mmio.h"
#include "arch/cr.h"
#include "arch/msr.h"
#include "mem.h"
#include "mm/hhdm.h"
#include "mm/pagetable.h"
#include "vmx/ept.h"
#include "vmx/insn.h"
#include "vmx/instr.h"
#include "vmx/vmcs.h"

kstatus_t mmio_add(guest_t *guest, const mmio_region_t *region) {
    if (guest->region_count == GUEST_REGIONS_MAX) {
        return KSTATUS_OUT_OF_MEMORY;
    }
    guest->regions[guest->region_count++] = region;
    return KSTATUS_SUCCESS;
}

const mmio_region_t *mmio_find(const guest_t *guest, uint64_t phys) {
    for (uint32_t i = 0; i < guest->region_count; i++) {
        const mmio_region_t *region = guest->regions[i];
        if (phys - region->base < region->size) {
            return region;
        }
    }
    return nullptr;
}

// A pt_virt_fn, so the VMM can walk the running guest's own page tables.
static void *guest_page(uint64_t page_phys) {
    return guest_page_virt(this_vcpu()->guest, page_phys);
}

// Where the VMM reads or writes [linear, linear + *size) of the guest's RAM, with
// *size cut at the end of the page. nullptr outside 64-bit mode, which ignores the
// CS base. SDM Vol. 3A, "Segmentation in IA-32e Mode"
static void *guest_linear(uint64_t linear, size_t *size) {
    if (!(vmcs_read(VMCS_GUEST_EFER) & IA32_EFER_LMA) || !(vmcs_read(VMCS_GUEST_CS_AR) & VMX_AR_L)
        || (vmcs_read(VMCS_GUEST_CR4) & CR4_LA57)) {
        return nullptr;
    }
    uint64_t root_phys = vmcs_read(VMCS_GUEST_CR3) & PTE_ADDR_MASK;
    const pagetable_t tables = {
        .root_phys = root_phys,
        .root = guest_page(root_phys),
        .format = &pt_format_paging,
        .to_virt = guest_page,
    };
    uint64_t phys, page_size;
    if (kstatus_failed(pagetable_translate(&tables, linear, &phys, &page_size))
        || !ept_is_ram(&this_vcpu()->guest->ept, phys)) {
        return nullptr;
    }
    uint8_t *page = guest_page(phys & ~PAGE_MASK);
    size_t offset = phys & PAGE_MASK;
    *size = *size < PAGE_SIZE - offset ? *size : PAGE_SIZE - offset;
    return page ? page + offset : nullptr;
}

size_t mmio_read_guest(uint64_t linear, void *to, size_t size) {
    size_t count = 0;
    while (count < size) {
        size_t piece = size - count;
        const void *from = guest_linear(linear + count, &piece);
        if (!from) {
            break;
        }
        memcpy((uint8_t *)to + count, from, piece);
        count += piece;
    }
    return count;
}

size_t mmio_fetch_instruction(uint8_t *bytes, size_t size) {
    return mmio_read_guest(vmcs_read(VMCS_GUEST_RIP), bytes, size);
}

// Moves one element. A REP exits again for each of the others.
// SDM Vol. 2B, "REP/REPE/REPZ/REPNE/REPNZ—Repeat String Operation Prefix"
static kstatus_t move_string(vcpu_t *vcpu, guest_regs_t *regs, const insn_t *insn, const mmio_region_t *region,
                             uint64_t phys, bool write) {
    size_t size = insn->size;
    void *memory = guest_linear(regs->gpr[write ? GPR_RSI : GPR_RDI], &size);
    if (!memory || size != insn->size) {
        return KSTATUS_NOT_SUPPORTED;
    }
    uint64_t value = 0;
    if (write) {
        memcpy(&value, memory, size);
        region->write(vcpu, phys, insn->size, value);
    } else {
        value = region->read(vcpu, phys, insn->size);
        memcpy(memory, &value, size);
    }

    uint64_t step = (vmcs_read(VMCS_GUEST_RFLAGS) & RFLAGS_DF) ? -(uint64_t)size : size;
    regs->gpr[GPR_RSI] += step;
    regs->gpr[GPR_RDI] += step;
    if (!insn->rep || --regs->gpr[GPR_RCX] == 0) {
        skip_bytes(insn->length);
    }
    return KSTATUS_SUCCESS;
}

static void compute(vcpu_t *vcpu, guest_regs_t *regs, const insn_t *insn, const mmio_region_t *region, uint64_t phys) {
    uint64_t gpr = guest_gpr(regs, insn->gpr);
    uint64_t operand = insn_store_value(insn, gpr);
    uint64_t memory = region->read(vcpu, phys, insn->size);
    uint64_t rflags = vmcs_read(VMCS_GUEST_RFLAGS);
    bool to_gpr = insn->kind == INSN_ALU_GPR;
    uint64_t result = insn_alu(insn, to_gpr ? operand : memory, to_gpr ? memory : operand, &rflags);
    if (insn_writes_memory(insn)) {
        region->write(vcpu, phys, insn->size, result);
    } else if (to_gpr && insn->alu != ALU_CMP) {
        set_guest_gpr(regs, insn->gpr, insn_load_result(insn, gpr, result));
    }
    vmcs_write(VMCS_GUEST_RFLAGS, rflags);
}

kstatus_t mmio_emulate(vcpu_t *vcpu, guest_regs_t *regs, const mmio_region_t *region, uint64_t phys, bool write) {
    uint8_t bytes[X86_MAX_INSTRUCTION_LENGTH];
    insn_t insn;
    kstatus_t status = insn_decode(bytes, mmio_fetch_instruction(bytes, sizeof bytes), &insn);
    if (kstatus_failed(status)) {
        return status;
    }
    if (insn.kind == INSN_MOVS) {
        return move_string(vcpu, regs, &insn, region, phys, write);
    }
    // Otherwise the instruction accesses something else, such as a page table there.
    if (write != insn_writes_memory(&insn)) {
        return KSTATUS_NOT_SUPPORTED;
    }
    uint64_t gpr = guest_gpr(regs, insn.gpr);
    switch (insn.kind) {
    case INSN_LOAD:
        set_guest_gpr(regs, insn.gpr, insn_load_result(&insn, gpr, region->read(vcpu, phys, insn.size)));
        break;
    case INSN_STORE:
    case INSN_STORE_IMM:
        region->write(vcpu, phys, insn.size, insn_store_value(&insn, gpr));
        break;
    default:
        compute(vcpu, regs, &insn, region, phys);
        break;
    }
    skip_bytes(insn.length);
    return KSTATUS_SUCCESS;
}
