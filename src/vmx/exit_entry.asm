bits 64

section .text

extern vmx_exit_handler
extern vmx_resume_failed

; VMCS_HOST_RIP. Every GPR except RSP still holds the guest's value, so push them
; as a guest_regs_t (exit.h). Sixteen pushes keep RSP 16-byte aligned.
; SDM Vol. 3C, "Loading Host State"
global vmx_exit_entry
vmx_exit_entry:
    push    r15
    push    r14
    push    r13
    push    r12
    push    r11
    push    r10
    push    r9
    push    r8
    push    rdi
    push    rsi
    push    rbp
    push    rbp                 ; the RSP slot, never read back
    push    rbx
    push    rdx
    push    rcx
    push    rax

    mov     rdi, rsp            ; arg 1: guest_regs_t *
    call    vmx_exit_handler
    test    al, al              ; ZF = 1: never launched. Nothing below changes flags

    pop     rax
    pop     rcx
    pop     rdx
    pop     rbx
    lea     rsp, [rsp + 8]      ; the RSP slot
    pop     rbp
    pop     rsi
    pop     rdi
    pop     r8
    pop     r9
    pop     r10
    pop     r11
    pop     r12
    pop     r13
    pop     r14
    pop     r15

    jz      .launch
    vmresume
    jmp     .failed
.launch:
    vmlaunch

.failed:
    ; Only a failed VM entry gets here: CF = 1 is VMfailInvalid, ZF = 1
    ; VMfailValid. RSP is back at HOST_RSP, so the call is aligned.
    setc    dil
    setz    sil
    movzx   edi, dil            ; arg 1: fail_invalid
    movzx   esi, sil            ; arg 2: fail_valid
    call    vmx_resume_failed
    ud2                         ; vmx_resume_failed() never returns

section .note.GNU-stack noalloc noexec nowrite progbits
