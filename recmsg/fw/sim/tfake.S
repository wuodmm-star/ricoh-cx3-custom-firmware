/* Fakes for the rec80 simulator test.
   fw_fill  at 0x20300420: FUN_20300420(layer r4, u16 rect[4] r5, colour r6) fills the fake layer-3 plane
            0x20858000 (stride 640) like the real one; counts calls, records a wrong layer; clobbers r0..r7.
   fw_show  at 0x202f3df8: FUN_202f3df8(r4, r5, r6) records its arguments and the call count; clobbers r0..r7.
   call_rec80(u32 r8val, u32 *out): enters rec80 the way FUN_204043fc does (r4=3 r5=0 r6=0, r8 = msg*8,
            JL from a caller), with r9..r13 = known values; stores r8..r13 and sp delta afterwards. */
    .section .fw_fill, "ax"
    .global fw_fill
fw_fill:
    seth r0, #high(fill_calls)
    or3  r0, r0, #low(fill_calls)
    ld   r1, @r0
    addi r1, #1
    st   r1, @r0
    ldi  r0, #3
    beq  r4, r0, 1f
    seth r0, #high(bad_layer)
    or3  r0, r0, #low(bad_layer)
    st   r4, @r0
    .fillinsn
1:  lduh r0, @r5                    /* x */
    add3 r1, r5, #2
    lduh r1, @r1                    /* y */
    add3 r2, r5, #4
    lduh r2, @r2                    /* w */
    add3 r3, r5, #6
    lduh r3, @r3                    /* h */
    ldi  r7, #640
    mul  r1, r7
    add  r1, r0
    seth r0, #0x2085
    or3  r0, r0, #0x8000
    add  r1, r0                     /* r1 = row start */
    beqz r3, 4f
    .fillinsn
2:  mv   r0, r1
    mv   r4, r2
    beqz r4, 3f
    .fillinsn
5:  stb  r6, @r0
    addi r0, #1
    addi r4, #-1
    bnez r4, 5b
    .fillinsn
3:  add  r1, r7
    addi r3, #-1
    bnez r3, 2b
    .fillinsn
4:  ldi  r0, #-1
    ldi  r1, #-1
    ldi  r2, #-1
    ldi  r3, #-1
    ldi  r4, #-1
    ldi  r5, #-1
    ldi  r6, #-1
    ldi  r7, #-1
    jmp  r14

    .section .fw_show, "ax"
    .global fw_show
fw_show:
    seth r0, #high(show_args)
    or3  r0, r0, #low(show_args)
    st   r4, @r0
    st   r5, @(4,r0)
    st   r6, @(8,r0)
    ld   r1, @(12,r0)
    addi r1, #1
    st   r1, @(12,r0)
    st   r8, @(16,r0)
    ldi  r0, #-1
    ldi  r1, #-1
    ldi  r2, #-1
    ldi  r3, #-1
    ldi  r4, #-1
    ldi  r5, #-1
    ldi  r6, #-1
    ldi  r7, #-1
    jmp  r14

    .text
    .global call_rec80, fill_calls, bad_layer, show_args
    .fillinsn
    .balign 4
call_rec80:                          /* GCC ABI: r0 = r8 value, r1 = u32 out[7] */
    push r14
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r1
    mv   r8, r0
    seth r9, #0x4040
    or3  r9, r9, #0x4009
    mv   r10, r9
    addi r10, #1
    mv   r11, r10
    addi r11, #1
    mv   r12, r11
    addi r12, #1
    mv   r13, r12
    addi r13, #1
    seth r2, #high(sp_before)
    or3  r2, r2, #low(sp_before)
    st   sp, @r2
    ldi  r4, #3
    ldi  r5, #0
    ldi  r6, #0
    seth r0, #high(0x20295888)
    or3  r0, r0, #low(0x20295888)
    jl   r0
    seth r2, #high(sp_before)
    or3  r2, r2, #low(sp_before)
    ld   r2, @r2
    sub  r2, sp                      /* 0 when rec80 left sp as it found it */
    pop  r0
    st   r8, @r0
    st   r9, @(4,r0)
    st   r10, @(8,r0)
    st   r11, @(12,r0)
    st   r12, @(16,r0)
    st   r13, @(20,r0)
    st   r2, @(24,r0)
    pop  r13
    pop  r12
    pop  r11
    pop  r10
    pop  r9
    pop  r8
    pop  r14
    jmp  r14

    .data
    .balign 4
fill_calls: .word 0
bad_layer:  .word 0
show_args:  .word 0, 0, 0, 0, 0
sp_before:  .word 0
