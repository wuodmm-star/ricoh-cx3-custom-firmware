/* fake firmware entry points for the hook test.  Each entry (at its real address) jumps to a handler;
   handlers clobber r1..r7 like real code may, return in r0, and log into `rec`. */
    .macro ENTRY name, addr
    .section .f_\name, "ax"
    .global f_\name
f_\name:
    seth r0, #high(h_\name)
    or3  r0, r0, #low(h_\name)
    jmp  r0
    .endm
    ENTRY resize
    ENTRY width
    ENTRY height
    ENTRY take
    ENTRY give
    ENTRY getpri
    ENTRY prifb
    ENTRY taskid
    ENTRY setpri
    ENTRY ms

    .macro CLOB
    ldi  r1, #-1
    ldi  r2, #-1
    ldi  r3, #-1
    ldi  r4, #-1
    ldi  r5, #-1
    ldi  r6, #-1
    ldi  r7, #-1
    .endm
    .macro RECP reg  /* rec pointer */
    seth \reg, #high(rec)
    or3  \reg, \reg, #low(rec)
    .endm

    .text
    .global rec, call_hook
    /* rec: 0 resize count, 4 resize r4, 8..28 resize r8..r13, 32 take count, 36 take arg, 40 give count,
       44 setpri count, 48..63 setpri (task, pri) x2, 64 width args (r4 << 8 | r5), 68 fake w, 72 fake h,
       76 take result, 80 getpri result, 84 order log (one char per call), 100 log length */
    .fillinsn
    .balign 4
h_resize:
    RECP r0
    ld   r1, @r0
    addi r1, #1
    st   r1, @r0
    st   r4, @(4,r0)
    st   r8, @(8,r0)
    st   r9, @(12,r0)
    st   r10, @(16,r0)
    st   r11, @(20,r0)
    st   r12, @(24,r0)
    st   r13, @(28,r0)
    ldi  r1, #'R'
    push r14
    bl   logc
    pop  r14
    CLOB
    ldi  r0, #0x55
    jmp  r14
    .fillinsn
h_width:
    RECP r0
    mv   r1, r4
    slli r1, #8
    or   r1, r5
    st   r1, @(64,r0)
    ld   r2, @(68,r0)
    push r2
    ldi  r1, #'W'
    push r14
    bl   logc
    pop  r14
    CLOB
    pop  r0
    jmp  r14
    .fillinsn
h_height:
    RECP r0
    ld   r2, @(72,r0)
    push r2
    ldi  r1, #'H'
    push r14
    bl   logc
    pop  r14
    CLOB
    pop  r0
    jmp  r14
    .fillinsn
h_take:
    RECP r0
    ld   r1, @(32,r0)
    addi r1, #1
    st   r1, @(32,r0)
    st   r4, @(36,r0)
    ld   r2, @(76,r0)
    push r2
    ldi  r1, #'T'
    push r14
    bl   logc
    pop  r14
    CLOB
    pop  r0
    jmp  r14
    .fillinsn
h_give:
    RECP r0
    ld   r1, @(40,r0)
    addi r1, #1
    st   r1, @(40,r0)
    ldi  r1, #'G'
    push r14
    bl   logc
    pop  r14
    CLOB
    ldi  r0, #0
    jmp  r14
    .fillinsn
h_getpri:
    RECP r0
    ld   r2, @(80,r0)
    push r2
    ldi  r1, #'p'
    push r14
    bl   logc
    pop  r14
    CLOB
    pop  r0
    jmp  r14
    .fillinsn
h_prifb:
    ldi  r1, #'f'
    push r14
    bl   logc
    pop  r14
    CLOB
    ldi  r0, #33
    jmp  r14
    .fillinsn
h_taskid:
    ldi  r1, #'i'
    push r14
    bl   logc
    pop  r14
    CLOB
    ldi  r0, #0x1b
    jmp  r14
    .fillinsn
h_setpri:
    RECP r0
    ld   r1, @(44,r0)
    mv   r2, r1
    addi r1, #1
    st   r1, @(44,r0)
    cmpui r2, #2
    bnc  1f
    slli r2, #3
    add  r2, r0
    st   r4, @(48,r2)
    st   r5, @(52,r2)
    .fillinsn
1:  ldi  r1, #'S'
    push r14
    bl   logc
    pop  r14
    CLOB
    ldi  r0, #0
    jmp  r14
    .fillinsn
h_ms:
    ldi  r1, #'m'
    push r14
    bl   logc
    pop  r14
    CLOB
    ld24 r0, #1000
    jmp  r14
    /* logc(char r1): append to rec+84 (max 16); keeps r4..r14 except r14 restored by caller pattern */
    .fillinsn
logc:
    RECP r2
    ld   r3, @(100,r2)
    cmpui r3, #16
    bnc  2f
    add  r2, r3
    stb  r1, @(84,r2)
    RECP r2
    addi r3, #1
    st   r3, @(100,r2)
    .fillinsn
2:  jmp  r14

    /* call_hook(img r0, out[8] r1): like FUN_2021ea8c: r4 = r8 = img, r9..r13 known, jl hook */
    .fillinsn
    .balign 4
call_hook:
    push r14
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r1
    mv   r4, r0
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
    seth r0, #high(0x2011be58)
    or3  r0, r0, #low(0x2011be58)
    jl   r0
    seth r2, #high(sp_before)
    or3  r2, r2, #low(sp_before)
    ld   r2, @r2
    sub  r2, sp
    pop  r1
    st   r0, @r1
    st   r8, @(4,r1)
    st   r9, @(8,r1)
    st   r10, @(12,r1)
    st   r11, @(16,r1)
    st   r12, @(20,r1)
    st   r13, @(24,r1)
    st   r2, @(28,r1)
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
rec:       .space 104
sp_before: .word 0

    .section .sysptr, "aw"
    .word sysinfo
