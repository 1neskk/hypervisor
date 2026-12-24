#include "vmx/insn.h"
#include "arch/cr.h"
#include "mem.h"
#include "vmx/exit.h"
#include "vmx/vmcs.h"

// SDM Vol. 2B, "MOV—Move", "MOVS/MOVSB/MOVSW/MOVSD/MOVSQ", "MOVSX/MOVSXD" and
// "MOVZX". Vol. 2D, "One-Byte Opcode Map", for the arithmetic. Each of the pairs is a
// byte form and, one above it, a wider form.
enum {
    OPCODE_ALU_END     = 0x40, // below it, bits 5:3 are an insn_alu_t
    OPCODE_MOVSXD      = 0x63,
    OPCODE_ALU_IMM     = 0x80, // ModRM.reg is an insn_alu_t
    OPCODE_ALU_IMM8    = 0x83, // the wider form with a sign-extended byte
    OPCODE_TEST        = 0x84,
    OPCODE_STORE       = 0x88,
    OPCODE_LOAD        = 0x8A,
    OPCODE_LOAD_MOFFS  = 0xA0, // AL or eAX from the 8-byte address that follows
    OPCODE_STORE_MOFFS = 0xA2,
    OPCODE_MOVS        = 0xA4,
    OPCODE_STORE_IMM   = 0xC6, // only with 0 in ModRM.reg
    OPCODE_TEST_IMM    = 0xF6, // only with 0 in ModRM.reg
    OPCODE_CALL        = 0xE8, // with a rel32
    OPCODE_GROUP5      = 0xFF, // a CALL with 2 in ModRM.reg
    OPCODE_TWO_BYTE    = 0x0F,
    OPCODE2_MOVZX      = 0xB6, // from a byte, and one above it from a word
    OPCODE2_MOVSX      = 0xBE,
};
#define OPCODE_WIDE 1u // set in the wider form of a pair
#define OPCODE_ALU_FORM_MASK 7u // of the opcodes below OPCODE_ALU_END. 0 to 3 have a ModRM
#define OPCODE_ALU_GPR       2u // the register is the destination
#define GROUP5_CALL          2u

// SDM Vol. 2A, "Instruction Prefixes" and "REX Prefixes"
#define PREFIX_OPERAND_SIZE 0x66u
#define PREFIX_REP          0xF3u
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
#define IMM_SIZE_MAX 4u // a 64-bit store sign-extends it
#define MOFFS64_SIZE 8u
#define REX_R_TO_GPR 1  // REX_R shifted left by this is a GPR's bit 3
#define FIRST_HIGH_BYTE 4u // without REX, byte registers 4 to 7 are AH, CH, DH and BH

typedef struct {
    const uint8_t *bytes;
    size_t         count;
    size_t         at;
} cursor_t;

static bool next(cursor_t *cursor, uint8_t *byte) {
    if (cursor->at >= cursor->count) {
        return false;
    }
    *byte = cursor->bytes[cursor->at++];
    return true;
}

// ES, CS, SS, DS, FS and GS overrides, which change the address only.
static bool segment_prefix(uint8_t byte) {
    return byte == 0x26 || byte == 0x2E || byte == 0x36 || byte == 0x3E || byte == 0x64 || byte == 0x65;
}

static uint64_t size_mask(uint32_t size) {
    return size >= sizeof(uint64_t) ? UINT64_MAX : (1ull << (size * 8)) - 1;
}

static uint64_t sign_extend(uint64_t value, uint32_t size) {
    uint64_t sign = 1ull << (size * 8 - 1);
    return ((value & size_mask(size)) ^ sign) - sign;
}

// Skips the memory operand after ModRM. False if it is a register, or cut short.
static bool skip_memory_operand(cursor_t *cursor, uint8_t modrm) {
    uint32_t mod = modrm >> MODRM_MOD_SHIFT;
    uint32_t base = modrm & MODRM_RM_MASK;
    if (mod == MOD_REGISTER) {
        return false;
    }
    if (base == RM_SIB) {
        uint8_t sib;
        if (!next(cursor, &sib)) {
            return false;
        }
        base = sib & SIB_BASE_MASK;
    }
    if (mod == MOD_DISP32 || (mod == MOD_NO_DISP && base == BASE_DISP32)) {
        cursor->at += DISP32_SIZE;
    } else if (mod == MOD_DISP8) {
        cursor->at += DISP8_SIZE;
    }
    return cursor->at <= cursor->count;
}

static bool has_imm(const insn_t *insn) {
    return insn->kind == INSN_STORE_IMM || insn->kind == INSN_ALU_MEM_IMM;
}

