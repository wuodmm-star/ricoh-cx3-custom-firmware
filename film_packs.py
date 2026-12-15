"""Per-film parameter packs + the camera-side code that loads one into the image-chip tables.
Design: film/swap_plan.txt (hook W around the FUN_20231c38 call in FUN_202315cc), changed so that a film
costs 82 bytes instead of 420: the four colour tables are COMPUTED in the camera from 24 complex hue
gains (EXPAND), exactly as build_film.build_cmat does on the PC.
  pack (82 bytes): [0] flags (bit0 = black and white)  [1..33] tone curve  [34..81] 24 x (re, im) s8, 64 = 1.0
  KT   (288 bytes): per illuminant class k (4) and hue sector s (24): a, b (s8) of the stock Standard
       table and q = k0 << 3 | f8  (which two gains to blend, in eighths)
All films run at contrast level 3 / colour level 3: the hook rewrites tone curve #3 and colour tables
#3, #8, #13, #18 (the live view is hard-wired to tone curve #3, so the preview follows)."""
import struct
import numpy as np
from m32r_asm import *

CMAT = 0x201b13ec
HV = 0x201b0f3c
CURVE = 0x201b0dff
C3ADDR = CURVE + 3 * 0x21
DST0 = CMAT + 3 * 0x60                 # colour table #3; #8, #13, #18 follow every 0x1e0
PACK = 82
F_C38 = 0x20231c38
HOOK = 0x20231820                      # SETH/OR3 R3 = FUN_20231c38 inside FUN_202315cc
HOOK_OLD = bytes.fromhex('d3c0202383e31c38')
# unused table slots (filler patterns in stock, never selected by the adjustment data):
FILL_HV = (HV + 5 * 0x30, HV + 26 * 0x30)          # hue tables #5..#25, 1008 bytes
FILL_CM = (CMAT + 21 * 0x60, CMAT + 28 * 0x60)      # colour tables #21..#27, 672 bytes


def un_sm8(b): return -(b & 0x7f) if b & 0x80 else b
def sm8(v): return (0x80 | -v) if v < 0 else v
def s8(v): return v - 256 if v > 127 else v


def make_kt(get):
    """get(addr, n) -> stock bytes.  -> 288 bytes"""
    kt = bytearray()
    for k in range(4):
        base = get(CMAT + (k * 5 + 3) * 0x60, 96)
        hv = get(HV + (k + 1) * 0x30, 48)
        b = [hv[2 * j] for j in range(24)]
        rec = []
        for s in range(24):
            lo, hi = b[s], (b[s + 1] if s < 23 else b[0] + 256)
            if s == 23:
                lo = max(b)
            a, bb = base[4 * s], un_sm8(base[4 * s + 1])
            if hi <= lo:
                rec.append(None)
                continue
            mid = (lo + hi) / 2 * 2 * np.pi / 256
            ang = mid + np.angle((a - 1j * bb) / 32)
            h = (ang % (2 * np.pi)) / (2 * np.pi) * 24 - 0.5
            k0 = int(np.floor(h)) % 24
            f8 = int(round((h - np.floor(h)) * 8))
            if f8 == 8:
                k0, f8 = (k0 + 1) % 24, 0
            rec.append((a, bb, k0 << 3 | f8))
        assert rec[23] is not None
        for r in rec:
            a, bb, q = rec[23] if r is None else r      # empty sectors copy the wrap sector (as stock)
            kt += bytes([a, bb & 0xff, q])
    return bytes(kt)


def expand_model(zb, kt):
    """integer model of EXPAND: zb = 48 bytes (re, im s8), kt = 288 bytes -> 4 x 96 bytes"""
    out = []
    for k in range(4):
        raw = bytearray()
        for s in range(24):
            a, b, q = kt[(k * 24 + s) * 3], s8(kt[(k * 24 + s) * 3 + 1]), kt[(k * 24 + s) * 3 + 2]
            k0, f = q >> 3, q & 7
            k1 = k0 + 1 if k0 + 1 < 24 else 0
            re0, im0, re1, im1 = s8(zb[2 * k0]), s8(zb[2 * k0 + 1]), s8(zb[2 * k1]), s8(zb[2 * k1 + 1])
            wr = re0 * 8 + (re1 - re0) * f
            wi = im0 * 8 + (im1 - im0) * f
            A = (a * wr + b * wi + 256) >> 9
            B = (b * wr - a * wi + 256) >> 9
            A = 0 if A < 0 else (127 if A >= 128 else A)
            sign = 0
            if B < 0:
                B, sign = -B, 0x80
            if B >= 128:
                B = 127
            b1 = b2 = B
            if B:
                b1, b2 = B | sign, B | (sign ^ 0x80)
            raw += bytes([A, b1, b2, A])
        out.append(bytes(raw))
    return out


def make_pack(curve33, z, mono):
    """curve33 = 33 bytes, z = 24 complex gains (ignored for mono)"""
    assert len(curve33) == 33
    zb = bytearray()
    for v in (np.ones(24, complex) if mono else z):
        re, im = int(round(v.real * 64)), int(round(v.imag * 64))
        assert -128 <= re <= 127 and -128 <= im <= 127, v
        zb += bytes([re & 0xff, im & 0xff])
    return bytes([1 if mono else 0]) + bytes(curve33) + bytes(zb)


