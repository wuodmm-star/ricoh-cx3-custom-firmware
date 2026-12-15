"""FILM list plan helper (PLAN ONLY - writes no firmware file).
Encodes the new M32R code/data for an N-row scrolling ADJ "film" list, checks every stock byte against
the pristine MLAUNCH3, checks overlaps with the lang / menu / film builds, and writes
    menu_ui/films_patch.txt      "addr hexbytes" lines for gs/PatchDis.java (menu + lang + film-list sites)
    menu_ui/films_sites.txt      site table (addr, stock bytes, bytes in the menu+lang build, new bytes, reason)
Run from the repository root :   python menu_ui\\films_mk.py [N=24]
(menu_ui/dis.py shadows the stdlib module "dis": this script removes its own folder from sys.path.)"""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path = [p for p in sys.path if os.path.abspath(p or '.') != HERE]
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import review_menu as RM          # stock image (read only)
import build_menu                 # read only: sites of the 7-row build
import build_lang                 # read only: sites of the language build

N = int(sys.argv[1]) if len(sys.argv) > 1 else 24
TEXT_SLOT = int(sys.argv[2]) if len(sys.argv) > 2 else 17   # bytes reserved per label: 8 glyphs x 2 + NUL
d = RM.d
fo = RM.fo

# ---------------------------------------------------------------- dead space (needs the lang build)
REG_A = (0x20332974, 0x203329a4)  # block of FUN_203328bc that the lang patch makes unreachable
REG_BC = (0x20332a38, 0x20332c00)  # rest of FUN_20332a00 (after the lang wrapper) + FUN_20332b6c
REG_D = (0x2033300c, 0x20333240)  # FUN_2033300c (only caller is the block REG_A)

# ---------------------------------------------------------------- tiny assembler (big endian)
def w(h, l): return struct.pack('>HH', h & 0xffff, l & 0xffff)
def SETH(r, v): return w(0xd0c0 | r << 8, v)
def OR3(rd, rs, v): return w(0x80e0 | rd << 8 | rs, v)
def ADD3(rd, rs, v): return w(0x80a0 | rd << 8 | rs, v)
def LD(rd, disp, rs): return w(0xa0c0 | rd << 8 | rs, disp)
def LDUB(rd, disp, rs): return w(0xa090 | rd << 8 | rs, disp)
def STB(rs1, disp, rs2): return w(0xa000 | rs1 << 8 | rs2, disp)
def CMPUI(r, v): return w(0x8050 | r, v)
def BNE(ra, rb, dw): return w(0xb010 | ra << 8 | rb, dw)
def P(a, b=0xf000): return w(a, b)                 # two 16-bit halves; default second half = NOP pad
LDI = lambda r, v: 0x6000 | r << 8 | (v & 0xff)
ADDI = lambda r, v: 0x4000 | r << 8 | (v & 0xff)
ADD = lambda rd, rs: 0x00a0 | rd << 8 | rs
LDUB0 = lambda rd, rs: 0x2090 | rd << 8 | rs       # LDUB Rd,@Rs
MV = lambda rd, rs: 0x1080 | rd << 8 | rs
SLLI = lambda r, n: 0x5040 | r << 8 | n
JL = lambda r: 0x1ec0 | r
JMP = lambda r: 0x1fc0 | r
BC8 = lambda dw: 0x7c00 | (dw & 0xff)
BNC8 = lambda dw: 0x7d00 | (dw & 0xff)
BRA8 = lambda dw: 0x7f00 | (dw & 0xff)
hi = lambda a: a >> 16
lo = lambda a: a & 0xffff
def hi_s(a): return (a + 0x8000) >> 16            # SETH part for a signed 16-bit displacement
def lo_s(a): return a & 0xffff

SYS_HI, SYS_LO = 0x2014, 0x8a44                   # sysinfo pointer DAT_20138a44 = 0x20140000 - 0x75bc
CUR = 0x20368ade                                  # widget param[10] = cursor row
C2R = 0x203f9944                                  # code -> row table of the 7-row build (10 bytes)

# ---------------------------------------------------------------- layout
APPLY = REG_BC[0]
APPLY_LEN = 14 * 4
GETROW = APPLY + APPLY_LEN
GETROW_LEN = 17 * 4
ROWCODE = GETROW + GETROW_LEN
FILMTAB = (ROWCODE + N + 1 + 3) & ~3
LABELS = FILMTAB + 4 * (N + 1)
END_BC = LABELS + 4 * N
TEXTS = REG_D[0]
END_D = TEXTS + TEXT_SLOT * N
assert END_BC <= REG_BC[1], 'code + tables do not fit in region B+C: %x' % END_BC
assert END_D <= REG_D[1], 'texts do not fit in region D: %x' % END_D
assert N <= 0xee

