/* fake FUN_20280bc0: stores the "metered face luminance" from fake_L into the three places the real one does,
   and clobbers r1..r3 like a real C function may.  Placed at 0x20280bc0. */
    .section .fw_spot, "ax"
    .global fw_spot
fw_spot:
    seth r1, #high(fake_L)
    or3  r1, r1, #low(fake_L)
    lduh r0, @r1
    seth r1, #high(0x20138a34)
    or3  r1, r1, #low(0x20138a34)
    ld   r1, @r1
    add3 r2, r1, #0x1dce
    sth  r0, @r2
    add3 r2, r1, #0x1dd0
    sth  r0, @r2
    seth r2, #high(0x206b7424)
    or3  r2, r2, #low(0x206b7424)
    sth  r0, @r2
    ldi  r3, #-1
    jmp  r14

/* call faceev with r4..r13 = 0x40404040 + n and a known accumulator; store r4..r13 and acc after */
    .text
    .global call_faceev
call_faceev:                     /* GCC ABI: r0 = u32 out[12] */
    push r14
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r0
    seth r4, #0x4040
    or3  r4, r4, #0x4004
    addi r4, #0
    mv   r5, r4
    addi r5, #1
    mv   r6, r5
    addi r6, #1
    mv   r7, r6
    addi r7, #1
    mv   r8, r7
    addi r8, #1
    mv   r9, r8
    addi r9, #1
    mv   r10, r9
    addi r10, #1
    mv   r11, r10
    addi r11, #1
    mv   r12, r11
    addi r12, #1
    mv   r13, r12
    addi r13, #1
    seth r0, #0x0034
    or3  r0, r0, #0x5678
    mvtachi r0
    seth r0, #0x9abc
    or3  r0, r0, #0xdef0
    mvtaclo r0
    seth r0, #high(0x2011f0a0)
    or3  r0, r0, #low(0x2011f0a0)
    jl   r0
    pop  r0
    st   r4, @r0
    st   r5, @(4,r0)
    st   r6, @(8,r0)
    st   r7, @(12,r0)
    st   r8, @(16,r0)
    st   r9, @(20,r0)
    st   r10, @(24,r0)
    st   r11, @(28,r0)
    st   r12, @(32,r0)
    st   r13, @(36,r0)
    mvfachi r1
    st   r1, @(40,r0)
    mvfaclo r1
    st   r1, @(44,r0)
    pop  r13
    pop  r12
    pop  r11
    pop  r10
    pop  r9
    pop  r8
    pop  r14
    jmp  r14
