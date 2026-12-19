/* grain: film grain + vignette on a developed CX3 still (M32R, big-endian).  Frame = one 4:2:2 plane,
   each 32-bit word = [Y0 Y1 Cb Cr] (2 pixels).

   grain_run(job R4)   firmware ABI: R4 = argument, R0..R7 scratch, R8..R14 preserved, returns R0 = 0 done /
                       1 skipped (bad job or nothing to do).
   job: +0 frame base (word aligned) +4 pitch (bytes, multiple of 4, >= 2 w)   +8 width in pixels
        (multiple of 8, 16..8192)
        +12 height (16..8192)          +16 scratch (21248 bytes, word aligned)   +20 seed (0 -> 1)
        +24 u8 grain level 0..3     +25 u8 vignette level 0..3
   Reference model, bit exact: model.apply_yuyv.  Bytes beyond 2 w in each line are not touched.
   Y: grain + vignette;  Cb/Cr: C' = ((C g) >> 8) + 128 - (g >> 1)  (vignette, neutral stays neutral).

   scratch: +0 TILE 128x128 noise indices 0..15   +16384 G 16x256 output Y = G[n][y]
            +20480 GV 256 x u16 vignette gain (256 = 1.0)   +20992 OFFS u16 per 64-px block (<= 128)
   Cost: the word loop is ~39 instructions per 2 pixels plus 1 uncached load + store and 4 table loads;
   a 10M frame needs 2 s or more (not measured on the camera yet).  */

    .equ S_G,    16384
    .equ S_GV,   20480
    .equ S_OFFS, 20992

    /* stack locals (after 7 pushes) */
    .equ L_JOB, 0
    .equ L_S, 4
    .equ L_Y, 8
    .equ L_H, 12
    .equ L_W, 16
    .equ L_PITCH, 20
    .equ L_YP, 24
    .equ L_RNG, 32
    .equ L_REM, 36
    .equ L_OFP, 40
    .equ L_M, 44
    .equ L_V2, 48
    .equ L_TROW, 52
    .equ L_SIZE, 64

    .text
    .global grain_run
    .fillinsn
    .balign 4
grain_run:
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    addi sp, #-L_SIZE
    st   r4, @(L_JOB,sp)
    /* ---- check the job */
    ld   r0, @(8,r4)                /* w */
    ld   r1, @(12,r4)               /* h */
    and3 r2, r0, #7
    bnez r2, skip
    cmpui r0, #16
    bc   skip
    cmpui r0, #8193
    bnc  skip
    cmpui r1, #16
    bc   skip
    cmpui r1, #8193
    bnc  skip
    ld   r3, @(4,r4)                /* pitch >= 2 w */
    mv   r2, r0
    add  r2, r2
    cmpu r3, r2
    bc   skip
    ld   r2, @r4                    /* base and pitch word aligned */
    or   r2, r3
    and3 r2, r2, #3
    bnez r2, skip
    ld   r2, @(16,r4)
    and3 r2, r2, #3
    bnez r2, skip
    ldub r2, @(24,r4)
    ldub r3, @(25,r4)
    cmpui r2, #4
    bnc  skip
    cmpui r3, #4
    bnc  skip
    or   r2, r3
    beqz r2, skip
    st   r0, @(L_W,sp)
    st   r1, @(L_H,sp)
    ld   r3, @(4,r4)
    st   r3, @(L_PITCH,sp)
    ld   r2, @r4
    st   r2, @(L_YP,sp)
    ld   r10, @(16,r4)
    st   r10, @(L_S,sp)
    ld   r9, @(20,r4)
    bnez r9, 1f
    ldi  r9, #1
    .fillinsn
1:
    /* ---- noise tile */
    ldub r2, @(24,r4)
    bnez r2, tgen
    seth r0, #0x0808                /* no grain: all 8 (= no change) */
    or3  r0, r0, #0x0808
    mv   r1, r10
    ld24 r2, #4096
    .fillinsn
2:  st   r0, @r1
    addi r1, #4
    addi r2, #-1
    bnez r2, 2b
    bra  tdone
    .fillinsn
