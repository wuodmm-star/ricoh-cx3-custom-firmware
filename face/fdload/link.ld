MEMORY { C1 (rwx) : ORIGIN = 0x2011e918, LENGTH = 2052
         C4 (r)   : ORIGIN = 0x201e7404, LENGTH = 1100 }
ENTRY(merge_stub)
SECTIONS {
  .text : { stubs.o(.text) *(.text*) } > C1
  .bss  : { *(.bss*) *(COMMON) . = ALIGN(4); } > C1
  .ro   : { *(.rodata*) } > C4
  /DISCARD/ : { *(.comment) *(.note*) }
}