def code(w_base, e_base, d_addr, packs_ptr_tab, kt_addr):
    """W (hook) + EXPAND.  d_addr: +0 loaded film, +1 number of film packs (without pack 0), +2 id of
    film 1, +3 0.  packs_ptr_tab: u32 per pack (pack 0 first).  -> (bytes, labels)"""
    wprog = [
        L('W'),                                  # [SP] = out pointer, [SP+4] = shooting state (R8), R9 = P
        PUSH(14), PUSH(10), PUSH(11), PUSH(12), PUSH(13), ALIGN,
        LD(10, 0x14, 15),                        # R10 = out pointer
        PUSH(8), PUSH(10),                       # the same two stack arguments as the stock call
        LA(3, F_C38), JL(3), ALIGN,
        ADDI(15, 8), ALIGN,
        LA(12, d_addr),
        LDUB0(4, 10), ALIGN,                     # effective image id out[0]
        LDUB(0, 2, 12),                          # id of film 1
        SUB(4, 0), LDI(11, 0),                   # R11 = film number, 0 = default pack
        LDUB(0, 1, 12),                          # number of films
        CMPU(4, 0), BNC('w1'),                   # unsigned: id below film 1 or beyond the last -> 0
        ADD3(11, 4, 1),
        L('w1'),
        LA(13, packs_ptr_tab),
        MV(0, 11), SLLI(0, 2),
        ADD(13, 0), ALIGN,
        LD(13, 0, 13),                           # R13 = pack
        LDUB0(0, 12), ALIGN,                     # film that is in the tables now
        BEQ(0, 11, 'w3'),
        LA(4, C3ADDR),                           # tone curve #3 <- pack[1..33]
        ADD3(5, 13, 1),
        LDI(6, 33), ALIGN,
        L('w2'),
        LDUB0(0, 5), STB0(0, 4),
        ADDI(5, 1), ADDI(4, 1),
        ADDI(6, -1), ALIGN,
        BNEZ(6, 'w2'),
        ADD3(4, 13, 34),                         # colour tables <- EXPAND(pack + 34)
        BL('EXPAND'),
        STB0(11, 12), ALIGN,                     # loaded film (written after the copy)
        L('w3'),
        LDUB0(0, 13), ALIGN,                     # pack flags
        AND3(0, 0, 1),
        BEQZ(0, 'w4'),
        LDI(0, 3), STB0(0, 10),                  # black and white: out[0] = 3 -> stock sets P[3] = 7 (still)
        LDI(0, 7), ALIGN,
        ST(0, 0x10, 9),                          # P[4] = 7 (live view)
        L('w4'),
        POP(13), POP(12), POP(11), POP(10), POP(14), JMP(14), ALIGN,
    ]
    eprog = [
        L('EXPAND'),                             # R4 = 24 x (re, im).  leaf
        PUSH(8), PUSH(9), PUSH(10), PUSH(11), PUSH(12), MV(12, 4),
        LA(8, kt_addr),
        LA(9, DST0),
        LDI(10, 4), ALIGN,
        L('ek'),
        LDI(11, 24), ALIGN,
        L('es'),
        LDUB(0, 2, 8),                           # q
        MV(1, 0), SRLI(1, 3),                    # k0
        AND3(2, 0, 7),                           # f (eighths)
        ADD3(3, 1, 1),
        CMPUI(3, 24),
        BC('e1'), LDI(3, 0),                     # k1 = (k0 + 1) mod 24
        L('e1'),
        SLLI(1, 1), ADD(1, 12),
        SLLI(3, 1), ADD(3, 12),
        LDB0(4, 1), ALIGN,
        LDB(5, 1, 1),
        LDB0(6, 3), ALIGN,
        LDB(7, 1, 3),
        SUB(6, 4), MUL(6, 2),
        SLLI(4, 3), ADD(4, 6),                   # wr = re0 * 8 + (re1 - re0) * f      (512 = 1.0)
        SUB(7, 5), MUL(7, 2),
        SLLI(5, 3), ADD(5, 7),                   # wi
        LDUB0(0, 8), ALIGN,                      # a
        LDB(1, 1, 8),                            # b
        MV(2, 0), MUL(2, 4),
        MV(3, 1), MUL(3, 5),
        ADD(2, 3), ALIGN,
        ADD3(2, 2, 256),
        SRAI(2, 9), MUL(1, 4),                   # A = (a wr + b wi + 256) >> 9
        MUL(0, 5), SUB(1, 0),
        ADD3(1, 1, 256),
        SRAI(1, 9), ALIGN,                       # B = (b wr - a wi + 256) >> 9
        BGEZ(2, 'e2'),
        LDI(2, 0), ALIGN,
        L('e2'),
        CMPI(2, 128),
        BC('e3'), LDI(2, 127),
        L('e3'),
        LDI(3, 0), ALIGN,
        BGEZ(1, 'e4'),
        NEG(1, 1), LDI(3, -128),
        L('e4'),
        CMPI(1, 128),
        BC('e5'), LDI(1, 127),
        L('e5'),
        MV(0, 1), MV(4, 1),
        BEQZ(1, 'e6'),
        OR(0, 3), ALIGN,                         # second byte = B in sign-magnitude
        XOR3(3, 3, 0x80),
        OR(4, 3), ALIGN,                         # third byte = -B
        L('e6'),
        STB0(2, 9), ALIGN,
        STB(0, 1, 9),
        STB(4, 2, 9),
        STB(2, 3, 9),
        ADDI(9, 4), ADDI(8, 3),
        ADDI(11, -1), ALIGN,
        BNEZ(11, 'es'),
        ADD3(9, 9, 0x180),                       # next colour table (5 tables further)
        ADDI(10, -1), ALIGN,
        BNEZ(10, 'ek'),
        POP(12), POP(11), POP(10), POP(9), POP(8), JMP(14), ALIGN,
    ]
    e, el = assemble(eprog, e_base)
    w, wl = assemble(wprog, w_base, {'EXPAND': el['EXPAND']})
    return w, e, dict(el, **wl)
