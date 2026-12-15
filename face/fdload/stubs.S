/* firmware-side entry stubs (firmware ABI: args R4..R7, extra args on the caller's stack, result R0) */
    .text
    .global merge_stub
/* stock callback address 0x202cb098 (FUN_202cb258 registers it) -> merge_stub; called with R4 = result
   array (0x206dfb5c or 0x206dfbfc) or an error code (-3000 - n); the firmware masks the address with ~3
   (it is word aligned: first in the cave).
   It runs inside the face engine's interrupt handler (int 0x69): the accumulator, which the YuNet kernels of
   the interrupted face task use and the C code here and the stock callback clobber (MUL), is saved and
   restored around both. */
merge_stub:
    push r4
    push r14
    mvfachi r1
    mvfaclo r2
    push r1
    push r2
    mv   r0, r4
    nop
    bl   fd_merge
    ld   r4, @(12,sp)                        /* the array / code argument again */
    seth r0, #high(0x202cb098)
    or3  r0, r0, #low(0x202cb098)
    jl   r0                                   /* stock callback */
    pop  r2
    pop  r1
    mvtachi r1
    mvtaclo r2
    pop  r14
    pop  r4
    jmp  r14

    .global hwstart_stub
/* replaces "call FUN_202cae80" at 0x202cc7a8 (FUN_202cc78c, mode-1 start) */
hwstart_stub:
    push r14
    nop
    bl   fd_hwstart
    pop  r14
    jmp  r14

    .global loop_stub
/* replaces "call FUN_202cb274" at 0x202cc870 (FUN_202cc78c, mode-1 loop) */
loop_stub:
    push r14
    nop
    bl   fd_loop
    pop  r14
    jmp  r14

    .global setup_stub
/* replaces "call FUN_202cab5c" in FUN_202cac60 */
setup_stub:
    push r14
    bl   fd_setup
    pop  r14
    jmp  r14

    .global mode_stub
/* replaces "call FUN_202cd2d4" at 0x202ccc4c (FUN_202ccc40): returns a pointer to the face mode byte */
mode_stub:
    push r14
    bl   fd_mode
    pop  r14
    jmp  r14

    .global pass_stub
/* replaces "call FUN_202ca100" at 0x202ca7b0 / 0x202ca860; arg5 = stop flag ptr @SP, arg6 = &PASS @SP+4 */
    .balign 4
pass_stub:
    seth r0, #high(fd_active)
    or3  r0, r0, #low(fd_active)
    ld   r0, @r0
    bnez r0, 1f
    seth r0, #high(0x202ca100)              /* not active: the stock pass, stack arguments untouched */
    or3  r0, r0, #low(0x202ca100)
    jmp  r0
    nop                                      /* keeps label 1 word aligned (branch targets must be) */
1:  ld   r3, @(4,sp)                         /* arg6 &PASS */
    ld   r2, @sp                             /* arg5 stop flag ptr */
    mv   r0, r4                              /* ctx  (&0x050108c0) */
    mv   r1, r7                              /* hits (&0x050108f4) */
    push r14
    bl   fd_pass
    pop  r14
    jmp  r14

    .global fw3
/* fw3(fn, a, b, c): gcc passes R0..R3; call fn with R4..R6 */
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
