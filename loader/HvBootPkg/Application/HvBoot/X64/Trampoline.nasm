;------------------------------------------------------------------------------
;
; Calls the kernel on the processor that runs it, on the kernel's page tables
; and stack. The kernel never returns here: it resumes the caller as guest 0,
; at .GuestResume below, with the firmware's state loaded by VM entry. The
; boot processor and every application processor enter here.
;
;------------------------------------------------------------------------------

    DEFAULT REL
    SECTION .text

;
; Where EnterKernel() keeps the firmware's state, at the bottom of its own
; frame on the firmware stack: BOOT_CALLER_STATE in Include/BootInfo.h, and
; boot_caller_state_t in the kernel's boot_info.h, which asserts these
; offsets. Descriptor-table registers are a 2-byte limit followed by an 8-byte
; base (SGDT, SIDT).
;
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

;
; Segment base MSRs. Loading FS or GS with a selector sets only the low 32
; bits of its base; these hold all 64 (SDM Vol. 3A, "Segment Loading
; Instructions in IA-32e Mode"; indices from SDM Vol. 4, "Model-Specific
; Registers (MSRs)").
;
%define MSR_IA32_FS_BASE        0xC0000100
%define MSR_IA32_GS_BASE        0xC0000101

;------------------------------------------------------------------------------
; VOID
; EFIAPI
; EnterKernel (
;   IN UINT64  Cr3,         // rcx: the loader's page tables (Paging.c)
;   IN UINT64  Entry,       // rdx: kmain, virtual
;   IN UINT64  StackTop,    // r8:  top of the kernel stack, through the HHDM
;   IN UINT64  BootInfo     // r9:  BOOT_INFO, through the HHDM
;   );
;
; Called with the Microsoft x64 ABI, it calls the kernel with the System V
; ABI: BootInfo in rdi, the save area's address in rsi. This code runs from
; identity-mapped memory, which the firmware's page tables and the loader's
; both map, so it keeps running across the CR3 switch, and the save area's
; virtual address is its physical address.
;
; The kernel never returns. Guest 0 starts at .GuestResume with RSP at the
; RFLAGS this function pushed, and with the firmware's CR3, GDT, IDT,
; selectors, TR, LDTR and FS and GS bases back in place: VM entry loaded them
; from the save area. The kernel leaves IA32_KERNEL_GS_BASE alone and never
; uses x87 or SIMD registers, so those are still the caller's. The VMM keeps
; CR0.NE and CR4.VMXE set underneath, and guest reads of CR0 and CR4 see the
; firmware's values.
;
; Register use:
;   rbx  the save area
;   r12  Cr3, r13 Entry, until the call. RDMSR overwrites rcx and rdx.
;   rax, rcx, rdx  scratch for the MSR reads.
;------------------------------------------------------------------------------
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

    ;
    ; The kernel never returns. If it did, its stack and page tables are
    ; still loaded and nothing here could undo that.
    ;
.KernelReturned:
    cli
    hlt
    jmp     .KernelReturned

    ;
    ; Guest 0 starts here, in VMX non-root operation, on the firmware's
    ; stack. Interrupts come back with the caller's RFLAGS.
    ;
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