# ---------------------------------------------------------------- content (EXAMPLE values, the owner decides)
# rows 1..7 keep the codes of the 7-row build; rows 8..N are films on code 5
ROW_CODES = [0xff, 9, 1, 4, 3, 6, 2, 5] + [5] * (N - 7)
NAMES = ['Velvia', 'Provia', 'Setting', 'Tri-X', 'Ektar', 'Astia', 'Superia'] + ['Film %d' % i for i in range(8, N + 1)]
# film record = contrast level, sharpness level, colour level, live-view id (unique per film, not 0..9, not 0xff)
DEFAULT = (4, 3, 1)                                # levels of the row-7 film of the 7-row build (FILM6)
FILMS = [DEFAULT + (0x17,)] * 8 + [(3, 3, 3, 0x10 + f) for f in range(8, N + 1)]

P2 = {'X': 0x01, '1': 0x02, '.': 0x03, '2': 0x04, '4': 0x05, '6': 0x06, '8': 0x07, '0': 0x08, '3': 0x09, 'M': 0x0a,
      'a': 0x0b, 'g': 0x0c, 'n': 0x0d, 'i': 0x0e, 'f': 0x0f, 'y': 0x10, 'A': 0x11, 'r': 0x12, 'd': 0x13, 'V': 0x14,
      'e': 0x15, 'I': 0x18, 'm': 0x19, 'p': 0x1a, 'l': 0x1b, 'N': 0x1c, 'o': 0x1d, 'S': 0x1e, 'O': 0x1f, '5': 0x20,
      'E': 0x21, '+': 0x22, '7': 0x23, '-': 0x24, 'B': 0x25, 'W': 0x26, 'c': 0x27, 'k': 0x28, 't': 0x29, 'R': 0x2a,
      'h': 0x2b, 'D': 0x2d, 'u': 0x2e, 'x': 0x2f, 'v': 0x30, 'P': 0x33, 's': 0x34, 'z': 0x35, 'G': 0x36, 'b': 0x37,
      'j': 0x38, 'T': 0x39, 'H': 0x3a, 'Z': 0x3b, 'F': 0x3d, 'C': 0x3e, 'L': 0x3f, 'K': 0x47, 'Q': 0x49, 'q': 0x4a,
      'w': 0x4d, 'U': 0x55, 'Y': 0x62, 'J': 0x63, '9': 0x66}    # copied from menu_ui/txt.py (page 2)


def enc(s):
    out = b''
    for c in s:
        out += bytes([1, 2]) if c == ' ' else bytes([2, P2[c]])
    assert len(out) + 1 <= TEXT_SLOT, s
    return out + b'\x00'


def code_apply():
    """leaf; reads the cursor row, clamps it to 1..N, stores code and film index.  R0,R1,R3,R4 scratch."""
    c = b''
    c += SETH(0, hi_s(CUR))
    c += LDUB(3, lo_s(CUR), 0)                      # R3 = cursor row
    c += P(ADDI(3, -1))
    c += CMPUI(3, N)                                # C = (row-1 < N) unsigned
    c += P(BC8(1), LDI(3, 0))                       # in range -> skip the LDI
    c += P(ADDI(3, 1))
    c += SETH(0, hi(ROWCODE))
    c += OR3(0, 0, lo(ROWCODE))
    c += P(ADD(0, 3), LDUB0(4, 0))                  # R4 = ROWCODE[row]
    c += SETH(1, SYS_HI)
    c += LD(1, SYS_LO, 1)                           # R1 = sysinfo
    c += STB(4, 0x1ae, 1)                           # image-setting code
    c += STB(3, 0x1b2, 1)                           # film index = row
    c += P(JMP(14))
    assert len(c) == APPLY_LEN
    return c


