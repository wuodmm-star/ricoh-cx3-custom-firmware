; "trap #2 || nop" (encoding 0x10f2 0xf000) in the operating environment.
; This is what the assembler emits for every trap in a left-hand slot.
; GNU M32Rx/M32R2 engine: BPC/PSW are updated but the jump to the vector is lost,
; execution continues behind the trap.  GNU base-M32R engine: vector taken.
	.section .vec,"ax"
	.org 0x48
	bra.l handler
	.text
	.global _start
_start:
	ldi r5,#0
	.fillinsn
	.short 0x10f2, 0xf000	; trap #2 || nop
	mv r5,r5		; 1 if the handler ran
	mvfc r6,bpc
	.fillinsn
	.long 0xc0000000
handler:
	ldi r5,#1
	rte
