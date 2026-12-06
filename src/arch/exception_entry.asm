bits 64
default rel

extern exception_dispatch

%define HAS_ERROR_CODE(v) ((v) == 8 || ((v) >= 10 && (v) <= 14) || (v) == 17 || (v) == 21)

section .text

%assign vector 0
%rep 32
exception_stub_%+vector:
%if !HAS_ERROR_CODE(vector)
    push    0                   ; dummy error code
%endif
    push    vector
    jmp     exception_common
%assign vector vector + 1
%endrep

; Saves the GPRs to complete an exception_frame_t, calls the C dispatcher, and
; returns to the interrupted code if the dispatcher returns.
; In:  stack as left by a stub; IF bit clear (every gate is an interrupt gate)
; Out: all GPRs and RFLAGS restored by IRETQ
exception_common:
    ; Push order is the reverse of exception_frame_t: rax ends up highest.
    push    rax
    push    rbx
    push    rcx
    push    rdx
    push    rsi
    push    rdi
    push    rbp
    push    r8
    push    r9
    push    r10
    push    r11
    push    r12
    push    r13
    push    r14
    push    r15

    mov     rdi, rsp            ; arg 1: exception_frame_t *
    mov     rbx, rsp            ; rbx is callee-saved, so it survives the call
    ; In 64-bit mode the CPU aligns RSP to 16 before pushing its frame 
    and     rsp, -16
    cld                         ; System V: DF clear at calls; memmove may have left it set
    call    exception_dispatch
    mov     rsp, rbx

    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     r11
    pop     r10
    pop     r9
    pop     r8
    pop     rbp
    pop     rdi
    pop     rsi
    pop     rdx
    pop     rcx
    pop     rbx
    pop     rax
    add     rsp, 16             ; drop vector and error code
    iretq

section .rodata

; const uint64_t exception_stubs[EXCEPTION_VECTORS]: stub address per vector,
; read by exception_init() to build the IDT.
global exception_stubs:data
align 8
exception_stubs:
%assign vector 0
%rep 32
    dq      exception_stub_%+vector
%assign vector vector + 1
%endrep

section .note.GNU-stack noalloc noexec nowrite progbits