tgen:
    mv   r11, r10
    ld24 r12, #16384
    .fillinsn
3:  bl   rng
    and3 r1, r9, #63
    mv   r0, r9
    srli r0, #8
    and3 r0, r0, #63
    add  r1, r0
    mv   r0, r9
    srli r0, #16
    and3 r0, r0, #63
    add  r1, r0
    mv   r0, r9
    srli r0, #24
    and3 r0, r0, #63
    add  r1, r0
    stb  r1, @r11
    addi r11, #1
    addi r12, #-1
    bnez r12, 3b
    /* blur passes: 1, or 2 for level 3 */
    ld   r4, @(L_JOB,sp)
    ldub r2, @(24,r4)
    ldi  r13, #1
    ldi  r0, #3
    bne  r2, r0, 4f
    ldi  r13, #2
    .fillinsn
4:  st   r13, @(L_V2,sp)            /* remember the pass count */
    .fillinsn
5:  mv   r11, r10                   /* rows */
    ldi  r12, #128
    .fillinsn
6:  mv   r4, r11
    ldi  r5, #1
    bl   bline
    add3 r11, r11, #128
    addi r12, #-1
    bnez r12, 6b
    mv   r11, r10                   /* columns */
    ldi  r12, #128
    .fillinsn
7:  mv   r4, r11
    ldi  r5, #128
    bl   bline
    addi r11, #1
    addi r12, #-1
    bnez r12, 7b
    addi r13, #-1
    bnez r13, 5b
    /* quantise: nq = clamp(((v - 126) * NS) >> 7 + 8, 0, 15), NS = 28 (1 pass) / 38 (2 passes) */
    ld   r0, @(L_V2,sp)
    ldi  r5, #28
    ldi  r1, #1
    beq  r0, r1, 8f
    ldi  r5, #38
    .fillinsn
8:  mv   r11, r10
    ld24 r12, #16384
    ldi  r2, #15
    .fillinsn
9:  ldub r0, @r11
    add3 r0, r0, #-126
    mul  r0, r5
    srai r0, #7
    addi r0, #8
    bgez r0, 10f
    ldi  r0, #0
    .fillinsn
10: cmp  r2, r0                     /* 15 < nq ? */
    bnc  11f
    mv   r0, r2
    .fillinsn
11: stb  r0, @r11
    addi r11, #1
    addi r12, #-1
    bnez r12, 9b
    .fillinsn
tdone:
    /* ---- G table: G[n][y] = clamp(y + (((n-8) * a(y) * GAMP + 1024) >> 11), 0, 255) */
    ld   r4, @(L_JOB,sp)
    ldub r2, @(24,r4)
    seth r0, #high(params)
    or3  r0, r0, #low(params)
    add  r0, r2
    ldub r5, @r0                    /* GAMP */
    add3 r11, r10, #S_G
    ldi  r12, #-8
    .fillinsn
12: ldi  r13, #0
    .fillinsn
13: ldi  r0, #255
    sub  r0, r13
    mul  r0, r13                    /* y (255 - y) */
    ldi  r1, #192
    mul  r0, r1
    srli r0, #14
    addi r0, #64                    /* a(y) */
    mul  r0, r12
    mul  r0, r5
    add3 r0, r0, #1024
    srai r0, #11
    add  r0, r13
    bgez r0, 14f
    ldi  r0, #0
    .fillinsn
14: ldi  r1, #255
    cmp  r1, r0
    bnc  15f
    mv   r0, r1
    .fillinsn
15: stb  r0, @r11
    addi r11, #1
    addi r13, #1
    ldi  r0, #255
    cmp  r0, r13                    /* 255 < y ? */
    bnc  13b
    addi r12, #1
    ldi  r0, #8
    bne  r12, r0, 12b
    /* ---- GV table (r11 = scratch + S_GV now): GV[i] = 256 - ((VK * ((i (256 + i)) >> 9)) >> 8) */
    ldub r2, @(25,r4)
    seth r0, #high(params+4)
    or3  r0, r0, #low(params+4)
    add  r0, r2
    ldub r5, @r0                    /* VK */
    ldi  r13, #0
    .fillinsn
