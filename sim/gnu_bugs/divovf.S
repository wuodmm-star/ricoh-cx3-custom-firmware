; div r1,r2 (encoding 0x9012 0x0000) with r1 = 0x80000000, r2 = -1:
; the GNU sim process itself dies with SIGFPE (host idiv overflow).
	.text
	.global _start
_start:
	seth r1,#0x8000
	ldi r2,#-1
	div r1,r2
	ldi r0,#1
	ldi r1,#0
	trap #0
