/* tail of the unreferenced FUN_2011e918 cave (the loader in face/fdload ends below 0x2011f0a0) */
MEMORY { C1 (rwx) : ORIGIN = 0x2011f0a0, LENGTH = 0x7c }
ENTRY(faceev)
SECTIONS { .text : { *(.text*) } > C1  /DISCARD/ : { *(.comment) *(.note*) *(.data*) *(.bss*) } }
