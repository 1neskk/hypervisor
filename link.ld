ENTRY(kmain)
SECTIONS {
  . = 0xFFFFFFFF80000000;
  __kernel_start = .;
  .text   : { *(.text*) }
  .rodata : ALIGN(4096) { *(.rodata*) }
  /* For hvboot. boot_note_t in boot_info.h. */
  .note.hvboot : { KEEP(*(.note.hvboot)) }
  .data   : ALIGN(4096) { *(.data*) }
  /* Compiler-emitted constructors (e.g. KASAN global registration), run by kmain. */
  .init_array : ALIGN(8) {
    __init_array_start = .;
    KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
    KEEP(*(.init_array))
    __init_array_end = .;
  }
  .bss    : ALIGN(4096) { *(COMMON) *(.bss*) }
  __kernel_end = .;
  /* The kernel never exits, so destructors are dropped. */
  /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) *(.fini_array*) }
}