def code_getrow():
    """leaf; in R0 = raw code (FUN_203c69a8), out R0 = row to open the list on.  R1,R2,R3 scratch."""
    c = b''
    c += SETH(1, SYS_HI)
    c += LD(1, SYS_LO, 1)
    c += LDUB(2, 0x1b2, 1)                          # R2 = film index
    c += ADD3(3, 2, -1)
    c += CMPUI(3, N)                                # C = (film-1 < N)
    c += P(BNC8(6))                                 # -> fallback (word 11)
    c += SETH(3, hi(ROWCODE))
    c += OR3(3, 3, lo(ROWCODE))
    c += P(ADD(3, 2), LDUB0(3, 3))                  # R3 = ROWCODE[film]
    c += BNE(3, 0, 2)                               # code does not belong to that row -> fallback
    c += P(MV(0, 2), JMP(14))                       # return film index
    c += CMPUI(0, 10)                               # fallback: code -> row table of the 7-row build
    c += P(BC8(1), LDI(0, 0))
    c += SETH(1, hi(C2R))
    c += OR3(1, 1, lo(C2R))
    c += P(ADD(0, 1), LDUB0(0, 0))
    c += P(JMP(14))
    assert len(c) == GETROW_LEN
    return c


def code_hook():
    """FUN_20231c38 case 5, 0x20231d74..0x20231db3 (old case 5 + old case 8).  R8 = state, out at SP+0xc."""
    c = b''
    c += SETH(0, SYS_HI)
    c += LD(0, SYS_LO, 0)
    c += LDUB(0, 0x1b2, 0)                          # film index
    c += CMPUI(0, N + 1)
    c += P(BC8(1), LDI(0, 0))                       # out of range -> record 0 (default film)
    c += SETH(1, hi(FILMTAB))
    c += OR3(1, 1, lo(FILMTAB))
    c += P(SLLI(0, 2), ADD(1, 0))                   # R1 = &FILMTAB[film]
    c += P(LDUB0(0, 1))
    c += STB(0, 0xe, 15)                            # out[2] contrast
    c += LDUB(0, 1, 1)
    c += STB(0, 0xf, 15)                            # out[3] sharpness
    c += LDUB(0, 3, 1)
    c += STB(0, 0xc, 15)                            # out[0] = id (live-view change detection)
    c += LDUB(1, 2, 1)                              # R1 = colour level, stored by 0x20231e38
    c += P(BRA8((0x20231e38 - 0x20231db0) // 4))    # = stock word 7f22f000
    assert len(c) == 64
    return c


def call_site(reg, target, tail):
    return SETH(reg, hi(target)) + OR3(reg, reg, lo(target)) + P(JL(reg)) + tail


def film_sites():
    """[(addr, new bytes, reason)]"""
    s = []
    s.append((0x20368a44, struct.pack('>IB', LABELS, N), 'list table entry 5: label array, row count'))
    s.append((0x2031e73c, P(0x2bcb) + P(0x7000), 'FUN_2031e058 (count > 9, cursor <= 8): label array holds text pointers'))
    s.append((0x2031e7c8, P(0x2bc8) + P(0x7000), 'FUN_2031e058 (count > 9, scrolled): label array holds text pointers'))
    s.append((0x2031e94c, bytes.fromhex('b1080001'), 'FUN_2031e058: list 5 no longer uses the detail table 0x20377098'))
    s.append((0x203e367c, call_site(0, APPLY, P(BRA8((0x203e36fc - 0x203e3688) // 4))),
              'FUN_203e3560 (cursor moved): APPLY, then the unchanged mode-7 part'))
    s.append((0x203f992c, call_site(1, GETROW, P(MV(8, 0)) + P(BRA8((0x203f9960 - 0x203f993c) // 4))),
              'FUN_203f9904 (open list): row = GETROW(raw code)'))
    s.append((0x203f9b10, call_site(0, APPLY, P(BRA8((0x203f9b84 - 0x203f9b1c) // 4))),
              'FUN_203f9a7c (confirm, not mode 7): APPLY instead of clamp + 8-byte row->code table'))
    s.append((0x202d01c4, bytes.fromhex('0028'), 'FUN_20231c38 jump table: code 8 shares the code-4 case (identical code)'))
    s.append((0x20231d74, code_hook(), 'FUN_20231c38 case 5: levels + id from FILMTAB[sysinfo[0x1b2]]'))
    s.append((APPLY, code_apply(), 'NEW code APPLY'))
    s.append((GETROW, code_getrow(), 'NEW code GETROW'))
    s.append((ROWCODE, bytes(ROW_CODES), 'NEW table ROWCODE (row -> code, index 0 unused)'))
    s.append((FILMTAB, b''.join(bytes(f) for f in FILMS), 'NEW table FILMTAB (contrast, sharpness, colour, id) x (N+1)'))
    s.append((LABELS, b''.join(struct.pack('>I', TEXTS + TEXT_SLOT * i) for i in range(N)), 'NEW label array (N text pointers)'))
    for i, nm in enumerate(NAMES):
        s.append((TEXTS + TEXT_SLOT * i, enc(nm), 'NEW text row %d "%s"' % (i + 1, nm)))
    return s


def main():
    img = bytearray(d)                              # stock file image
    owner = {}

    def put(a, b, who):
        for k in range(len(b)):
            owner.setdefault(a + k, []).append(who)
        img[fo(a):fo(a) + len(b)] = b

    pre = []
    for a, o, n, why in build_lang.sites():
        assert d[fo(a):fo(a) + len(o)] == o, hex(a)
        put(a, n, 'lang'); pre.append((a, n))
    for a, o, n, why in build_menu.sites('Astia', 'Superia', (4, 3, 1)):
        assert o is None or d[fo(a):fo(a) + len(n)] == o, hex(a)
        put(a, n, 'menu'); pre.append((a, n))
    base = bytes(img)                               # = stock + lang + menu (what the film list is added to)
    film_code = [(0x20231db4, 12), (0x20231dd8, 12), (0x20231e08, 12), (0x20231888, 2), (0x203c74f8, 2)]
    for a, n in film_code:
        for k in range(n):
            owner.setdefault(a + k, []).append('film')
    rows = []
    for a, n, why in film_sites():
        prev = sorted(set(x for k in range(len(n)) for x in owner.get(a + k, [])))
        assert 'film' not in prev, 'overlaps a build_film CODE site: %x' % a
        assert 'lang' not in prev, 'overlaps a build_lang site: %x' % a
        rows.append((a, d[fo(a):fo(a) + len(n)], base[fo(a):fo(a) + len(n)], n, why, prev))
        put(a, n, 'films')
    # every film-list byte lies in a known region
    for a, n, why in film_sites():
        if why.startswith('NEW'):
            assert any(l <= a and a + len(n) <= h for l, h in (REG_A, REG_BC, REG_D)), hex(a)
    with open(os.path.join(HERE, 'films_patch.txt'), 'w') as f:
        for a, n in pre:
            f.write('%08x %s\n' % (a, n.hex()))
        for a, o, b, n, why, prev in rows:
            f.write('%08x %s\n' % (a, n.hex()))
    with open(os.path.join(HERE, 'films_sites.txt'), 'w', encoding='utf8') as f:
        f.write('FILM list sites for N = %d rows (generated by films_mk.py; PLAN ONLY)\n' % N)
        f.write('APPLY %08x (%d bytes)  GETROW %08x (%d)  ROWCODE %08x (%d)  FILMTAB %08x (%d)  LABELS %08x (%d)  TEXTS %08x (%d)\n' % (
            APPLY, APPLY_LEN, GETROW, GETROW_LEN, ROWCODE, N + 1, FILMTAB, 4 * (N + 1), LABELS, 4 * N, TEXTS, TEXT_SLOT * N))
        f.write('region B+C used %d of %d bytes, region D used %d of %d bytes, region A unused (%d bytes)\n\n' % (
            END_BC - REG_BC[0], REG_BC[1] - REG_BC[0], END_D - REG_D[0], REG_D[1] - REG_D[0], REG_A[1] - REG_A[0]))
        tot = diff = 0
        for i, (a, o, b, n, why, prev) in enumerate(rows, 1):
            tot += len(n); diff += sum(1 for x, y in zip(b, n) if x != y)
            f.write('%2d addr 0x%08x  file 0x%06x  len %3d   %s\n' % (i, a, fo(a), len(n), why))
            f.write('     stock %s\n' % o.hex())
            if b != o:
                f.write('     7row  %s   (bytes of the menu build at this site: %s)\n' % (b.hex(), '+'.join(prev)))
            f.write('     new   %s\n' % n.hex())
        f.write('\n%d sites, %d bytes written, %d differ from the menu+lang build\n' % (len(rows), tot, diff))
    code = 64 + APPLY_LEN + GETROW_LEN + 3 * 16
    print('N', N, 'APPLY %08x GETROW %08x ROWCODE %08x FILMTAB %08x LABELS %08x..%08x TEXTS %08x..%08x' % (
        APPLY, GETROW, ROWCODE, FILMTAB, LABELS, END_BC, TEXTS, END_D))
    print('sites', len(rows), 'bytes', sum(len(r[3]) for r in rows))


if __name__ == '__main__':
    main()
