/* unreferenced stock function FUN_20295888 (cave 0x20295888, 1292 bytes; recmsg/NOTES.txt 5.2) */
MEMORY { C1 (rwx) : ORIGIN = 0x20295888, LENGTH = 1292 }
ENTRY(rec80)
SECTIONS { .text : { *(.text*) } > C1  /DISCARD/ : { *(.comment) *(.note*) *(.data*) *(.bss*) } }
