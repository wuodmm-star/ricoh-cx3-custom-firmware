/* Face exposure bias: replaces "call FUN_20280bc0" at 0x202985bc (FUN_20298570, half-press metering, face branch).
   FUN_20280bc0 meters face 0 (100 % spot) and stores its mean luminance (linear; 16 steps = 1 EV in
   FUN_2029a1a0) in adj+0x1dce, adj+0x1dd0 and DAT_206b7424.  Spot metering puts the face at the scene grey,
   which leaves skin about half a stop dark; the value is scaled by 0.703 (x - x/4 - x/32 - x/64), so the
   exposure that follows (FUN_2029a1a0 on adj+0x1dce) is about +0.5 EV for faces.
   Uses r0..r3 only (scratch in the firmware ABI) and shifts only: the accumulator is not touched. */
    .text
    .global faceev
faceev:
    push r14
    seth r0, #high(0x20280bc0)
    or3  r0, r0, #low(0x20280bc0)
    jl   r0
    seth r1, #high(0x20138a34)
    or3  r1, r1, #low(0x20138a34)
    ld   r1, @r1                              /* adjustment block in RAM */
    add3 r2, r1, #0x1dce
    lduh r0, @r2
    mv   r3, r0
    srli r3, #2
    sub  r0, r3                               /* x - x/4 */
    lduh r3, @r2
    srli r3, #5
    sub  r0, r3                               /* - x/32 */
    lduh r3, @r2
    srli r3, #6
    sub  r0, r3                               /* - x/64 */
    sth  r0, @r2                              /* adj+0x1dce: used by FUN_2029a1a0 */
    add3 r2, r1, #0x1dd0
    sth  r0, @r2
    seth r2, #high(0x206b7424)
    or3  r2, r2, #low(0x206b7424)
    sth  r0, @r2
    pop  r14
    jmp  r14