kstatus_t insn_decode(const uint8_t *bytes, size_t count, insn_t *out) {
    cursor_t cursor = {
        .bytes = bytes,
        .count = count < X86_MAX_INSTRUCTION_LENGTH ? count : X86_MAX_INSTRUCTION_LENGTH,
    };
    insn_t insn = {.gpr = GPR_RAX};
    bool word = false, segment = false;
    uint8_t rex = 0, opcode;

    for (;;) {
        if (!next(&cursor, &opcode)) {
            return KSTATUS_NOT_SUPPORTED;
        }
        if (opcode == PREFIX_OPERAND_SIZE) {
            word = true;
        } else if (opcode == PREFIX_REP) {
            insn.rep = true;
        } else if (segment_prefix(opcode)) {
            segment = true;
        } else {
            break;
        }
    }
    if ((opcode & REX_FIXED_MASK) == REX_FIXED) {
        rex = opcode;
        if (!next(&cursor, &opcode)) {
            return KSTATUS_NOT_SUPPORTED;
        }
    }
    uint32_t operand_size = (rex & REX_W) ? 8 : word ? 2 : 4;

    bool two_byte = opcode == OPCODE_TWO_BYTE;
    if (two_byte && !next(&cursor, &opcode)) {
        return KSTATUS_NOT_SUPPORTED;
    }
    uint32_t form = opcode & ~OPCODE_WIDE;
    insn.size = (opcode & OPCODE_WIDE) ? operand_size : 1;
    insn.gpr_size = insn.size;

    bool has_modrm = true;
    if (two_byte && (form == OPCODE2_MOVZX || form == OPCODE2_MOVSX)) {
        insn.kind = INSN_LOAD;
        insn.size = (opcode & OPCODE_WIDE) ? 2 : 1;
        insn.gpr_size = operand_size;
        insn.sign_extend = form == OPCODE2_MOVSX;
    } else if (two_byte) {
        return KSTATUS_NOT_SUPPORTED;
    } else if (opcode == OPCODE_MOVSXD && (rex & REX_W)) {
        insn.kind = INSN_LOAD;
        insn.size = 4;
        insn.gpr_size = 8;
        insn.sign_extend = true;
    } else if (form == OPCODE_LOAD) {
        insn.kind = INSN_LOAD;
    } else if (form == OPCODE_STORE) {
        insn.kind = INSN_STORE;
    } else if (form == OPCODE_STORE_IMM) {
        insn.kind = INSN_STORE_IMM;
    } else if (form == OPCODE_LOAD_MOFFS || form == OPCODE_STORE_MOFFS) {
        insn.kind = form == OPCODE_LOAD_MOFFS ? INSN_LOAD : INSN_STORE;
        has_modrm = false;
        cursor.at += MOFFS64_SIZE;
    } else if (opcode < OPCODE_ALU_END && (opcode & OPCODE_ALU_FORM_MASK) < 4) {
        insn.kind = (opcode & OPCODE_ALU_GPR) ? INSN_ALU_GPR : INSN_ALU_MEM;
        insn.alu = opcode >> 3;
    } else if (form == OPCODE_TEST) {
        insn.kind = INSN_ALU_MEM;
        insn.alu = ALU_TEST;
    } else if (form == OPCODE_ALU_IMM || opcode == OPCODE_ALU_IMM8 || form == OPCODE_TEST_IMM) {
        insn.kind = INSN_ALU_MEM_IMM;
        insn.alu = ALU_TEST;
    } else if (form == OPCODE_MOVS && !segment) {
        insn.kind = INSN_MOVS;
        has_modrm = false;
    } else {
        return KSTATUS_NOT_SUPPORTED;
    }
    if (insn.rep && insn.kind != INSN_MOVS) {
        return KSTATUS_NOT_SUPPORTED;
    }

    if (has_modrm) {
        uint8_t modrm;
        if (!next(&cursor, &modrm) || !skip_memory_operand(&cursor, modrm)) {
            return KSTATUS_NOT_SUPPORTED;
        }
        uint32_t reg = (modrm >> MODRM_REG_SHIFT) & MODRM_REG_MASK;
        if (has_imm(&insn)) {
            uint32_t imm_size = insn.size < IMM_SIZE_MAX ? insn.size : IMM_SIZE_MAX;
            if (form == OPCODE_ALU_IMM || opcode == OPCODE_ALU_IMM8) {
                imm_size = opcode == OPCODE_ALU_IMM8 ? 1 : imm_size;
                insn.alu = reg;
                reg = 0;
            }
            cursor.at += imm_size;
            if (reg != 0 || cursor.at > cursor.count) {
                return KSTATUS_NOT_SUPPORTED;
            }
            memcpy(&insn.imm, &bytes[cursor.at - imm_size], imm_size);
            insn.imm = sign_extend(insn.imm, imm_size) & size_mask(insn.size);
        } else if (insn.gpr_size == 1 && !rex && reg >= FIRST_HIGH_BYTE) {
            insn.gpr = reg - FIRST_HIGH_BYTE;
            insn.high_byte = true;
        } else {
            insn.gpr = reg | (uint32_t)(rex & REX_R) << REX_R_TO_GPR;
        }
    }
    if (cursor.at > cursor.count) {
        return KSTATUS_NOT_SUPPORTED;
    }
    insn.length = (uint32_t)cursor.at;
    *out = insn;
    return KSTATUS_SUCCESS;
}

