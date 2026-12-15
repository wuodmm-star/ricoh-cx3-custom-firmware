/* firmware call thunks (gcc args R0..R3 + stack -> firmware R4..R7 + stack) and embedded data */
    .text
    .global fw3, fw5
    .balign 4
/* fw3(fn, a, b, c) */
fw3:
    push r14
    mv   r4, r1
    mv   r5, r2
    mv   r6, r3
    nop
    jl   r0
    pop  r14
    jmp  r14
/* fw5(fn, a, b, c, d, e): d at @(0,sp), e at @(4,sp) on entry; the callee wants e at @(0,sp) */
fw5:
    push r14
    nop
    mv   r4, r1
    mv   r5, r2
    ld   r7, @(4,sp)
    ld   r1, @(8,sp)
    mv   r6, r3
    nop
    push r1
    jl   r0
    addi sp, #4
    pop  r14
    jmp  r14
    nop

    .section .rodata
    .balign 4
    .global blob_start, blob_end
blob_start:
    .incbin "../../yunet_asm/ref/yunet_w_ft.bin"
blob_end:
    .balign 4
