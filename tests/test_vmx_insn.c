#include "vmx/insn.h"
#include <stdlib.h>
#include <string.h>
#include "test.h"
#include "vmx/exit.h"
#include "vmx/vmcs.h"

// Decodes from a heap block of exactly count bytes, so ASan catches a read past it.
static kstatus_t decode(const uint8_t *bytes, size_t count, mov32_t *out) {
    uint8_t *exact = malloc(count ? count : 1);
    if (!exact) {
        abort();
    }
    memcpy(exact, bytes, count);
    kstatus_t status = insn_decode_mov32(count ? exact : exact + 1, count, out);
    free(exact);
    return status;
}

typedef struct {
    const char *text;
    uint8_t bytes[X86_MAX_INSTRUCTION_LENGTH];
    mov32_t want;
} valid_t;

static const valid_t valid[] = {
    // Linux 6.18: native_apic_mem_read(), and native_apic_mem_write() inlined with
    // the fixmap address of the EOI register.
    {"mov eax, [rdi - 0xa03000]", {0x8B, 0x87, 0x00, 0xD0, 0x5F, 0xFF}, {MOV32_LOAD, GPR_RAX, 0, 6}},
    {"mov [0xffffffffff5fd0b0], eax", {0x89, 0x04, 0x25, 0xB0, 0xD0, 0x5F, 0xFF}, {MOV32_STORE, GPR_RAX, 0, 7}},
    {"mov dword [0xffffffffff5fd0b0], 0",
     {0xC7, 0x04, 0x25, 0xB0, 0xD0, 0x5F, 0xFF, 0, 0, 0, 0}, {MOV32_STORE_IMM, GPR_RAX, 0, 11}},
    // Every ModRM and SIB shape that changes the length.
    {"mov [rax], ecx", {0x89, 0x08}, {MOV32_STORE, GPR_RCX, 0, 2}},
    {"mov edx, [rbx + 0x10]", {0x8B, 0x53, 0x10}, {MOV32_LOAD, GPR_RDX, 0, 3}},
    {"mov esp, [rip + 0x12345678]", {0x8B, 0x25, 0x78, 0x56, 0x34, 0x12}, {MOV32_LOAD, GPR_RSP, 0, 6}},
    {"mov [rax + rcx], edi", {0x89, 0x3C, 0x08}, {MOV32_STORE, GPR_RDI, 0, 3}},
    {"mov [rcx * 4 + 0x300], esi", {0x89, 0x34, 0x8D, 0x00, 0x03, 0x00, 0x00}, {MOV32_STORE, GPR_RSI, 0, 7}},
    {"mov [rbp + rcx + 0], ebp", {0x89, 0x6C, 0x0D, 0x00}, {MOV32_STORE, GPR_RBP, 0, 4}},
    {"mov [rsp + 0x12345678], ebx", {0x89, 0x9C, 0x24, 0x78, 0x56, 0x34, 0x12}, {MOV32_STORE, GPR_RBX, 0, 7}},
    {"mov dword [rax + 0x300], 0x000c4500",
     {0xC7, 0x80, 0x00, 0x03, 0x00, 0x00, 0x00, 0x45, 0x0C, 0x00}, {MOV32_STORE_IMM, GPR_RAX, 0x000C4500, 10}},
    {"mov dword [rax + 0x10], 0x89abcdef",
     {0xC7, 0x40, 0x10, 0xEF, 0xCD, 0xAB, 0x89}, {MOV32_STORE_IMM, GPR_RAX, 0x89ABCDEF, 7}},
    // REX.R extends the register, and REX.X and REX.B only the address.
    {"mov r8d, [rax]", {0x44, 0x8B, 0x00}, {MOV32_LOAD, GPR_R8, 0, 3}},
    {"mov [r15 + r15], r15d", {0x47, 0x89, 0x3C, 0x3F}, {MOV32_STORE, GPR_R15, 0, 4}},
    {"mov [r13 + 0], r12d", {0x45, 0x89, 0x65, 0x00}, {MOV32_STORE, GPR_R12, 0, 4}},
    {"mov [r12], eax", {0x41, 0x89, 0x04, 0x24}, {MOV32_STORE, GPR_RAX, 0, 4}},
    {"mov dword [r8], 1", {0x41, 0xC7, 0x00, 1, 0, 0, 0}, {MOV32_STORE_IMM, GPR_RAX, 1, 7}},
    // The absolute forms take an 8-byte address and only EAX, whatever REX says.
    {"mov eax, [abs 0xfee00020]", {0xA1, 0x20, 0x00, 0xE0, 0xFE, 0, 0, 0, 0}, {MOV32_LOAD, GPR_RAX, 0, 9}},
    {"mov [abs 0xfee000b0], eax", {0xA3, 0xB0, 0x00, 0xE0, 0xFE, 0, 0, 0, 0}, {MOV32_STORE, GPR_RAX, 0, 9}},
    {"rex.rb mov [abs 0xfee000b0], eax",
     {0x45, 0xA3, 0xB0, 0x00, 0xE0, 0xFE, 0, 0, 0, 0}, {MOV32_STORE, GPR_RAX, 0, 10}},
    // Segment overrides, alone, repeated, before REX, and up to the longest instruction.
    {"mov [gs:rax], ecx", {0x65, 0x89, 0x08}, {MOV32_STORE, GPR_RCX, 0, 3}},
    {"mov r9d, [fs:rax]", {0x2E, 0x64, 0x44, 0x8B, 0x08}, {MOV32_LOAD, GPR_R9, 0, 5}},
    {"mov dword [ds:rax * 1 + 0x300], 7",
     {0x3E, 0x26, 0x36, 0x40, 0xC7, 0x04, 0x05, 0x00, 0x03, 0x00, 0x00, 7, 0, 0, 0},
     {MOV32_STORE_IMM, GPR_RAX, 7, 15}},
};

