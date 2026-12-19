; rte (encoding 0x10d6) restoring SM = 1 from BSM: R15 must become SPU.
; GNU sim: PSW.SM changes but R15 is not switched, and from then on the
; inactive/active stack pointer registers are mixed up.
; (operating environment; ends in an endless "--invalid--", cut by the script)
	.text
	.global _start
_start:
	ld24 r0,#0x1111
	mvtc r0,spu		; SPU = 0x1111
	ld24 sp,#0x2222		; SM = 0, so R15 is SPI = 0x2222
	ld24 r0,#back
	mvtc r0,bpc
	seth r0,#0
	or3 r0,r0,#0x8000	; BSM = 1, SM = 0
	mvtc r0,psw
	rte
	.fillinsn
back:
	mvfc r1,psw		; 0x0080: SM = 1
	mv r2,sp		; real CPU: 0x1111 (SPU)    GNU sim: 0x2222
	mvfc r3,spu		; real CPU: 0x1111          GNU sim: 0x2222
	mvfc r4,spi		; real CPU: 0x2222          GNU sim: 0 (the SPI value is gone)
	.fillinsn
	.long 0xc0000000
