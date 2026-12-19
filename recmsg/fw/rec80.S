/* rec80: 80s-style "記録中…" screen instead of the stock "Writing Data" (记录中) message box.

   Hook: 0x204044a0 in FUN_204043fc(msg) (show UI message box): the stock "SETH/OR3 R0 = FUN_202f3df8"
   before "LDI R6,#0 ; JL R0" now loads rec80, so rec80 is entered with the arguments of
   FUN_202f3df8(3, 0, 0) (show layer 3 = copy its plane to the screen), R8 = msg * 8 and R14 = the
   return into FUN_204043fc.  At that point the stock box is already drawn into the layer-3 plane.

   rec80 paints over the layer-3 plane, then tail-calls FUN_202f3df8(3, 0, 0), only when
     - msg == 0x0b (R8 == 0x58) "Writing Data" (any caller: shot, menu-while-writing, playback/movie), and
     - the OSD runs in VGA (*0x206e407c != 0; coordinates below are 640x480).
   Otherwise it tail-jumps to FUN_202f3df8 with R4..R6 untouched = stock behaviour.
   Erase is unchanged: the write-complete event hides layer 3 (FUN_204044b4).

   Firmware ABI (as used by the code around): args R4..R7, R0..R7 scratch, R8..R14 callee-saved.
   Drawing: FUN_20300420(layer R4, u16 rect[4] {x,y,w,h} R5, colour R6) = fill, layer plane only. */
    .equ FW_SHOW,  0x202f3df8
    .equ FW_FILL,  0x20300420
    .equ FLAG,     0x2044fccc
    .equ VGAFLAG,  0x206e407c
    .equ BLACK,    0xff
    .equ WHITE,    0x03
    .equ FX, 40
    .equ FY, 145
    .equ FW, 560
    .equ FH, 190
    .equ LW, 6

    .text
    .global rec80
rec80:
    ldi  r0, #0x58
    bne  r8, r0, stock
    /* v17: no DAT_2044fccc test any more - on the camera (v16, 12-18) the post-shot box came through a
       caller that does not set that flag, so the stock box stayed.  Every "Writing Data" box is ours now. */
    seth r0, #high(VGAFLAG)
    or3  r0, r0, #low(VGAFLAG)
    ld   r0, @r0
    beqz r0, stock

    push r10
    push r11
    push r14
    /* whole layer black */
    ldi  r4, #0
    ldi  r5, #0
    ldi  r6, #640
    ldi  r7, #480
    ldi  r3, #BLACK
    bl   fill
    /* frame: top, bottom, left, right */
    ldi  r4, #FX
    ldi  r5, #FY
    ldi  r6, #FW
    ldi  r7, #LW
    ldi  r3, #WHITE
    bl   fill
    ldi  r4, #FX
    ldi  r5, #FY+FH-LW
    ldi  r6, #FW
    ldi  r7, #LW
    ldi  r3, #WHITE
    bl   fill
    ldi  r4, #FX
    ldi  r5, #FY
    ldi  r6, #LW
    ldi  r7, #FH
    ldi  r3, #WHITE
    bl   fill
    ldi  r4, #FX+FW-LW
    ldi  r5, #FY
    ldi  r6, #LW
    ldi  r7, #FH
    ldi  r3, #WHITE
    bl   fill
    /* text: runs of (row, col, len) bitmap pixels, each pixel a 6x6 block */
    seth r10, #high(runs)
    or3  r10, r10, #low(runs)
    ldi  r11, #NRUNS
    .fillinsn
1:  ldub r1, @r10                  /* row */
    add3 r2, r10, #1
    ldub r4, @r2                   /* col */
    add3 r2, r10, #2
    ldub r6, @r2                   /* len */
    mv   r0, r4                    /* x = TX0 + 6 col */
    add  r4, r4
    add  r4, r0
    add  r4, r4
    add3 r4, r4, #TX0
    mv   r0, r1                    /* y = TY0 + 6 row */
    add  r1, r1
    add  r1, r0
    add  r1, r1
    add3 r5, r1, #TY0
    mv   r0, r6                    /* w = 6 len */
    add  r6, r6
    add  r6, r0
    add  r6, r6
    ldi  r7, #6
    ldi  r3, #WHITE
    bl   fill
    addi r10, #3
    addi r11, #-1
    bnez r11, 1b
    pop  r14
    pop  r11
    pop  r10
    ldi  r4, #3
    ldi  r5, #0
    ldi  r6, #0
    .fillinsn
stock:
    seth r0, #high(FW_SHOW)
    or3  r0, r0, #low(FW_SHOW)
    jmp  r0

/* fill(x r4, y r5, w r6, h r7, colour r3) on layer 3; clobbers r0..r7 */
    .fillinsn
fill:
    push r14
    addi sp, #-8
    sth  r4, @sp
    add3 r0, sp, #2
    sth  r5, @r0
    add3 r0, sp, #4
    sth  r6, @r0
    add3 r0, sp, #6
    sth  r7, @r0
    mv   r6, r3
    mv   r5, sp
    ldi  r4, #3
    seth r0, #high(FW_FILL)
    or3  r0, r0, #low(FW_FILL)
    jl   r0
    addi sp, #8
    pop  r14
    jmp  r14

    .include "runs.inc"
