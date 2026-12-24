#include "vmx/insn.h"
#include <stdlib.h>
#include <string.h>
#include "arch/cr.h"
#include "test.h"
#include "vmx/exit.h"
#include "vmx/vmcs.h"

// Decodes from a heap block of exactly count bytes, so ASan catches a read past it.
static kstatus_t decode(const uint8_t *bytes, size_t count, insn_t *out) {
    uint8_t *exact = malloc(count ? count : 1);
    if (!exact) {
        abort();
    }
    memcpy(exact, bytes, count);
    kstatus_t status = insn_decode(count ? exact : exact + 1, count, out);
    free(exact);
    return status;
}

typedef struct {
    const char *text;
    uint8_t bytes[X86_MAX_INSTRUCTION_LENGTH];
    insn_t want;
} valid_t;

static const valid_t valid[] = {
    // Linux 6.18: native_apic_mem_read(), and native_apic_mem_write() inlined with
    // the fixmap address of the EOI register.
    {"mov eax, [rdi - 0xa03000]", {0x8B, 0x87, 0x00, 0xD0, 0x5F, 0xFF}, {.kind = INSN_LOAD, .size = 4, .gpr = GPR_RAX, .gpr_size = 4, .length = 6}},
    {"mov [0xffffffffff5fd0b0], eax", {0x89, 0x04, 0x25, 0xB0, 0xD0, 0x5F, 0xFF}, {.kind = INSN_STORE, .size = 4, .gpr = GPR_RAX, .gpr_size = 4, .length = 7}},
    {"mov dword [0xffffffffff5fd0b0], 0",
     {0xC7, 0x04, 0x25, 0xB0, 0xD0, 0x5F, 0xFF, 0, 0, 0, 0}, {.kind = INSN_STORE_IMM, .size = 4, .gpr = GPR_RAX, .gpr_size = 4, .imm = 0, .length = 11}},
    // Every ModRM and SIB shape that changes the length.
    {"mov [rax], ecx", {0x89, 0x08}, {.kind = INSN_STORE, .size = 4, .gpr = GPR_RCX, .gpr_size = 4, .length = 2}},
    {"mov edx, [rbx + 0x10]", {0x8B, 0x53, 0x10}, {.kind = INSN_LOAD, .size = 4, .gpr = GPR_RDX, .gpr_size = 4, .length = 3}},
    {"mov esp, [rip + 0x12345678]", {0x8B, 0x25, 0x78, 0x56, 0x34, 0x12}, {.kind = INSN_LOAD, .size = 4, .gpr = GPR_RSP, .gpr_size = 4, .length = 6}},
    {"mov [rax + rcx], edi", {0x89, 0x3C, 0x08}, {.kind = INSN_STORE, .size = 4, .gpr = GPR_RDI, .gpr_size = 4, .length = 3}},
    {"mov [rcx * 4 + 0x300], esi", {0x89, 0x34, 0x8D, 0x00, 0x03, 0x00, 0x00}, {.kind = INSN_STORE, .size = 4, .gpr = GPR_RSI, .gpr_size = 4, .length = 7}},
    {"mov [rbp + rcx + 0], ebp", {0x89, 0x6C, 0x0D, 0x00}, {.kind = INSN_STORE, .size = 4, .gpr = GPR_RBP, .gpr_size = 4, .length = 4}},
    {"mov [rsp + 0x12345678], ebx", {0x89, 0x9C, 0x24, 0x78, 0x56, 0x34, 0x12}, {.kind = INSN_STORE, .size = 4, .gpr = GPR_RBX, .gpr_size = 4, .length = 7}},
    {"mov dword [rax + 0x300], 0x000c4500",
     {0xC7, 0x80, 0x00, 0x03, 0x00, 0x00, 0x00, 0x45, 0x0C, 0x00}, {.kind = INSN_STORE_IMM, .size = 4, .gpr = GPR_RAX, .gpr_size = 4, .imm = 0x000C4500, .length = 10}},
    {"mov dword [rax + 0x10], 0x89abcdef",
     {0xC7, 0x40, 0x10, 0xEF, 0xCD, 0xAB, 0x89}, {.kind = INSN_STORE_IMM, .size = 4, .gpr = GPR_RAX, .gpr_size = 4, .imm = 0x89ABCDEF, .length = 7}},
    // REX.R extends the register, and REX.X and REX.B only the address.
    {"mov r8d, [rax]", {0x44, 0x8B, 0x00}, {.kind = INSN_LOAD, .size = 4, .gpr = GPR_R8, .gpr_size = 4, .length = 3}},
    {"mov [r15 + r15], r15d", {0x47, 0x89, 0x3C, 0x3F}, {.kind = INSN_STORE, .size = 4, .gpr = GPR_R15, .gpr_size = 4, .length = 4}},
    {"mov [r13 + 0], r12d", {0x45, 0x89, 0x65, 0x00}, {.kind = INSN_STORE, .size = 4, .gpr = GPR_R12, .gpr_size = 4, .length = 4}},
    {"mov [r12], eax", {0x41, 0x89, 0x04, 0x24}, {.kind = INSN_STORE, .size = 4, .gpr = GPR_RAX, .gpr_size = 4, .length = 4}},
    {"mov dword [r8], 1", {0x41, 0xC7, 0x00, 1, 0, 0, 0}, {.kind = INSN_STORE_IMM, .size = 4, .gpr = GPR_RAX, .gpr_size = 4, .imm = 1, .length = 7}},
    // The absolute forms take an 8-byte address and only EAX, whatever REX says.
    {"mov eax, [abs 0xfee00020]", {0xA1, 0x20, 0x00, 0xE0, 0xFE, 0, 0, 0, 0}, {.kind = INSN_LOAD, .size = 4, .gpr = GPR_RAX, .gpr_size = 4, .length = 9}},
    {"mov [abs 0xfee000b0], eax", {0xA3, 0xB0, 0x00, 0xE0, 0xFE, 0, 0, 0, 0}, {.kind = INSN_STORE, .size = 4, .gpr = GPR_RAX, .gpr_size = 4, .length = 9}},
    {"rex.rb mov [abs 0xfee000b0], eax",
     {0x45, 0xA3, 0xB0, 0x00, 0xE0, 0xFE, 0, 0, 0, 0}, {.kind = INSN_STORE, .size = 4, .gpr = GPR_RAX, .gpr_size = 4, .length = 10}},
    // Segment overrides, alone, repeated, before REX, and up to the longest instruction.
    {"mov [gs:rax], ecx", {0x65, 0x89, 0x08}, {.kind = INSN_STORE, .size = 4, .gpr = GPR_RCX, .gpr_size = 4, .length = 3}},
    {"mov r9d, [fs:rax]", {0x2E, 0x64, 0x44, 0x8B, 0x08}, {.kind = INSN_LOAD, .size = 4, .gpr = GPR_R9, .gpr_size = 4, .length = 5}},
    {"mov dword [ds:rax * 1 + 0x300], 7",
     {0x3E, 0x26, 0x36, 0x40, 0xC7, 0x04, 0x05, 0x00, 0x03, 0x00, 0x00, 7, 0, 0, 0},
     {.kind = INSN_STORE_IMM, .size = 4, .gpr = GPR_RAX, .gpr_size = 4, .imm = 7, .length = 15}},
    // Linux's readb() and readw() of config space, and other widths.
    {"mov al, [rdi]", {0x8A, 0x07}, {.kind = INSN_LOAD, .size = 1, .gpr = GPR_RAX, .gpr_size = 1, .length = 2}},
    {"mov ax, [rdi]", {0x66, 0x8B, 0x07}, {.kind = INSN_LOAD, .size = 2, .gpr = GPR_RAX, .gpr_size = 2, .length = 3}},
    {"mov [rax], cl", {0x88, 0x08}, {.kind = INSN_STORE, .size = 1, .gpr = GPR_RCX, .gpr_size = 1, .length = 2}},
    {"mov [rax], ch",
     {0x88, 0x28}, {.kind = INSN_STORE, .size = 1, .gpr = GPR_RCX, .high_byte = true, .gpr_size = 1, .length = 2}},
    {"mov [rax], bpl", {0x40, 0x88, 0x28}, {.kind = INSN_STORE, .size = 1, .gpr = GPR_RBP, .gpr_size = 1, .length = 3}},
    {"mov [rax], cx", {0x66, 0x89, 0x08}, {.kind = INSN_STORE, .size = 2, .gpr = GPR_RCX, .gpr_size = 2, .length = 3}},
    {"mov [rax], rcx", {0x48, 0x89, 0x08}, {.kind = INSN_STORE, .size = 8, .gpr = GPR_RCX, .gpr_size = 8, .length = 3}},
    {"rex.w beats 66h", {0x66, 0x48, 0x89, 0x08}, {.kind = INSN_STORE, .size = 8, .gpr = GPR_RCX, .gpr_size = 8, .length = 4}},
    {"mov qword [rax], -2",
     {0x48, 0xC7, 0x00, 0xFE, 0xFF, 0xFF, 0xFF}, {.kind = INSN_STORE_IMM, .size = 8, .imm = UINT64_MAX - 1, .length = 7}},
    {"mov word [rax], 0x1234", {0x66, 0xC7, 0x00, 0x34, 0x12}, {.kind = INSN_STORE_IMM, .size = 2, .imm = 0x1234, .length = 5}},
    {"mov byte [rax], 0x80", {0xC6, 0x00, 0x80}, {.kind = INSN_STORE_IMM, .size = 1, .imm = 0x80, .length = 3}},
    {"mov rax, [abs 0]",
     {0x48, 0xA1, 0, 0, 0, 0, 0, 0, 0, 0}, {.kind = INSN_LOAD, .size = 8, .gpr = GPR_RAX, .gpr_size = 8, .length = 10}},
    {"mov al, [abs 0]", {0xA0, 0, 0, 0, 0, 0, 0, 0, 0}, {.kind = INSN_LOAD, .size = 1, .gpr = GPR_RAX, .gpr_size = 1, .length = 9}},
    {"movzx eax, byte [rax]", {0x0F, 0xB6, 0x00}, {.kind = INSN_LOAD, .size = 1, .gpr = GPR_RAX, .gpr_size = 4, .length = 3}},
    {"movzx r9, word [rax]",
     {0x4C, 0x0F, 0xB7, 0x08}, {.kind = INSN_LOAD, .size = 2, .gpr = GPR_R9, .gpr_size = 8, .length = 4}},
    {"movsx ecx, byte [rax]",
     {0x0F, 0xBE, 0x08}, {.kind = INSN_LOAD, .size = 1, .gpr = GPR_RCX, .gpr_size = 4, .sign_extend = true, .length = 3}},
    {"movsxd rcx, dword [rax]",
     {0x48, 0x63, 0x08}, {.kind = INSN_LOAD, .size = 4, .gpr = GPR_RCX, .gpr_size = 8, .sign_extend = true, .length = 3}},
    // What GCC 16 and Clang make of "*(volatile uint16_t *)p != 0xFFFF", |= and &=.
    {"cmp word [rbx], -1", {0x66, 0x83, 0x3B, 0xFF}, {.kind = INSN_ALU_MEM_IMM, .alu = ALU_CMP, .size = 2, .imm = 0xFFFF, .length = 4}},
    {"cmp dword [rax], 0x12345678",
     {0x81, 0x38, 0x78, 0x56, 0x34, 0x12}, {.kind = INSN_ALU_MEM_IMM, .alu = ALU_CMP, .size = 4, .imm = 0x12345678, .length = 6}},
    {"or dword [rdi + 4], 8", {0x83, 0x4F, 0x04, 0x08}, {.kind = INSN_ALU_MEM_IMM, .alu = ALU_OR, .size = 4, .imm = 8, .length = 4}},
    {"and byte [rdi], 0xfe", {0x80, 0x27, 0xFE}, {.kind = INSN_ALU_MEM_IMM, .alu = ALU_AND, .size = 1, .imm = 0xFE, .length = 3}},
    {"add qword [rax], -128",
     {0x48, 0x83, 0x00, 0x80}, {.kind = INSN_ALU_MEM_IMM, .alu = ALU_ADD, .size = 8, .imm = UINT64_MAX - 127, .length = 4}},
    {"xor word [rax], 0x1234", {0x66, 0x81, 0x30, 0x34, 0x12}, {.kind = INSN_ALU_MEM_IMM, .alu = ALU_XOR, .size = 2, .imm = 0x1234, .length = 5}},
    {"test byte [rax + 6], 0x10", {0xF6, 0x40, 0x06, 0x10}, {.kind = INSN_ALU_MEM_IMM, .alu = ALU_TEST, .size = 1, .imm = 0x10, .length = 4}},
    {"test dword [rax], 0x80000000",
     {0xF7, 0x00, 0x00, 0x00, 0x00, 0x80}, {.kind = INSN_ALU_MEM_IMM, .alu = ALU_TEST, .size = 4, .imm = 0x80000000, .length = 6}},
    {"test [rax], ecx", {0x85, 0x08}, {.kind = INSN_ALU_MEM, .alu = ALU_TEST, .size = 4, .gpr = GPR_RCX, .gpr_size = 4, .length = 2}},
    {"or [rax], ecx", {0x09, 0x08}, {.kind = INSN_ALU_MEM, .alu = ALU_OR, .size = 4, .gpr = GPR_RCX, .gpr_size = 4, .length = 2}},
    {"sbb [rax], ch", {0x18, 0x28}, {.kind = INSN_ALU_MEM, .alu = ALU_SBB, .size = 1, .gpr = GPR_RCX, .high_byte = true, .gpr_size = 1, .length = 2}},
    {"sub r9, [rax]", {0x4C, 0x2B, 0x08}, {.kind = INSN_ALU_GPR, .alu = ALU_SUB, .size = 8, .gpr = GPR_R9, .gpr_size = 8, .length = 3}},
    {"cmp ax, [rcx]", {0x66, 0x3B, 0x01}, {.kind = INSN_ALU_GPR, .alu = ALU_CMP, .size = 2, .gpr = GPR_RAX, .gpr_size = 2, .length = 3}},
    {"adc al, [rcx]", {0x12, 0x01}, {.kind = INSN_ALU_GPR, .alu = ALU_ADC, .size = 1, .gpr = GPR_RAX, .gpr_size = 1, .length = 2}},
    {"rep movsb", {0xF3, 0xA4}, {.kind = INSN_MOVS, .size = 1, .gpr_size = 1, .rep = true, .length = 2}},
    {"movsd", {0xA5}, {.kind = INSN_MOVS, .size = 4, .gpr_size = 4, .length = 1}},
    {"rep movsq", {0xF3, 0x48, 0xA5}, {.kind = INSN_MOVS, .size = 8, .gpr_size = 8, .rep = true, .length = 3}},
};

