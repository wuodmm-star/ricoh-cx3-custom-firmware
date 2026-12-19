; trap in the right-hand slot ("ldi r5,#0 -> trap #2", encoding 0x6500 0x10f2) at X+2.
; GNU sim: BPC = X+6 ("pc + 4" without alignment; RTE masks it to X+4).
; My core stores the address of the next instruction word, X+4.  This is an
; inference (see README), not something the GNU sim can confirm.
	.section .vec,"ax"
	.org 0x48
	bra.l handler
	.text
	.global _start
_start:
	.fillinsn
	.short 0x6500, 0x10f2	; ldi r5,#0 -> trap #2   (trap at 0x1002)
	mv r6,r6
	.fillinsn
	.long 0xc0000000
handler:
	mvfc r6,bpc		; GNU sim: 0x1006
	rte
