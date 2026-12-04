bits 64
section .text

global reload_gdt, load_tss

; void reload_gdt(gdt_ptr_t *gdt_ptr, uint16_t code_selector, uint16_t data_selector);
reload_gdt:
    lgdt [rdi]            ; Load the GDT from the pointer in RDI

    ; Update segment registers
    mov ax, dx
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax            ; Reload stack segment

    mov rax, rsi
    push rax

    lea rax, [rel .flush]
    push rax
    retfq 

.flush:
    ret

; void load_tss(uint16_t tss_selector);
load_tss:
    mov ax, di
    ltr ax
    ret
