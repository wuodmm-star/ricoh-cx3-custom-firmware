"""Unlock the full Language list on a Japan-region CX3 (region byte adj+0x17 == 0 shows only
Japanese / English).  The region byte itself is not touched; only the three tests in the list widget.
Fail-safe: FUN_202f43b8 loads the language through a small wrapper placed in the body of the now
unused Japan-layout draw function FUN_20332a00; if com_main_<lang>.res cannot be loaded from the
camera's EXTEND partition, it switches to English (index 1) and stores that in sysinfo+0x1df.The last site gives only the first 8 stock bytes of the cave (prefix check)."""
CAVE = 0x20332a00
WRAP = ('2e7ff000'    # PUSH R14 | NOP
        'd0c0202f'    # SETH R0,#0x202f
        '80e0eab4'    # OR3  R0,R0,#0xeab4        FUN_202feab4 = load language (r4)
        '1ec0f000'    # JL R0 | NOP
        'b0800009'    # BEQZ R0,done              loaded
        '6801f000'    # LDI R8,#1 | NOP           caller keeps the language in R8 -> English
        'd0c02013'    # SETH R0,#0x2013
        '80e08a44'    # OR3  R0,R0,#0x8a44
        '20c0f000'    # LD R0,@R0 | NOP           sysinfo
        'a80001df'    # STB R8,@(0x1df,R0)        stored language = English
        'd0c0202f'    # SETH R0,#0x202f
        '80e0eab4'    # OR3  R0,R0,#0xeab4
        '14881ec0'    # MV R4,R8 ; JL R0          load English
        '2eef1fce')   # done: POP R14 ; RET


def sites():
    h = bytes.fromhex
    return [
        (0x20332c1c, h('b0900002'), h('ff000002'), 'language list: always 11 entries (was 2 when region == 0)'),
        (0x203328e0, h('b080002c'), h('7000f000'), 'list redraw: always the 11-entry layout'),
        (0x20332970, h('b090000d'), h('ff00000d'), 'list draw: always the 11-entry layout'),
        (0x202f43c0, h('d0c0202f80e0eab4'), h('d0c0%04x80e0%04x' % (CAVE >> 16, CAVE & 0xffff)),
         'language apply: load through the fail-safe wrapper'),
        (CAVE, h('4fc4287f1884297f'), h(WRAP), 'fail-safe wrapper (in unused FUN_20332a00)'),
    ]


if __name__ == '__main__':
    for a, o, n, why in sites():
        print('%08x %-3d %s' % (a, len(n), why))
