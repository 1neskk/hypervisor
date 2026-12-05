;------------------------------------------------------------------------------
;
; Switches to the kernel's page tables and stack, then jumps to its entry.
;
;------------------------------------------------------------------------------

    DEFAULT REL
    SECTION .text

;------------------------------------------------------------------------------
; VOID
; EFIAPI
; JumpToKernel (
;   IN UINT64  Cr3,         // rcx
;   IN UINT64  Entry,       // rdx
;   IN UINT64  StackTop,    // r8, 16-byte aligned
;   IN UINT64  BootInfo     // r9
;   );
;
; The kernel entry is System V: BootInfo goes in rdi. This code runs from
; identity-mapped memory, so it keeps executing after the CR3 switch.
;------------------------------------------------------------------------------
global ASM_PFX(JumpToKernel)
ASM_PFX(JumpToKernel):
    cli
    mov     cr3, rcx
    mov     rsp, r8
    mov     rdi, r9
    xor     ebp, ebp
    push    rbp                 ; fake return address: RSP + 8 is 16-byte aligned at entry
    jmp     rdx
