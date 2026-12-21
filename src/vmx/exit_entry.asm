bits 64

section .text

extern vmx_exit_handler
extern vmx_resume_failed

; Every VM exit starts here (VMCS_HOST_RIP), in VMX root operation, with the
; host state the VMCS holds: the VMM's CR3, GDT, IDT and TSS, GS base at this
; CPU's per-CPU area, RSP at the top of its host stack, RFLAGS = 2 (interrupts
; off, DF = 0). The guest's general-purpose registers are still loaded: a VM
; exit saves none of them (SDM Vol. 3C, "Loading Host State").
;
; Pushes them as a guest_regs_t (exit.h), RAX lowest, with a placeholder for
; RSP, whose guest value is in the VMCS. Sixteen pushes keep RSP 16-byte
; aligned for the call, since HOST_RSP is. After the handler returns, pops them
; back, possibly changed, and resumes the guest.
;
; Register use: every GPR belongs to the guest except RSP, before the pushes
; and after the pops. RDI holds the frame's address for the call.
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
    push    rbp                 ; the RSP slot: any value, never read back
    push    rbx
    push    rdx
    push    rcx
    push    rax

    mov     rdi, rsp            ; arg 1: guest_regs_t *
    call    vmx_exit_handler

    pop     rax
    pop     rcx
    pop     rdx
    pop     rbx
    add     rsp, 8              ; the RSP slot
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

    vmresume

    ; Only a VMRESUME that failed gets here, before any guest state was
    ; loaded: CF = 1 is VMfailInvalid, ZF = 1 VMfailValid. RSP is back at
    ; HOST_RSP, so the call is aligned.
    setc    dil
    setz    sil
    movzx   edi, dil            ; arg 1: fail_invalid
    movzx   esi, sil            ; arg 2: fail_valid
    call    vmx_resume_failed
    ud2                         ; vmx_resume_failed() never returns

section .note.GNU-stack noalloc noexec nowrite progbits
