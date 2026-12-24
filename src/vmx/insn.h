#ifndef VMX_INSN_H
#define VMX_INSN_H

#include <stddef.h>
#include <stdint.h>
#include "status.h"

// Decodes the instruction behind an EPT violation. The exit gives the address it
// accessed, but not the data or the instruction's length.

typedef enum {
    MOV32_LOAD,      // memory to gpr, which clears the register's upper half
    MOV32_STORE,     // gpr to memory
    MOV32_STORE_IMM, // imm to memory
} mov32_kind_t;

typedef struct {
    mov32_kind_t kind;
    uint32_t     gpr; // numbered as in exit.h
    uint32_t     imm;
    uint32_t     length;
} mov32_t;

// Takes the bytes at RIP in 64-bit mode, and reads none past count. Every other
// instruction, or one that goes on after count, is KSTATUS_NOT_SUPPORTED.
kstatus_t insn_decode_mov32(const uint8_t *bytes, size_t count, mov32_t *out);

#endif // VMX_INSN_H