bool insn_writes_memory(const insn_t *insn) {
    switch (insn->kind) {
    case INSN_STORE:
    case INSN_STORE_IMM:
        return true;
    case INSN_ALU_MEM:
    case INSN_ALU_MEM_IMM:
        return insn->alu < ALU_CMP;
    default:
        return false;
    }
}

uint64_t insn_store_value(const insn_t *insn, uint64_t gpr_value) {
    if (has_imm(insn)) {
        return insn->imm;
    }
    return (insn->high_byte ? gpr_value >> 8 : gpr_value) & size_mask(insn->size);
}

// SDM Vol. 1, "Status Flags"
uint64_t insn_alu(const insn_t *insn, uint64_t first, uint64_t second, uint64_t *rflags) {
    uint64_t carry_in = insn->alu == ALU_ADC || insn->alu == ALU_SBB ? *rflags & RFLAGS_CF : 0;
    uint64_t result, carries = 0, overflow = 0; // the carry or borrow out of each bit
    switch (insn->alu) {
    case ALU_ADD:
    case ALU_ADC:
        result = first + second + carry_in;
        carries = (first & second) | ((first | second) & ~result);
        overflow = (first ^ result) & (second ^ result);
        break;
    case ALU_OR:
        result = first | second;
        break;
    case ALU_XOR:
        result = first ^ second;
        break;
    case ALU_AND:
    case ALU_TEST:
        result = first & second;
        break;
    default: // ALU_SUB, ALU_SBB and ALU_CMP
        result = first - second - carry_in;
        carries = (~first & second) | ((~first | second) & result);
        overflow = (first ^ second) & (first ^ result);
        break;
    }

    uint64_t sign = 1ull << (insn->size * 8 - 1);
    result &= size_mask(insn->size);
    *rflags &= ~(RFLAGS_CF | RFLAGS_PF | RFLAGS_AF | RFLAGS_ZF | RFLAGS_SF | RFLAGS_OF);
    *rflags |= (carries & sign ? RFLAGS_CF : 0) | (__builtin_parity((uint8_t)result) ? 0 : RFLAGS_PF)
               | (carries & (1u << 3) ? RFLAGS_AF : 0) | (result ? 0 : RFLAGS_ZF) | (result & sign ? RFLAGS_SF : 0)
               | (overflow & sign ? RFLAGS_OF : 0);
    return result;
}

// Writing 1 or 2 bytes of a register keeps the rest of it.
// SDM Vol. 1, "General-Purpose Registers in 64-Bit Mode"
uint64_t insn_load_result(const insn_t *insn, uint64_t gpr_value, uint64_t loaded) {
    uint64_t value = insn->sign_extend ? sign_extend(loaded, insn->size) : loaded & size_mask(insn->size);
    if (insn->gpr_size >= 4) {
        return value & size_mask(insn->gpr_size);
    }
    uint32_t shift = insn->high_byte ? 8 : 0;
    uint64_t mask = size_mask(insn->gpr_size) << shift;
    return (gpr_value & ~mask) | ((value << shift) & mask);
}

// SDM Vol. 2A, "CALL—Call Procedure"
bool insn_ends_call(const uint8_t before[INSN_CALL_SIZE_MAX]) {
    const uint8_t *end = before + INSN_CALL_SIZE_MAX;
    if (*(end - DISP32_SIZE - 1) == OPCODE_CALL) {
        return true;
    }
    for (size_t size = 2; size <= INSN_CALL_SIZE_MAX; size++) {
        cursor_t cursor = {.bytes = end - size, .count = size, .at = 2};
        uint8_t modrm = cursor.bytes[1];
        if (cursor.bytes[0] != OPCODE_GROUP5 || ((modrm >> MODRM_REG_SHIFT) & MODRM_REG_MASK) != GROUP5_CALL) {
            continue;
        }
        bool in_register = modrm >> MODRM_MOD_SHIFT == MOD_REGISTER;
        if ((in_register || skip_memory_operand(&cursor, modrm)) && cursor.at == size) {
            return true;
        }
    }
    return false;
}
