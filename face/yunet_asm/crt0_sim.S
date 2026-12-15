    .text
    .global _start
_start:
    seth  sp, #high(_stack_top)
    or3   sp, sp, #low(_stack_top)
    bl    main
    mv    r1, r0
    ldi   r0, #1
    trap  #0
1:  bra   1b
    .global sim_write
sim_write:
    mv    r3, r2
    mv    r2, r1
    mv    r1, r0
    ldi   r0, #5
    trap  #0
    jmp   lr
    .section .bss
    .balign 8
    .space 65536
_stack_top:
    .text
    .global sim_open, sim_read, sim_close
sim_open:   /* (path, flags, mode) */
    mv r3, r2
    mv r2, r1
    mv r1, r0
    ldi r0, #2
    trap #0
    jmp lr
sim_read:
    mv r3, r2
    mv r2, r1
    mv r1, r0
    ldi r0, #4
    trap #0
    jmp lr
sim_close:
    mv r1, r0
    ldi r0, #3
    trap #0
    jmp lr
