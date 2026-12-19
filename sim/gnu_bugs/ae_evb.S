; Address exception with EVB != 0 (operating environment).
; GNU sim: traps use EVB + 0x40 + 4n, but the address exception always goes to
; absolute 0x30 and does not save BBPSW.
	.section .vec,"ax"
	.org 0x30
	ldi r7,#1		; AE vector at 0 (GNU sim comes here)
	bra.l stop
	.section .vec2,"ax"
	.org 0x30
	ldi r7,#2		; AE vector at EVB (expected with EVB = 0x80000)
	bra.l stop
	.text
	.global _start
_start:
	ld24 r0,#0x80000
	mvtc r0,evb
	ld24 r1,#0x200001
	ld r2,@r1		; unaligned
	.section .stop,"ax"
stop:	mv r7,r7
	.fillinsn
	.long 0xc0000000
