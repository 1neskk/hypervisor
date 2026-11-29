ENTRY(kmain)
SECTIONS {
  . = 0xFFFFFFFF80000000;
  .text   : { *(.text*) }
  .rodata : ALIGN(4096) { *(.rodata*) }
  .data   : ALIGN(4096) { *(.data*) }
  .bss    : ALIGN(4096) { *(COMMON) *(.bss*) }
  /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) }
}