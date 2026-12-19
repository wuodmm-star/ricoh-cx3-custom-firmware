/* trampolines at firmware entry points: firmware ABI (R4..R7, 5th arg @sp) -> gcc (R0..R3, 5th arg @sp) */
    .macro TR sec, fn
    .section \sec, "ax"
    mv   r0, r4
    mv   r1, r5
    mv   r2, r6
    mv   r3, r7
    seth r7, #high(\fn)
    or3  r7, r7, #low(\fn)
    jmp  r7
    nop
    .endm
    TR .fw_clock, fk_clock
    TR .fw_open, fk_open
    TR .fw_close, fk_close
    TR .fw_read, fk_read
    TR .fw_write, fk_write
    TR .fw_create, fk_create
    TR .fw_wait, fk_wait
    TR .fw_flgclr, fk_flgclr
    TR .fw_req, fk_req
    TR .fw_done, fk_done
    TR .fw_info, fk_info
    TR .fw_hwst, fk_hwst
    TR .fw_hwloop, fk_hwloop
    TR .fw_cb, fk_cb
    TR .fw_stock, fk_stock
    TR .fw_orient, fk_orient
    TR .fw_delete, fk_delete

/* callfw1(fn, a): call a firmware-ABI function with R4 = a */
    .text
    .global callfw1, acc_set, acc_hi, acc_lo, sim_unlink
    .balign 4
callfw1:
    push r14
    mv   r4, r1
    jl   r0
    pop  r14
    jmp  r14
    nop
acc_set:
    mvtachi r0
    mvtaclo r1
    jmp  r14
    nop
acc_hi:
    mvfachi r0
    jmp  r14
acc_lo:
    mvfaclo r0
    jmp  r14

/* sim_unlink(path): newlib syscall 7 */
    .text
    .balign 4
sim_unlink:
    mv   r1, r0
    ldi  r0, #7
    trap #0
    jmp  lr
    nop
