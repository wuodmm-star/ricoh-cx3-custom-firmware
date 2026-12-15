    .section .hdr, "ax"
    .long 0x46445431, 2, 0, 0, 0, 0, boot_init, boot_pass, boot_bg, boot_merge
    .text
    .global fw3
    .balign 4
fw3:
    push r14
    mv   r4, r1
    mv   r5, r2
    mv   r6, r3
    jl   r0
    .balign 4
    pop  r14
    jmp  r14