16: add3 r0, r13, #256
    mul  r0, r13
    srli r0, #9
    mul  r0, r5
    srli r0, #8
    ldi  r1, #256
    sub  r1, r0
    sth  r1, @r11
    addi r11, #2
    addi r13, #1
    ldi  r0, #255
    cmp  r0, r13
    bnc  16b
    /* ---- image */
    ld   r0, @(L_W,sp)
    addi r0, #-1
    mul  r0, r0
    ld   r1, @(L_H,sp)
    addi r1, #-1
    mul  r1, r1
    add  r0, r1
    srli r0, #8                     /* dmax >> 8 */
    seth r1, #0xff                  /* 255 << 16 */
    divu r1, r0
    st   r1, @(L_M,sp)
    st   r9, @(L_RNG,sp)
    ldi  r0, #0
    st   r0, @(L_Y,sp)
    seth r10, #0x00ff               /* lane mask */
    or3  r10, r10, #0x00ff
    .fillinsn
row:
    ld   r0, @(L_Y,sp)
    and3 r1, r0, #63
    bnez r1, 20f
    /* new block row: one random offset per block */
    ld   r9, @(L_RNG,sp)
    ld   r11, @(L_S,sp)
    add3 r11, r11, #S_OFFS
    ld   r12, @(L_W,sp)
    addi r12, #63
    srli r12, #6
    .fillinsn
17: bl   rng
    and3 r0, r9, #63
    mv   r1, r9
    srli r1, #8
    and3 r1, r1, #63
    slli r1, #7
    add  r1, r0
    sth  r1, @r11
    addi r11, #2
    addi r12, #-1
    bnez r12, 17b
    st   r9, @(L_RNG,sp)
    ld   r0, @(L_Y,sp)
    .fillinsn
20: ld   r1, @(L_H,sp)
    addi r1, #-1
    mv   r2, r0
    add  r2, r2
    sub  r2, r1
    mul  r2, r2                     /* v^2 */
    ld   r13, @(L_W,sp)
    addi r13, #-1
    neg  r13, r13                   /* u = -(w-1) */
    mv   r12, r13
    mul  r12, r12
    add  r12, r2                    /* d */
    and3 r0, r0, #63
    slli r0, #7
    ld   r1, @(L_S,sp)
    add  r0, r1
    st   r0, @(L_TROW,sp)
    add3 r6, r1, #S_G
    add3 r1, r1, #S_OFFS
    st   r1, @(L_OFP,sp)
    ld   r0, @(L_W,sp)
    st   r0, @(L_REM,sp)
    ld   r8, @(L_YP,sp)
    .fillinsn
blk:
    ld   r0, @(L_OFP,sp)
    lduh r7, @r0
    addi r0, #2
    st   r0, @(L_OFP,sp)
    ld   r1, @(L_TROW,sp)
    add  r7, r1                     /* tile pointer */
    ld   r0, @(L_REM,sp)
    add3 r1, r0, #-64
    st   r1, @(L_REM,sp)
    cmpui r0, #64
    bc   21f
    ldi  r0, #64
    .fillinsn
21: srli r0, #1
    mv   r9, r0                     /* words (2 px) left in this block */
    .fillinsn
grp:
    mv   r0, r12                    /* gain = GV[min(((d >> 8) M) >> 16, 255)] */
    srli r0, #8
    ld   r1, @(L_M,sp)
    mul  r0, r1
    srli r0, #16
    cmpui r0, #256
    bc   22f
    ldi  r0, #255
    .fillinsn
22: add  r0, r0
    add  r0, r6
    lduh r5, @(S_GV-S_G,r0)
    mv   r14, r5                    /* r14 = (128 - (g >> 1)) * 0x101 */
    srli r14, #1
    neg  r14, r14
    add3 r14, r14, #128
    mv   r0, r14
    slli r0, #8
    or   r14, r0
    mv   r0, r13                    /* d += 64 u + 1024; u += 32 */
    slli r0, #6
    add  r12, r0
    add3 r12, r12, #1024
    add3 r13, r13, #32
    ldi  r11, #8                    /* this group: min(8, words left) words; 16 px, or 8 at the right edge */
    cmpui r9, #8
    bnc  23f
    mv   r11, r9
    .fillinsn
