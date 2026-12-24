#ifndef VMX_INSN_H
#define VMX_INSN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "status.h"

// Decodes the instruction behind an access to an emulated register. The exit gives
// the address it accessed, but not the data or the instruction's length.

typedef enum {
    INSN_LOAD,      // memory to gpr
    INSN_STORE,     // gpr to memory
    INSN_STORE_IMM, // imm to memory
    INSN_MOVS,      // memory at RSI to memory at RDI
    INSN_ALU_GPR,     // gpr = gpr alu memory
    INSN_ALU_MEM,     // memory = memory alu gpr
    INSN_ALU_MEM_IMM, // memory = memory alu imm
} insn_kind_t;

// The first eight are numbered as in the opcodes. SDM Vol. 2D, "Opcode Extensions for
// One-Byte and Two-Byte Opcodes by Group Number", group 1
typedef enum {
    ALU_ADD,
    ALU_OR,
    ALU_ADC,
    ALU_SBB,
    ALU_AND,
    ALU_SUB,
    ALU_XOR,
    ALU_CMP,  // a SUB that only sets the flags
    ALU_TEST, // an AND that only sets the flags
} insn_alu_t;

typedef struct {
    insn_kind_t kind;
    insn_alu_t  alu;
    uint32_t    size;      // bytes of memory it accesses: 1, 2, 4 or 8
    uint32_t    gpr;       // numbered as in exit.h
    bool        high_byte; // AH, CH, DH or BH, where gpr is the register it is part of
    uint32_t    gpr_size;  // bytes of gpr that a load sets, with 4 clearing the upper half
    bool        sign_extend;
    bool        rep;       // INSN_MOVS: RCX counts the elements
    uint64_t    imm;
    uint32_t    length;
} insn_t;

// Takes the bytes at RIP in 64-bit mode, and reads none past count. Every other
// instruction, or one that goes on after count, is KSTATUS_NOT_SUPPORTED.
kstatus_t insn_decode(const uint8_t *bytes, size_t count, insn_t *out);

// Whether it writes to the memory, and not only reads it.
bool insn_writes_memory(const insn_t *insn);

// The operand that isn't memory, given the register's value. A store writes this.
uint64_t insn_store_value(const insn_t *insn, uint64_t gpr_value);

// The result of INSN_ALU_*, with the operands in the instruction's order. Updates the
// status flags in *rflags.
uint64_t insn_alu(const insn_t *insn, uint64_t first, uint64_t second, uint64_t *rflags);

// What a load leaves in its register, given the old value and what it read.
uint64_t insn_load_result(const insn_t *insn, uint64_t gpr_value, uint64_t loaded);

// Whether a near CALL ends right after these bytes, as one does before each return
// address. Prefixes don't count toward the size.
#define INSN_CALL_SIZE_MAX 7
bool insn_ends_call(const uint8_t before[INSN_CALL_SIZE_MAX]);

#endif // VMX_INSN_H
