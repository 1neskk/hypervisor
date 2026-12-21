; Calls the kernel on every processor. The kernel never returns: it resumes the
; caller as guest 0 at .GuestResume, with the firmware's state loaded by VM entry.

    DEFAULT REL
    SECTION .text

; Offsets in the save area, BOOT_CALLER_STATE in Include/BootInfo.h. The kernel's
; boot_info.h asserts them. SGDT and SIDT store a 2-byte limit, then the base.
%define SAVE_CR0            0
%define SAVE_CR3            8
%define SAVE_CR4            16
%define SAVE_GDTR           24
%define SAVE_IDTR           40
%define SAVE_FS_BASE        56
%define SAVE_GS_BASE        64
%define SAVE_CS             72
%define SAVE_SS             74
%define SAVE_DS             76
%define SAVE_ES             78
%define SAVE_FS             80
%define SAVE_GS             82
%define SAVE_TR             84
%define SAVE_LDTR           86
%define SAVE_RESUME_RIP     88
%define SAVE_RESUME_RSP     96
%define SAVE_SIZE           104

; The full 64-bit bases, which loading a selector into FS or GS can't set.
; SDM Vol. 3A, "Segment Loading Instructions in IA-32e Mode"
%define MSR_IA32_FS_BASE        0xC0000100
%define MSR_IA32_GS_BASE        0xC0000101

; EnterKernel (Cr3 rcx, Entry rdx, StackTop r8, BootInfo r9), Microsoft x64 ABI.
; Calls Entry (BootInfo rdi, save area rsi), System V. rbx = save area, r12 = Cr3,
; r13 = Entry. This code is identity-mapped, so it survives the CR3 switch.
global ASM_PFX(EnterKernel)
ASM_PFX(EnterKernel):
    push    rbx
    push    rbp
    push    rdi
    push    rsi
    push    r12
    push    r13
    push    r14
    push    r15
    pushfq
    cli                                 ; the kernel runs with interrupts off
    cld                                 ; System V wants DF = 0 at the call

    sub     rsp, SAVE_SIZE
    mov     rbx, rsp
    mov     r12, rcx
    mov     r13, rdx

    mov     rax, cr0
    mov     [rbx + SAVE_CR0], rax
    mov     rax, cr3
    mov     [rbx + SAVE_CR3], rax
    mov     rax, cr4
    mov     [rbx + SAVE_CR4], rax
    sgdt    [rbx + SAVE_GDTR]
    sidt    [rbx + SAVE_IDTR]
    mov     [rbx + SAVE_CS], cs
    mov     [rbx + SAVE_SS], ss
    mov     [rbx + SAVE_DS], ds
    mov     [rbx + SAVE_ES], es
    mov     [rbx + SAVE_FS], fs
    mov     [rbx + SAVE_GS], gs
    str     word [rbx + SAVE_TR]
    sldt    word [rbx + SAVE_LDTR]

    mov     ecx, MSR_IA32_FS_BASE
    rdmsr                               ; edx:eax = MSR[ecx]
    mov     [rbx + SAVE_FS_BASE], eax
    mov     [rbx + SAVE_FS_BASE + 4], edx
    mov     ecx, MSR_IA32_GS_BASE
    rdmsr
    mov     [rbx + SAVE_GS_BASE], eax
    mov     [rbx + SAVE_GS_BASE + 4], edx

    lea     rax, [.GuestResume]
    mov     [rbx + SAVE_RESUME_RIP], rax
    lea     rax, [rbx + SAVE_SIZE]      ; the RFLAGS pushed above
    mov     [rbx + SAVE_RESUME_RSP], rax

    mov     cr3, r12
    mov     rsp, r8
    and     rsp, -16                    ; the call leaves RSP + 8 16-byte aligned
    mov     rdi, r9
    mov     rsi, rbx
    call    r13

    ; The kernel never returns. If it did, its stack and page tables are still
    ; loaded and nothing here could undo that.
.KernelReturned:
    cli
    hlt
    jmp     .KernelReturned

    ; Guest 0 starts here, on the firmware's stack. Interrupts come back with the
    ; caller's RFLAGS.
.GuestResume:
    popfq
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rsi
    pop     rdi
    pop     rbp
    pop     rbx
    ret