23: sub  r9, r11
    .fillinsn
wrd:
    ld   r4, @r8                    /* Y0 Y1 Cb Cr */
    mv   r1, r4
    srli r1, #8
    and  r1, r10                    /* Y0 << 16 | Cb */
    and  r4, r10                    /* Y1 << 16 | Cr */
    mul  r1, r5
    mul  r4, r5
    srli r1, #8
    srli r4, #8
    and  r1, r10                    /* y0' << 16 | cb'' */
    and  r4, r10                    /* y1' << 16 | cr'' */
    ldub r2, @r7                    /* n0 */
    ldub r3, @(1,r7)                /* n1 */
    slli r2, #8
    mv   r0, r1
    srli r0, #16
    add  r2, r0
    add  r2, r6
    slli r3, #8
    mv   r0, r4
    srli r0, #16
    add  r3, r0
    add  r3, r6
    ldub r2, @r2                    /* o0 */
    ldub r3, @r3                    /* o1 */
    and3 r1, r1, #255
    and3 r4, r4, #255
    slli r1, #8
    or   r1, r4
    add  r1, r14                    /* Cb' Cr' (no carry: each byte <= 255) */
    slli r2, #24
    slli r3, #16
    or   r2, r3
    or   r2, r1
    st   r2, @r8
    addi r8, #4
    addi r7, #2
    addi r11, #-1
    bnez r11, wrd
    bnez r9, grp
    ld   r0, @(L_REM,sp)
    bgtz r0, blk
    /* next row */
    ld   r0, @(L_YP,sp)
    ld   r1, @(L_PITCH,sp)
    add  r0, r1
    st   r0, @(L_YP,sp)
    ld   r0, @(L_Y,sp)
    addi r0, #1
    st   r0, @(L_Y,sp)
    ld   r1, @(L_H,sp)
    cmpu r0, r1
    bc   row
    ldi  r0, #0
    bra  done
    .fillinsn
skip:
    ldi  r0, #1
    .fillinsn
done:
    addi sp, #L_SIZE
    pop  r14
    pop  r13
    pop  r12
    pop  r11
    pop  r10
    pop  r9
    pop  r8
    jmp  r14

/* rng: xorshift32 on r9; clobbers r0 */
    .fillinsn
rng:
    mv   r0, r9
    slli r0, #13
    xor  r9, r0
    mv   r0, r9
    srli r0, #17
    xor  r9, r0
    mv   r0, r9
    slli r0, #5
    xor  r9, r0
    jmp  r14

/* bline(p r4, stride r5): wrapped [1 2 1]/4 blur of 128 bytes p[0], p[s], .. p[127 s] in place;
   clobbers r0..r8 */
    .fillinsn
bline:
    mv   r0, r5
    ldi  r1, #127
    mul  r0, r1
    add  r0, r4
    ldub r1, @r0                    /* a = p[127] */
    ldub r2, @r4                    /* cur = p[0] */
    mv   r3, r2                     /* first */
    ldi  r6, #127
    .fillinsn
1:  mv   r8, r4
    add  r4, r5
    ldub r0, @r4                    /* c = p[i+1] (not yet written) */
    add  r1, r2
    add  r1, r2
    add  r1, r0
    addi r1, #2
    srli r1, #2
    stb  r1, @r8
    mv   r1, r2
    mv   r2, r0
    addi r6, #-1
    bnez r6, 1b
    add  r1, r2                     /* p[127] = (a + 2 cur + first + 2) >> 2 */
    add  r1, r2
    add  r1, r3
    addi r1, #2
    srli r1, #2
    stb  r1, @r4
    jmp  r14

    .fillinsn
    .balign 4
params:
    .byte 0, 7, 11, 16              /* GAMP by grain level */
    .byte 0, 64, 110, 160           /* VK by vignette level */