static void test_valid(void) {
    for (size_t i = 0; i < sizeof valid / sizeof *valid; i++) {
        const valid_t *v = &valid[i];
        int failures = test_failures;
        insn_t got;

        // With the bytes of the next instruction behind it, and with nothing.
        for (size_t count = v->want.length; count <= X86_MAX_INSTRUCTION_LENGTH; count++) {
            memset(&got, 0xEE, sizeof got);
            CHECK_EQ(decode(v->bytes, count, &got), KSTATUS_SUCCESS);
            CHECK_EQ(got.kind, v->want.kind);
            CHECK_EQ(got.length, v->want.length);
            CHECK_EQ(got.size, v->want.size);
            CHECK_EQ(got.rep, v->want.rep);
            CHECK_EQ(got.sign_extend, v->want.sign_extend);
            CHECK_EQ(got.alu, v->want.alu);
            if (v->want.kind == INSN_STORE_IMM || v->want.kind == INSN_ALU_MEM_IMM) {
                CHECK_EQ(got.imm, v->want.imm);
            } else {
                CHECK_EQ(got.gpr, v->want.gpr);
                CHECK_EQ(got.gpr_size, v->want.gpr_size);
                CHECK_EQ(got.high_byte, v->want.high_byte);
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
    {"mov [eax], ecx", {0x67, 0x89, 0x08}},
    {"mov eax, [abs dword 0]", {0x67, 0xA1}},
    {"mov ecx, eax", {0x89, 0xC1}},
    {"mov eax, 0", {0xC7, 0xC0}},
    {"xbegin", {0xC7, 0xF8}},
    {"c7 /1", {0xC7, 0x08}},
    {"xchg [rax], ecx", {0x87, 0x08}},
    {"lock or [rax], ecx", {0xF0, 0x09, 0x08}},
    {"or eax, 8", {0x83, 0xC8, 0x08}},
    {"cmp al, 0", {0x3C, 0x00}},
    {"82 /7", {0x82, 0x38, 0x00}},
    {"not dword [rax]", {0xF7, 0x10}},
    {"f7 /1", {0xF7, 0x08}},
    {"lock mov [rax], ecx", {0xF0, 0x89, 0x08}},
    {"rep stosd", {0xF3, 0xAB}},
    {"rep mov [rax], ecx", {0xF3, 0x89, 0x08}},
    {"movs with a segment override", {0x65, 0xA5}},
    {"movsxd ecx, dword [rax]", {0x63, 0x08}},
    {"cpuid", {0x0F, 0xA2}},
    {"push [rax]", {0xFF, 0x30}},
    // The CPU ignores a REX prefix that another prefix follows.
    {"rex.r gs mov [rax], ecx", {0x44, 0x65, 0x89, 0x08}},
    {"rex rex mov [rax], ecx", {0x40, 0x44, 0x89, 0x08}},
    {"15 prefixes", {0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65, 0x65}},
};

static void test_refused(void) {
    for (size_t i = 0; i < sizeof refused / sizeof *refused; i++) {
        insn_t got;
        int failures = test_failures;
        CHECK_EQ(decode(refused[i].bytes, X86_MAX_INSTRUCTION_LENGTH, &got), KSTATUS_NOT_SUPPORTED);
        if (test_failures != failures) {
            fprintf(stderr, "  in: %s\n", refused[i].text);
        }
    }

    // The CPU raises #GP on an instruction above 15 bytes, however many follow.
    static const uint8_t too_long[] = {0x65, 0x65, 0x65, 0x65, 0x65, 0xC7, 0x04, 0x25, 0, 0, 0, 0, 1, 0, 0, 0};
    insn_t got;
    CHECK_EQ(decode(too_long, sizeof too_long, &got), KSTATUS_NOT_SUPPORTED);
    CHECK_EQ(decode(too_long + 1, sizeof too_long - 1, &got), KSTATUS_SUCCESS);
}

static void test_values(void) {
    const uint64_t old = 0x1122334455667788;
    insn_t store = {.kind = INSN_STORE, .size = 1, .gpr_size = 1, .high_byte = true};
    CHECK_EQ(insn_store_value(&store, old), 0x77);
    store = (insn_t){.kind = INSN_STORE, .size = 2, .gpr_size = 2};
    CHECK_EQ(insn_store_value(&store, old), 0x7788);
    store = (insn_t){.kind = INSN_STORE, .size = 8, .gpr_size = 8};
    CHECK_EQ(insn_store_value(&store, old), old);
    store = (insn_t){.kind = INSN_STORE_IMM, .size = 4, .imm = 0x89ABCDEF};
    CHECK_EQ(insn_store_value(&store, old), 0x89ABCDEF);

    // What the device returned past the access's width must not reach the register.
    const uint64_t loaded = 0xAABBCCDDEEFF9988;
    insn_t load = {.kind = INSN_LOAD, .size = 1, .gpr_size = 1};
    CHECK_EQ(insn_load_result(&load, old, loaded), 0x1122334455667788);
    load.high_byte = true;
    CHECK_EQ(insn_load_result(&load, old, loaded), 0x1122334455668888);
    load = (insn_t){.kind = INSN_LOAD, .size = 2, .gpr_size = 2};
    CHECK_EQ(insn_load_result(&load, old, loaded), 0x1122334455669988);
    load = (insn_t){.kind = INSN_LOAD, .size = 4, .gpr_size = 4};
    CHECK_EQ(insn_load_result(&load, old, loaded), 0xEEFF9988);
    load = (insn_t){.kind = INSN_LOAD, .size = 8, .gpr_size = 8};
    CHECK_EQ(insn_load_result(&load, old, loaded), loaded);
    load = (insn_t){.kind = INSN_LOAD, .size = 1, .gpr_size = 4, .sign_extend = true};
    CHECK_EQ(insn_load_result(&load, old, loaded), 0xFFFFFF88);
    load = (insn_t){.kind = INSN_LOAD, .size = 2, .gpr_size = 8};
    CHECK_EQ(insn_load_result(&load, old, loaded), 0x9988);
}

// Runs the CPU's own instruction. Returns its result and the status flags.
#define CPU_ALU(name, op)                                                                                             \
    static uint64_t cpu_##name(uint32_t size, uint64_t first, uint64_t second, uint64_t carry, uint64_t *flags) {     \
        uint64_t ax;                                                                                                  \
        switch (size) {                                                                                               \
        case 1: CPU_ALU_RUN(op "b %b[b], %b[a]"); break;                                                              \
        case 2: CPU_ALU_RUN(op "w %w[b], %w[a]"); break;                                                              \
        case 4: CPU_ALU_RUN(op "l %k[b], %k[a]"); break;                                                              \
        default: CPU_ALU_RUN(op "q %[b], %[a]"); break;                                                               \
        }                                                                                                             \
        *flags = (ax >> 8 & 0xD5) | (ax & 1 ? RFLAGS_OF : 0);                                                         \
        return first & (size == 8 ? UINT64_MAX : (1ull << (size * 8)) - 1);                                           \
    }
#define CPU_ALU_RUN(insn)                                                                                             \
    __asm__ volatile("btl $0, %k[carry]\n\t" insn "\n\tlahf\n\tseto %%al"                                             \
                     : [a] "+r"(first), "=&a"(ax) : [b] "r"(second), [carry] "r"(carry) : "cc")

CPU_ALU(add, "add")
CPU_ALU(or, "or")
CPU_ALU(adc, "adc")
CPU_ALU(sbb, "sbb")
CPU_ALU(and, "and")
CPU_ALU(sub, "sub")
CPU_ALU(xor, "xor")
CPU_ALU(cmp, "cmp")
CPU_ALU(test, "test")

static void test_alu(void) {
    typedef uint64_t cpu_alu_fn(uint32_t size, uint64_t first, uint64_t second, uint64_t carry, uint64_t *flags);
    static cpu_alu_fn *const cpu[] = {cpu_add, cpu_or, cpu_adc, cpu_sbb, cpu_and, cpu_sub, cpu_xor, cpu_cmp, cpu_test};
    static const uint64_t values[] = {0, 1, 7, 8, 0xF, 0x10, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x7FFFFFFF, 0x80000000,
                                      0xFFFFFFFF, INT64_MAX, 1ull << 63, UINT64_MAX, 0x123456789ABCDEF0};
    const uint64_t others = RFLAGS_IF | RFLAGS_DF | RFLAGS_RESERVED_1;
    const size_t count = sizeof values / sizeof *values;
    for (insn_alu_t alu = ALU_ADD; alu <= ALU_TEST; alu++) {
        bool logic = alu == ALU_OR || alu == ALU_AND || alu == ALU_XOR || alu == ALU_TEST;
        for (size_t i = 0; i < count * count * 2 * 4; i++) {
            uint64_t first = values[i / 8 % count], second = values[i / 8 / count], carry = i & 1;
            const insn_t insn = {.kind = INSN_ALU_MEM, .alu = alu, .size = 1u << (i >> 1 & 3)};
            uint64_t want_flags, flags = others | (carry ? RFLAGS_CF : 0) | RFLAGS_ZF | RFLAGS_OF;
            uint64_t want = cpu[alu](insn.size, first, second, carry, &want_flags);
            uint64_t got = insn_alu(&insn, first, second, &flags);
            if (insn_writes_memory(&insn)) {
                CHECK_EQ(got, want);
            } else {
                CHECK(alu == ALU_CMP || alu == ALU_TEST);
            }
            // The logic instructions leave AF undefined.
            CHECK_EQ(flags & ~(logic ? RFLAGS_AF : 0), (want_flags & ~(logic ? RFLAGS_AF : 0)) | others);
        }
    }
}

// The bytes before a return address. The last one is right before it.
static void test_ends_call(void) {
    static const struct {
        const char *text;
        uint8_t before[INSN_CALL_SIZE_MAX];
        bool want;
    } cases[] = {
        {"call rel32", {0x90, 0x90, 0xE8, 0x78, 0x56, 0x34, 0x12}, true},
        {"call rax", {0x90, 0x90, 0x90, 0x90, 0x90, 0xFF, 0xD0}, true},
        {"call r11", {0x90, 0x90, 0x90, 0x90, 0x41, 0xFF, 0xD3}, true},
        {"call [rax]", {0x90, 0x90, 0x90, 0x90, 0x90, 0xFF, 0x10}, true},
        {"call [rsp]", {0x90, 0x90, 0x90, 0x90, 0xFF, 0x14, 0x24}, true},
        {"call [rax + 0x48]", {0x90, 0x90, 0x90, 0x90, 0xFF, 0x50, 0x48}, true},
        {"call [rsp + 0x28]", {0x90, 0x90, 0x90, 0xFF, 0x54, 0x24, 0x28}, true},
        {"call [rip + 0x118]", {0x90, 0xFF, 0x15, 0x18, 0x01, 0x00, 0x00}, true},
        {"call [rax + 0x118]", {0x90, 0xFF, 0x90, 0x18, 0x01, 0x00, 0x00}, true},
        {"call [rsp + 0x118]", {0xFF, 0x94, 0x24, 0x18, 0x01, 0x00, 0x00}, true},
        {"call [rax * 8 + 0x300]", {0xFF, 0x14, 0xC5, 0x00, 0x03, 0x00, 0x00}, true},
        {"call [rax + 0x48], then nop", {0x90, 0x90, 0x90, 0xFF, 0x50, 0x48, 0x90}, false},
        {"call [rip + ...], cut short", {0x90, 0x90, 0x90, 0x90, 0xFF, 0x15, 0x18}, false},
        {"call [rsp + ...], cut short", {0x90, 0x90, 0x90, 0x90, 0x90, 0xFF, 0x54}, false},
        {"jmp rel32", {0x90, 0x90, 0xE9, 0x78, 0x56, 0x34, 0x12}, false},
        {"jmp rax", {0x90, 0x90, 0x90, 0x90, 0x90, 0xFF, 0xE0}, false},
        {"push [rbp + 8]", {0x90, 0x90, 0x90, 0x90, 0xFF, 0x75, 0x08}, false},
        {"ret", {0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xC3}, false},
        {"zeros", {0}, false},
        {"ones", {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, false},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        int failures = test_failures;
        CHECK_EQ(insn_ends_call(cases[i].before), cases[i].want);
        if (test_failures != failures) {
            fprintf(stderr, "  in: %s\n", cases[i].text);
        }
    }
}

int main(void) {
    test_values();
    test_ends_call();
    test_alu();
    test_valid();
    test_refused();
    return test_result();
}
