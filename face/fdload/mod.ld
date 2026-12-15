ENTRY(mod_init)
SECTIONS {
  . = 0x22ec9c00;
  .hdr  : { modhdr.o(.hdr) }
  .text : { *(.text*) *(.rodata*) *(.data*) . = ALIGN(4); }
  .bss  : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; }
  /DISCARD/ : { *(.comment) *(.note*) }
}
