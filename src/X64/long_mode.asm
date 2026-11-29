section .text
global check_long_mode

check_long_mode:
    mov ecx, 0xC0000080    ; IA32_EFER MSR
    rdmsr
    test eax, 1 << 10      ; LMA bit
    setnz al
    movzx rax, al
    ret
