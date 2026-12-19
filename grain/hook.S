/* hook: runs the grain kernel on a freshly developed still, then continues with the stock screennail resize.

   Site: FUN_2021ea8c, 0x2021eac4/0x2021eac8 "seth/or3 r0 = FUN_202174a8; mv r4,r8; jl r0" now loads gr_hook.
   Entry: R4 = R8 = img (still image struct), R14 = return into FUN_2021ea8c.  The frame at *(img+0x100)
   is final (developed, date imprinted, aspect-cropped); screennail, thumbnail and JPEG come later.
   (Static analysis: grain/re/REPORT.txt.)

   Runs the kernel only when
     - img+0xd == 0 (single shot) and scene img+0x6f not in {9, 0x13, 0x14, 0x15, 0x16, 5},
     - img+7 == 0 (no RAW: the DNG noise reduction of the JPEG task shares the NR buffer and ignores a
       timed-out semaphore),
     - frame base img+0x100 and NR buffer img+0xe4 are 0x8... (uncached work area) addresses and the window
       lies inside the frame: base >= img+0x104 and (base - img+0x104) + (h-1) pitch + 2 w <= H43 pitch,
     - not (img+0x61 != 0 and aspect img+6 == 3)  (special 1:1 encoder pitch),
     - the selected film row (as GETROW of the film list: sysinfo+0x1b2 checked against ROWCODE, else the
       code -> row table C2R) has a non-zero entry in fx_by_row (grain << 4 | vignette),
     - the NR work buffer (img+0xe4, size img+0xe8) holds the 21248-byte scratch and its semaphore
       (FUN_20228fc0(3000) == 0) is free.
   Around the kernel the task priority drops to 60 like the stock CPU-heavy step in FUN_2021d5f8.
   Always ends with FUN_202174a8(img) as a tail jump (R8..R14 as on entry).                          */
    .equ FW_RESIZE,  0x202174a8
    .equ FW_WIDTH,   0x20233738
    .equ FW_HEIGHT,  0x2023375c
    .equ FW_NRTAKE,  0x20228fc0
    .equ FW_NRGIVE,  0x20228fdc
    .equ FW_GETPRI,  0x200e31c8
    .equ FW_PRIFB,   0x20218d0c
    .equ FW_TASKID,  0x200e39e0
    .equ FW_SETPRI,  0x200e3158
    .equ FW_MS,      0x200e39b0
    .equ SYSPTR,     0x20138a44
    .equ C2R,        0x203f9944
    .equ ALIAS,      0x6000          /* uncached 0x8... - 0x60000000 = cached */
    .equ SCRATCH,    21248
    .include "hook_cfg.inc"

    .macro CALL fn
    seth r0, #high(\fn)
    or3  r0, r0, #low(\fn)
    jl   r0
    .endm

    .text
    .global gr_hook
    .fillinsn
    .balign 4
gr_hook:
    push r8
    push r9
    push r10
    push r11
    push r14
    addi sp, #-32                   /* job [0..27], old priority [28] */
    mv   r8, r4
    ldub r0, @(0xd,r8)
    bnez r0, out
    ldub r0, @(7,r8)                /* RAW + JPEG */
    bnez r0, out
    ldub r0, @(0x6f,r8)
    seth r1, #high(badscene)
    or3  r1, r1, #low(badscene)
    ldi  r2, #6
    .fillinsn
1:  ldub r3, @r1
    beq  r0, r3, out
    addi r1, #1
    addi r2, #-1
    bnez r2, 1b
    ldub r0, @(0x61,r8)
    beqz r0, 2f
    ldub r0, @(6,r8)
    ldi  r1, #3
    beq  r0, r1, out
    .fillinsn
2:  seth r1, #high(SYSPTR)          /* film row */
    or3  r1, r1, #low(SYSPTR)
    ld   r1, @r1
    ldub r2, @(0x1b2,r1)
    ldub r3, @(0x1ae,r1)
    add3 r0, r2, #-1
    cmpui r0, #NROWS
    bnc  3f
    seth r0, #high(ROWCODE)
    or3  r0, r0, #low(ROWCODE)
    add  r0, r2
    ldub r0, @r0
    beq  r0, r3, 4f
    .fillinsn
3:  mv   r2, r3                     /* not the list's row: code -> row (C2R[code < 10 ? code : 0]) */
    cmpui r3, #10
    bc   5f
    ldi  r2, #0
    .fillinsn
5:  seth r0, #high(C2R)
    or3  r0, r0, #low(C2R)
    add  r0, r2
    ldub r2, @r0
    .fillinsn
4:  cmpui r2, #NROWS+1
    bnc  out
    seth r0, #high(fx_by_row)
    or3  r0, r0, #low(fx_by_row)
    add  r0, r2
    ldub r9, @r0
    beqz r9, out
    ldub r4, @(5,r8)                /* window as the encoder sees it */
    ldub r5, @(6,r8)
    CALL FW_WIDTH
    mv   r10, r0
    ldub r4, @(5,r8)
    ldub r5, @(6,r8)
    CALL FW_HEIGHT
    mv   r11, r0
    ld   r1, @(0x100,r8)            /* frame base and NR buffer in the 0x8... work area */
    mv   r0, r1
    srli r0, #28
    ldi  r2, #8
    bne  r0, r2, out
    ld   r0, @(0xe4,r8)
    srli r0, #28
    bne  r0, r2, out
    ld   r2, @(0x104,r8)            /* window inside the 4:3 frame */
    cmpu r1, r2
    bc   out
    sub  r1, r2
    lduh r3, @(0x108,r8)
    mv   r2, r11
    addi r2, #-1
    mul  r2, r3
    add  r1, r2
    add  r1, r10
    add  r1, r10
    lduh r0, @(0x10c,r8)
    mul  r0, r3
    cmpu r0, r1
    bc   out
    ld   r0, @(0xe8,r8)
    ld24 r1, #SCRATCH
    cmpu r0, r1
    bc   out
    ld24 r4, #3000
    CALL FW_NRTAKE
    bnez r0, out
    ldi  r4, #0                     /* priority 60 (stock pattern, FUN_2021d5f8) */
    CALL FW_GETPRI
    bgez r0, 6f
    CALL FW_PRIFB
    add3 r0, r0, #-3
    .fillinsn
6:  st   r0, @(28,sp)
    CALL FW_TASKID
    mv   r4, r0
    ldi  r5, #60
    CALL FW_SETPRI
    ld   r0, @(0x100,r8)            /* job */
    st   r0, @sp
    lduh r0, @(0x108,r8)
    st   r0, @(4,sp)
    st   r10, @(8,sp)
    st   r11, @(12,sp)
    ld   r0, @(0xe4,r8)
    seth r1, #ALIAS
    sub  r0, r1
    st   r0, @(16,sp)
    CALL FW_MS
    xor  r0, r8
    st   r0, @(20,sp)
    mv   r0, r9
    srli r0, #4
    stb  r0, @(24,sp)
    and3 r0, r9, #15
    stb  r0, @(25,sp)
    mv   r4, sp
    CALL grain_run
    CALL FW_TASKID
    mv   r4, r0
    ld   r5, @(28,sp)
    CALL FW_SETPRI
    CALL FW_NRGIVE
    .fillinsn
out:
    mv   r4, r8
    addi sp, #32
    pop  r14
    pop  r11
    pop  r10
    pop  r9
    pop  r8
    seth r0, #high(FW_RESIZE)
    or3  r0, r0, #low(FW_RESIZE)
    jmp  r0

    .section .rodata
badscene:
    .byte 9, 0x13, 0x14, 0x15, 0x16, 5
