/* module header (filled in by pack.py: size, bss, sums) */
    .section .hdr, "ax"
    .long 0x46445431, 1, 0, 0, 0, 0, mod_init, mod_pass
