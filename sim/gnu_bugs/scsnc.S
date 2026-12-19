; "snc || addi r6,#1" (encoding 0x7501 0xc601) with C = 0: the addi must be skipped.
; GNU sim: skipped when run normally, EXECUTED when run with --trace-insn.
; The exit code of this program is r6.
	.text
	.global _start
_start:
	ldi r6,#0
	ldi r0,#5
	cmpui r0,#1		; C = (5 < 1) = 0
	snc || addi r6,#1
	mv r1,r6
	ldi r0,#1
	trap #0