static void test_valid(void) {
    for (size_t i = 0; i < sizeof valid / sizeof *valid; i++) {
        const valid_t *v = &valid[i];
        int failures = test_failures;
        mov32_t got;

        // With the bytes of the next instruction behind it, and with nothing.
        for (size_t count = v->want.length; count <= X86_MAX_INSTRUCTION_LENGTH; count++) {
            memset(&got, 0xEE, sizeof got);
            CHECK_EQ(decode(v->bytes, count, &got), KSTATUS_SUCCESS);
            CHECK_EQ(got.kind, v->want.kind);
            CHECK_EQ(got.length, v->want.length);
            if (v->want.kind == MOV32_STORE_IMM) {
                CHECK_EQ(got.imm, v->want.imm);
            } else {
                CHECK_EQ(got.gpr, v->want.gpr);
            }
        }
        // Cut short anywhere, as at a page the guest hasn't mapped.
        for (size_t count = 0; count < v->want.length; count++) {
            CHECK_EQ(decode(v->bytes, count, &got), KSTATUS_NOT_SUPPORTED);
        }
        if (test_failures != failures) {
            fprintf(stderr, "  in: %s\n", v->text);
        }
    }
}

typedef struct {
    const char *text;
    uint8_t bytes[X86_MAX_INSTRUCTION_LENGTH];
} refused_t;

static const refused_t refused[] = {
    {"mov [rax], cx", {0x66, 0x89, 0x08}},
    {"mov [rax], rcx", {0x48, 0x89, 0x08}},
    {"mov qword [rax], 0", {0x48, 0xC7, 0x00}},
    {"mov rax, [abs 0]", {0x48, 0xA1}},
    {"mov [eax], ecx", {0x67, 0x89, 0x08}},
    {"mov eax, [abs dword 0]", {0x67, 0xA1}},
    {"mov [rax], cl", {0x88, 0x08}},
    {"mov al, [abs 0]", {0xA0}},
    {"mov byte [rax], 0", {0xC6, 0x00}},
    {"mov ecx, eax", {0x89, 0xC1}},
    {"mov eax, 0", {0xC7, 0xC0}},
    {"xbegin", {0xC7, 0xF8}},
    {"c7 /1", {0xC7, 0x08}},
    {"movzx eax, byte [rax]", {0x0F, 0xB6, 0x00}},
    {"xchg [rax], ecx", {0x87, 0x08}},
    {"or [rax], ecx", {0x09, 0x08}},
    {"lock mov [rax], ecx", {0xF0, 0x89, 0x08}},
    {"rep stosd", {0xF3, 0xAB}},
    {"push [rax]", {0xFF, 0x30}},
    // The CPU ignores a REX prefix that another prefix follows.
    {"rex.r gs mov [rax], ecx", {0x44, 0x65, 0x89, 0x08}},
    {"rex rex mov [rax], ecx", {0x40, 0x44, 0x89, 0x08}},
    {"15 prefixes", {0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65}},
};

static void test_refused(void) {
    for (size_t i = 0; i < sizeof refused / sizeof *refused; i++) {
        mov32_t got;
        int failures = test_failures;
        CHECK_EQ(decode(refused[i].bytes, X86_MAX_INSTRUCTION_LENGTH, &got), KSTATUS_NOT_SUPPORTED);
        if (test_failures != failures) {
            fprintf(stderr, "  in: %s\n", refused[i].text);
        }
    }

    // The CPU raises #GP on an instruction above 15 bytes, however many follow.
    static const uint8_t too_long[] = {0x65, 0x65, 0x65, 0x65, 0x65, 0xC7, 0x04, 0x25, 0, 0, 0, 0, 1, 0, 0, 0};
    mov32_t got;
    CHECK_EQ(decode(too_long, sizeof too_long, &got), KSTATUS_NOT_SUPPORTED);
    CHECK_EQ(decode(too_long + 1, sizeof too_long - 1, &got), KSTATUS_SUCCESS);
}

int main(void) {
    test_valid();
    test_refused();
    return test_result();
}
