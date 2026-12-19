; setpsw #imm8 (encoding 0x71ii).  Manual / cpu description comment: PSW |= imm8.
; GNU sim: the whole PSW (including the backup field BSM/BIE/BC) is REPLACED by imm8.
	.text
	.global _start
_start:
	seth r0,#0
	or3 r0,r0,#0xc181	; BSM BIE BC SM C
	mvtc r0,psw
	mvfc r1,psw		; 0xc181
	setpsw #0x40		; set IE
	mvfc r2,psw		; manual: 0xc1c1   GNU sim: 0x0040
	ldi r0,#1
	ldi r1,#0
	trap #0
