/* call_grain(job, out[7]) for the simulator: enters grain_run with the firmware ABI (r4 = job),
   r8..r13 = known values; stores r0 (return), r8..r13 and the sp delta afterwards. */
    .text
    .global call_grain
    .fillinsn
    .balign 4
call_grain:                          /* GCC ABI: r0 = job, r1 = u32 out[8] */
    push r14
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r1
    mv   r4, r0
    seth r8, #0x4040
    or3  r8, r8, #0x4008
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
    seth r2, #high(sp_before)
    or3  r2, r2, #low(sp_before)
    st   sp, @r2
    seth r0, #high(grain_run)
    or3  r0, r0, #low(grain_run)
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
sp_before: .word 0
