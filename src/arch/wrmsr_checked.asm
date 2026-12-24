bits 64

section .text

; In:  EDI = MSR index, RSI = value. Clobbers RCX, RDX.
; Out: AL = 1 if written, 0 on #GP. exception_dispatch() recognizes the #GP by
;      the address of the WRMSR and resumes at wrmsr_checked_fault.
global wrmsr_checked
global wrmsr_checked_insn
global wrmsr_checked_fault
wrmsr_checked:
    mov     ecx, edi
    mov     eax, esi
    mov     rdx, rsi
    shr     rdx, 32
wrmsr_checked_insn:
    wrmsr
    mov     eax, 1
    ret
wrmsr_checked_fault:
    xor     eax, eax
    ret

; In:  EDI = MSR index, RSI = where to store the value. Clobbers RCX, RDX.
; Out: AL = 1 if read, 0 on #GP, handled as above.
global rdmsr_checked
global rdmsr_checked_insn
global rdmsr_checked_fault
rdmsr_checked:
    mov     ecx, edi
rdmsr_checked_insn:
    rdmsr
    shl     rdx, 32
    or      rax, rdx
    mov     [rsi], rax
    mov     eax, 1
    ret
rdmsr_checked_fault:
    xor     eax, eax
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
