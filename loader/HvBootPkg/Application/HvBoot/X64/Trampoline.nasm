;------------------------------------------------------------------------------
;
; Calls the kernel on the processor that runs it, on the kernel's page tables
; and stack, and returns to the firmware with the firmware's state back in
; place. The boot processor and every application processor enter here.
;
;------------------------------------------------------------------------------

    DEFAULT REL
    SECTION .text

;
; Where EnterKernel() keeps the firmware's state, at the bottom of its own
; frame on the firmware stack. Descriptor-table registers are a 2-byte limit
; followed by an 8-byte base (SGDT, SIDT).
;
%define SAVE_CR3            0
%define SAVE_GDTR           8
%define SAVE_IDTR           24
%define SAVE_FS_BASE        40
%define SAVE_GS_BASE        48
%define SAVE_KERNEL_GS_BASE 56
%define SAVE_CS             64
%define SAVE_SS             66
%define SAVE_DS             68
%define SAVE_ES             70
%define SAVE_FS             72
%define SAVE_GS             74
%define SAVE_TR             76
%define SAVE_SIZE           80

;
; Segment base MSRs. Loading FS or GS with a selector sets only the low 32
; bits of its base; these hold all 64 (SDM Vol. 3A, "Segment Loading
; Instructions in IA-32e Mode"; indices from SDM Vol. 4, "Model-Specific
; Registers (MSRs)").
;
%define MSR_IA32_FS_BASE        0xC0000100
%define MSR_IA32_GS_BASE        0xC0000101
%define MSR_IA32_KERNEL_GS_BASE 0xC0000102

;
; A TSS descriptor's type is in byte 5, bits 3:0: 9 for an available 64-bit
; TSS, 11 for a busy one. LTR sets the busy bit, type bit 1, and raises #GP if
; it is already set (SDM Vol. 3A, "TSS Descriptor" and "Task Register").
;
%define TSS_DESC_TYPE_BYTE      5
%define TSS_DESC_TYPE_BUSY      0x02
%define SELECTOR_INDEX_MASK     0xFFF8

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
; ABI: BootInfo in rdi. This code runs from identity-mapped memory, which the
; firmware's page tables and the loader's both map, so it keeps running
; across both CR3 switches. So does the firmware stack, where the save area
; sits.
;
; Register use:
;   rbx  the save area for the whole call. System V and Microsoft both have
;        it callee-saved, so it survives the kernel, which returns it intact.
;   r12  Cr3, r13 Entry, until the call. RDMSR overwrites rcx and rdx.
;   rax, rcx, rdx  scratch for the MSR accesses and selector loads.
;
; The Microsoft ABI also has XMM6-XMM15 callee-saved. The kernel never touches
; them: it builds with -mgeneral-regs-only.
;
; CR0 and CR4 are not restored. The kernel sets CR4.VMXE and the VMX-fixed CR0
; bits, and they can't change in VMX operation (SDM Vol. 3C, "Restrictions on
; VMX Operation").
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

    mov     rax, cr3
    mov     [rbx + SAVE_CR3], rax
    sgdt    [rbx + SAVE_GDTR]
    sidt    [rbx + SAVE_IDTR]
    mov     [rbx + SAVE_CS], cs
    mov     [rbx + SAVE_SS], ss
    mov     [rbx + SAVE_DS], ds
    mov     [rbx + SAVE_ES], es
    mov     [rbx + SAVE_FS], fs
    mov     [rbx + SAVE_GS], gs
    str     word [rbx + SAVE_TR]

    mov     ecx, MSR_IA32_FS_BASE
    rdmsr                               ; edx:eax = MSR[ecx]
    mov     [rbx + SAVE_FS_BASE], eax
    mov     [rbx + SAVE_FS_BASE + 4], edx
    mov     ecx, MSR_IA32_GS_BASE
    rdmsr
    mov     [rbx + SAVE_GS_BASE], eax
    mov     [rbx + SAVE_GS_BASE + 4], edx
    mov     ecx, MSR_IA32_KERNEL_GS_BASE
    rdmsr
    mov     [rbx + SAVE_KERNEL_GS_BASE], eax
    mov     [rbx + SAVE_KERNEL_GS_BASE + 4], edx

    mov     cr3, r12
    mov     rsp, r8
    and     rsp, -16                    ; the call leaves RSP + 8 16-byte aligned
    mov     rdi, r9
    call    r13

    ;
    ; Back from the kernel, on its stack and on the loader's CR3, which the
    ; kernel loaded again before it returned. Its GDT, IDT, TR and GS base are
    ; still loaded. The GDT goes first, since every selector load below reads
    ; it, and the IDT right after it. The two must come from the same owner:
    ; the kernel's gates name its code selector, 0x08, which is a data segment
    ; in EDK2's DXE GDT, so an NMI between the two loads would raise #GP in
    ; delivery, then #DF, then a triple fault. The firmware's handlers are
    ; identity-mapped, so they run on the loader's CR3 too. A far return
    ; reloads CS.
    ;
    lgdt    [rbx + SAVE_GDTR]
    lidt    [rbx + SAVE_IDTR]
    movzx   eax, word [rbx + SAVE_CS]
    push    rax
    lea     rax, [.CsLoaded]
    push    rax
    retfq
.CsLoaded:
    mov     ss, [rbx + SAVE_SS]
    mov     ds, [rbx + SAVE_DS]
    mov     es, [rbx + SAVE_ES]
    mov     fs, [rbx + SAVE_FS]
    mov     gs, [rbx + SAVE_GS]

    ;
    ; TR is this processor's own, loaded from the firmware GDT, so its
    ; descriptor there is busy from that load; clearing the bit lets LTR load
    ; it again. EDK2 gives each processor that has a TR its own descriptor
    ; (MpInitLib's RestoreVolatileRegisters()).
    ;
    ; A TR of 0 stays the kernel's: no selector load makes TR null again. That
    ; is harmless. Firmware that runs with TR = 0 has no IST gates, which would
    ; fault without a TSS, and stays at ring 0, so nothing reads the TSS.
    ;
    movzx   eax, word [rbx + SAVE_TR]
    test    eax, eax
    jz      .TrDone
    mov     rdx, [rbx + SAVE_GDTR + 2]
    mov     ecx, eax
    and     ecx, SELECTOR_INDEX_MASK
    and     byte [rdx + rcx + TSS_DESC_TYPE_BYTE], ~TSS_DESC_TYPE_BUSY
    ltr     ax
.TrDone:

    ;
    ; The base MSRs go after the FS and GS loads, which overwrote the bases.
    ;
    mov     ecx, MSR_IA32_FS_BASE
    mov     eax, [rbx + SAVE_FS_BASE]
    mov     edx, [rbx + SAVE_FS_BASE + 4]
    wrmsr                               ; MSR[ecx] = edx:eax
    mov     ecx, MSR_IA32_GS_BASE
    mov     eax, [rbx + SAVE_GS_BASE]
    mov     edx, [rbx + SAVE_GS_BASE + 4]
    wrmsr
    mov     ecx, MSR_IA32_KERNEL_GS_BASE
    mov     eax, [rbx + SAVE_KERNEL_GS_BASE]
    mov     edx, [rbx + SAVE_KERNEL_GS_BASE + 4]
    wrmsr

    mov     rax, [rbx + SAVE_CR3]
    mov     cr3, rax
    lea     rsp, [rbx + SAVE_SIZE]
    popfq                               ; interrupts as the caller had them
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rsi
    pop     rdi
    pop     rbp
    pop     rbx
    ret
