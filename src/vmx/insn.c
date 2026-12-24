#include "vmx/insn.h"
#include <stdbool.h>
#include "mem.h"
#include "vmx/exit.h"
#include "vmx/vmcs.h"

// SDM Vol. 2B, "MOV—Move"
enum {
    OPCODE_MOV_STORE      = 0x89,
    OPCODE_MOV_LOAD       = 0x8B,
    OPCODE_MOV_LOAD_EAX   = 0xA1, // from the 8-byte address that follows
    OPCODE_MOV_STORE_EAX  = 0xA3,
    OPCODE_MOV_STORE_IMM  = 0xC7, // only with 0 in ModRM.reg
};

// SDM Vol. 2A, "REX Prefixes"
#define REX_FIXED_MASK 0xF0u
#define REX_FIXED      0x40u
#define REX_W          0x08u // 64-bit operand
#define REX_R          0x04u // bit 3 of the register in ModRM.reg

// SDM Vol. 2A, "ModR/M and SIB Bytes"
#define MODRM_MOD_SHIFT 6
#define MODRM_REG_SHIFT 3
#define MODRM_REG_MASK  7u
#define MODRM_RM_MASK   7u
#define SIB_BASE_MASK   7u
#define MOD_NO_DISP     0u
#define MOD_DISP8       1u
#define MOD_DISP32      2u
#define MOD_REGISTER    3u // the operand is a register, not memory
#define RM_SIB          4u // a SIB byte follows
#define BASE_DISP32     5u // with MOD_NO_DISP, in rm or the SIB base: a disp32 and no base register

#define DISP8_SIZE   1u
#define DISP32_SIZE  4u
#define IMM32_SIZE   4u
#define MOFFS64_SIZE 8u
#define REX_R_TO_GPR 1 // REX_R shifted left by this is a GPR's bit 3

// ES, CS, SS, DS, FS and GS overrides, which change the address only.
// SDM Vol. 2A, "Instruction Prefixes"
static bool segment_prefix(uint8_t byte) {
    return byte == 0x26 || byte == 0x2E || byte == 0x36 || byte == 0x3E || byte == 0x64 || byte == 0x65;
}

kstatus_t insn_decode_mov32(const uint8_t *bytes, size_t count, mov32_t *out) {
    size_t at = 0;
    if (count > X86_MAX_INSTRUCTION_LENGTH) {
        count = X86_MAX_INSTRUCTION_LENGTH;
    }

    while (at < count && segment_prefix(bytes[at])) {
        at++;
    }
    uint8_t rex = 0;
    if (at < count && (bytes[at] & REX_FIXED_MASK) == REX_FIXED) {
        rex = bytes[at++];
    }
    if (at == count || (rex & REX_W)) {
        return KSTATUS_NOT_SUPPORTED;
    }

    uint8_t opcode = bytes[at++];
    mov32_t mov = {.gpr = GPR_RAX};
    switch (opcode) {
    case OPCODE_MOV_LOAD:
    case OPCODE_MOV_LOAD_EAX:
        mov.kind = MOV32_LOAD;
        break;
    case OPCODE_MOV_STORE:
    case OPCODE_MOV_STORE_EAX:
        mov.kind = MOV32_STORE;
        break;
    case OPCODE_MOV_STORE_IMM:
        mov.kind = MOV32_STORE_IMM;
        break;
    default:
        return KSTATUS_NOT_SUPPORTED;
    }

    if (opcode == OPCODE_MOV_LOAD_EAX || opcode == OPCODE_MOV_STORE_EAX) {
        at += MOFFS64_SIZE;
    } else {
        if (at == count) {
            return KSTATUS_NOT_SUPPORTED;
        }
        uint8_t modrm = bytes[at++];
        uint32_t mod = modrm >> MODRM_MOD_SHIFT;
        uint32_t reg = (modrm >> MODRM_REG_SHIFT) & MODRM_REG_MASK;
        uint32_t base = modrm & MODRM_RM_MASK;
        if (mod == MOD_REGISTER || (mov.kind == MOV32_STORE_IMM && reg != 0)) {
            return KSTATUS_NOT_SUPPORTED;
        }
        if (base == RM_SIB) {
            if (at == count) {
                return KSTATUS_NOT_SUPPORTED;
            }
            base = bytes[at++] & SIB_BASE_MASK;
        }
        if (mod == MOD_DISP32 || (mod == MOD_NO_DISP && base == BASE_DISP32)) {
            at += DISP32_SIZE;
        } else if (mod == MOD_DISP8) {
            at += DISP8_SIZE;
        }
        if (mov.kind == MOV32_STORE_IMM) {
            at += IMM32_SIZE;
        } else {
            mov.gpr = reg | (uint32_t)(rex & REX_R) << REX_R_TO_GPR;
        }
    }
    if (at > count) {
        return KSTATUS_NOT_SUPPORTED;
    }

    if (mov.kind == MOV32_STORE_IMM) {
        memcpy(&mov.imm, &bytes[at - IMM32_SIZE], IMM32_SIZE);
    }
    mov.length = (uint32_t)at;
    *out = mov;
    return KSTATUS_SUCCESS;
}
