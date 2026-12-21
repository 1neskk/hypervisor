bits 64

section .text

; bool wrmsr_checked(uint32_t msr, uint64_t value)
;
; WRMSR for a value the VMM doesn't choose, such as a guest's: false when the
; CPU raises #GP on it. exception_dispatch() recognizes the #GP by the address
; of the WRMSR and resumes at wrmsr_checked_fault instead of halting.
;
; In:  EDI = MSR index, RSI = value
; Out: AL = 1 if the MSR was written, 0 if the CPU raised #GP
; Clobbers RCX, RDX.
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

section .note.GNU-stack noalloc noexec nowrite progbits
