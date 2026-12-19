"""Build CX3 MLAUNCH3 with film looks fitted to the RawTherapee Film Simulation Collection
(CC BY-SA 4.0).  Every changed byte is checked against the pristine file; checksum recomputed.

  Vivid    -> Fuji Velvia 50     levels C5 / S4 / colour L5
  Standard -> Fuji Provia 100F   levels C3 / S3 / colour L3
  Setting  -> Fuji Astia 100F    user menu: contrast 2 / colour 2  (colour 1 = hue test chart slot)
  B&W      -> Kodak Tri-X 400    levels C1 / S3
  B&W(TE)  -> Kodak Ektar 100    levels C4 / S1 (edge gain 0, "CCD soft") / colour L4

Assumption to be checked with the hue-test slot: CMAT hue sector boundaries (HV table, 256 =
360 deg) are measured as atan2(Cr, Cb), and an entry [a][b][b'][a] means Cb' = (a*Cb + b*Cr)/32,
Cr' = (b'*Cb + a*Cr)/32, i.e. complex gain (a - i*b)/32.
usage: python build_film.py <HaldCLUT.zip> <out_dir> [lv] [menu] [lang] [raw] [packs] [fdload] [faceev] [rec80] [grain]
(CX3_FW_DIR = folder with the stock MLAUNCH3 and MLAUNCH8 of firmware 1.11)
"""
import os
import shutil
import struct
import sys
import zipfile
from pathlib import Path

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'film'))
from csum import ricoh_csum
import fit_luts as FL

SRC_DIR = Path(os.environ.get('CX3_FW_DIR', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'stock')))
BASE, ADJ = 0x2004b000, 0x2013ce04
CMAT, HV, CURVE, GAM = 0x201b13ec, 0x201b0f3c, 0x201b0dff, 0x201b05da
TONE = {1: 0xcf0, 2: 0xce6, 3: 0xcc8, 4: 0xcdc, 5: 0xcd2}   # per colour level, slot 4 at +8


def fo(a):
    return a - BASE + 0x200


# ---- code patches (from film/patch_plan.txt, originals verified) ----
CODE = [
    (0x20231db4, 'd0c0201380e08a3422c0f000', 'd2c0201382e2ce047000f000'),  # B&W levels
    (0x20231dd8, 'd0c0201380e08a3422c0f000', 'd2c0201382e2ce047000f000'),  # TE levels
    (0x20231e08, 'd0c0201380e08a3422c0f000', 'd2c0201382e2ce047000f000'),  # Vivid levels
    (0x20231888, '6306', '6300'),                                          # TE becomes a colour mode (stills)
    (0x203c74f8, '6002', '6000'),                                          # ... and in live view (UI effect byte: code 6 -> 0, was 2 = sepia)
]
# v3 (12-14, after first flash): live view takes mono/sepia from FUN_203c73d0 (UI), not from P[3];
# v2 left the TE finder sepia while the stills were colour.
# v2 (review 12-14): dropped 7 code patches that were no-ops for this parameter set - Standard is
# hard-coded 3/3/3 already (redirect + jump table entry), and every fitted Cb/Cr offset is 0, which
# is what colour modes get from the stock constant (toning-slot patch + 5 table redirects).

LEVELS = {0x20e4: ((4, 4, 5), (5, 4, 5)),   # Vivid -> Velvia
          0x20ea: ((3, 3, 3), (1, 3, 3)),   # B&W -> Tri-X
          0x20ed: ((3, 3, 3), (4, 1, 4))}   # TE -> Ektar + soft

FILM = {  # contrast level / colour level -> LUT
    5: ('Fuji Velvia 50', 'HaldCLUT/Color/Fuji/Fuji Velvia 50.png'),
    3: ('Fuji Provia 100F', 'HaldCLUT/Color/Fuji/Fuji Provia 100F.png'),
    2: ('Fuji Astia 100F', 'HaldCLUT/Color/Fuji/Fuji Astia 100F.png'),
    4: ('Kodak Ektar 100', 'HaldCLUT/Color/Kodak/Kodak Ektar 100.png'),
}
# menu build only: 6th colour film on row 7 (code 5).  It has no contrast level of its own, so it
# must share a tone curve already in the firmware; film/search_shared.py ranks all 227 colour LUTs
# under that constraint - Superia X-Tra 800 with the Ektar curve is the best (err 2.4/255, offset 0;
# Portra 400 with any shared curve is 17+).  It takes colour level 1 (the former hue-test slot).
FILM6 = ('Fuji Superia X-Tra 800', 'HaldCLUT/Color/Fuji/Fuji Superia X-Tra 800.png', 4, (4, 3, 1))  # shares C4; levels c/s/colour
TRIX = ('Kodak Tri-X 400', 'HaldCLUT/Black-and-White/Kodak/Kodak TRI-X 400 2.png')
SOFT = [(base + 2 * i) for i in (5, 10, 15, 20, 25, 26) for base in (0x201b01b3, 0x201b029c)]


def sm8(v):
    v = int(round(v))
    assert -127 <= v <= 127
    return (0x80 | -v) if v < 0 else v


def un_sm8(b):
    return -(b & 0x7f) if b & 0x80 else b


class Patcher:
    def __init__(self, data):
        self.f = bytearray(data)
        self.orig = bytes(data)
        self.log = []

    def put(self, addr, new, expect=None, why=''):
        o = fo(addr)
        cur = bytes(self.f[o:o + len(new)])
        if expect is not None:
            assert cur == expect, f'{addr:#x}: have {cur.hex()} expected {expect.hex()} ({why})'
        assert self.f[o:o + len(new)] == self.orig[o:o + len(new)], f'{addr:#x} patched twice'
        self.f[o:o + len(new)] = new
        self.log.append((addr, cur.hex(), new.hex(), why))

    def get(self, addr, n):
        return self.orig[fo(addr):fo(addr) + n]


def sectors(p, k):
    """hue boundaries (rad) of HV table #k+1 -> list of (lo, hi) per CMAT sector, None if empty"""
    hv = p.get(HV + (k + 1) * 0x30, 48)
    b = [hv[2 * j] for j in range(24)]
    out = []
    for i in range(24):
        lo, hi = b[i], (b[i + 1] if i < 23 else b[0] + 256)
        if i == 23:
            lo = max(b)            # wrap sector [last boundary, first boundary)
        out.append(None if hi <= lo else (lo * 2 * np.pi / 256, hi * 2 * np.pi / 256))
    return out


def z_at(zfit, ang):
    """interpolate the 24 uniform output-hue sector gains of fit_luts at angle ang"""
    h = (ang % (2 * np.pi)) / (2 * np.pi) * FL.NS - 0.5
    k0 = int(np.floor(h)) % FL.NS
    f = h - np.floor(h)
    return zfit[k0] * (1 - f) + zfit[(k0 + 1) % FL.NS] * f


def cmat_entry(p, idx):
    e = p.get(CMAT + idx * 0x60, 96)
    return [(e[4 * s], un_sm8(e[4 * s + 1])) for s in range(24)]


def build_cmat(p, k, zfit):
    """new CMAT for illuminant class k = stock Standard table (colour L3) x film gain"""
    base = cmat_entry(p, k * 5 + 3)
    sec = sectors(p, k)
    out, wrap = [], None
    for s in range(24):
        a, b = base[s]
        zs = (a - 1j * b) / 32
        if sec[s] is None:
            out.append(None)
            continue
        lo, hi = sec[s]
        zn = zs * z_at(zfit, (lo + hi) / 2 + np.angle(zs))
        out.append(zn)
    wrapz = out[23]
    out = [wrapz if z is None else z for z in out]     # empty sectors copy the wrap sector (as stock)
    raw = bytearray()
    for z in out:
        a = int(round(min(127, max(0, z.real * 32))))
        b = int(round(max(-127, min(127, -z.imag * 32))))
        raw += bytes([a, sm8(b), sm8(-b) if b else 0, a])
    return bytes(raw)


def test_cmat(p, k):
    """hue test slot: sectors 0-4 grey, sectors 9-10 rotated by +45 deg, rest = stock Standard"""
    base = cmat_entry(p, k * 5 + 3)
    raw = bytearray()
    for s in range(24):
        a, b = base[s]
        z = (a - 1j * b) / 32
        if s <= 4:
            z = 0
        elif s in (9, 10):
            z = z * np.exp(1j * np.pi / 4)
        a2 = int(round(min(127, max(0, z.real * 32))))
        b2 = int(round(max(-127, min(127, -z.imag * 32))))
        raw += bytes([a2, sm8(b2), sm8(-b2) if b2 else 0, a2])
    return bytes(raw)


def curve33(T, C3):
    x = np.array(C3, float)
    y = np.clip(np.round(np.interp(x, np.arange(256), T)), 0, 255).astype(int)
    return bytes(np.maximum.accumulate(y).tolist())


def fdload_sites():
    """[(addr, stock bytes, new bytes, why)] of the face detector loader (face/fdload)"""
    D = Path(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'face', 'fdload'))
    d = (SRC_DIR / 'MLAUNCH3').read_bytes()
    nm = {l.split()[2]: int(l.split()[0], 16) for l in (D / 'fdl.nm').read_text().splitlines() if len(l.split()) == 3}
    vma = {}
    for l in (D / 'fdl.sec').read_text().splitlines():
        q = l.split()
        if len(q) >= 4 and q[1].startswith('.'):
            vma[q[1][1:]] = (int(q[3], 16), int(q[2], 16))
    caves = [(0x2011e918, 2052), (0x201e7404, 1100)]
    out = []
    for n in ('text', 'bss', 'ro'):
        a, size = vma[n]
        b = (D / ('fdl_%s.bin' % n)).read_bytes()
        assert len(b) == size and any(c <= a and a + size <= c + m for c, m in caves), n
        out.append((a, d[fo(a):fo(a) + size], b, 'section .%s' % n))
    seth = lambda r, v: bytes.fromhex('d%xc0%04x' % (r, v >> 16))
    or3 = lambda r, v: bytes.fromhex('8%xe%x%04x' % (r, r, v & 0xffff))
    out.append((0x202cad7c, bytes.fromhex('d0c0202c'), seth(0, nm['setup_stub']), 'face start: FUN_202cab5c call -> setup_stub (SETH)'))
    out.append((0x202cad80, bytes.fromhex('80e0ab5c'), or3(0, nm['setup_stub']), 'face start: FUN_202cab5c call -> setup_stub (OR3)'))
    out.append((0x202ccc44, bytes.fromhex('d0c0202c'), seth(0, nm['mode_stub']), 'face mode select: FUN_202cd2d4 call -> mode_stub (SETH)'))
    out.append((0x202ccc48, bytes.fromhex('80e0d2d4'), or3(0, nm['mode_stub']), 'face mode select: FUN_202cd2d4 call -> mode_stub (OR3)'))
    for sa, oa in ((0x202ca798, 0x202ca7ac), (0x202ca848, 0x202ca85c)):     # FUN_202ca480: calls of FUN_202ca100
        out.append((sa, bytes.fromhex('d0c0202c'), seth(0, nm['pass_stub']), 'face pass call -> pass_stub (SETH)'))
        out.append((oa, bytes.fromhex('80e0a100'), or3(0, nm['pass_stub']), 'face pass call -> pass_stub (OR3)'))
    if 'hwstart_stub' in nm:                                                    # v13 hybrid hooks
        assert nm['merge_stub'] & 3 == 0
        out.append((0x202cc7a8, bytes.fromhex('d0c0202c'), seth(0, nm['hwstart_stub']), 'hw face start: FUN_202cae80 call -> hwstart_stub (SETH)'))
        out.append((0x202cc7ac, bytes.fromhex('80e0ae80'), or3(0, nm['hwstart_stub']), 'hw face start: FUN_202cae80 call -> hwstart_stub (OR3)'))
        out.append((0x202cc870, bytes.fromhex('d0c0202c'), seth(0, nm['loop_stub']), 'hw face loop: FUN_202cb274 call -> loop_stub (SETH)'))
        out.append((0x202cc874, bytes.fromhex('80e0b274'), or3(0, nm['loop_stub']), 'hw face loop: FUN_202cb274 call -> loop_stub (OR3)'))
        out.append((0x202cb25c, bytes.fromhex('d4c0202c'), seth(4, nm['merge_stub']), 'hw result callback 0x202cb098 -> merge_stub (SETH R4)'))
        out.append((0x202cb264, bytes.fromhex('84e4b098'), or3(4, nm['merge_stub']), 'hw result callback 0x202cb098 -> merge_stub (OR3 R4)'))
    return out


def faceev_sites():
    """[(addr, stock bytes, new bytes, why)] of the face exposure bias (face/faceev): +0.5 EV when the
    half-press metering spot-meters a face"""
    D = Path(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'face', 'faceev'))
    d = (SRC_DIR / 'MLAUNCH3').read_bytes()
    nm = {l.split()[2]: int(l.split()[0], 16) for l in (D / 'fev.nm').read_text().splitlines() if len(l.split()) == 3}
    b = (D / 'fev.bin').read_bytes()
    a = nm['faceev']
    assert a == 0x2011f0a0 and a + len(b) <= 0x2011e918 + 2052, 'faceev outside the cave'
    seth = lambda r, v: bytes.fromhex('d%xc0%04x' % (r, v >> 16))
    or3 = lambda r, v: bytes.fromhex('8%xe%x%04x' % (r, r, v & 0xffff))
    return [(a, d[fo(a):fo(a) + len(b)], b, 'code faceev'),
            (0x202985bc, bytes.fromhex('d0c02028'), seth(0, a), 'half-press metering, face branch: FUN_20280bc0 call -> faceev (SETH)'),
            (0x202985c0, bytes.fromhex('80e00bc0'), or3(0, a), 'half-press metering, face branch: FUN_20280bc0 call -> faceev (OR3)')]


def rec80_sites():
    """[(addr, stock bytes, new bytes, why)] of the 80s "記録中…" screen (recmsg/fw): the post-shot
    "Writing Data" box (UI message 0xb) is painted over as black screen + white frame + dot text"""
    D = Path(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'recmsg', 'fw'))
    d = (SRC_DIR / 'MLAUNCH3').read_bytes()
    nm = {l.split()[2]: int(l.split()[0], 16) for l in (D / 'rec80.nm').read_text().splitlines() if len(l.split()) == 3}
    b = (D / 'rec80.bin').read_bytes()
    a = nm['rec80']
    assert a == 0x20295888 and a + len(b) <= 0x20295888 + 1292, 'rec80 outside the cave'
    seth = lambda r, v: bytes.fromhex('d%xc0%04x' % (r, v >> 16))
    or3 = lambda r, v: bytes.fromhex('8%xe%x%04x' % (r, r, v & 0xffff))
    return [(a, d[fo(a):fo(a) + len(b)], b, 'code rec80 (in unreferenced FUN_20295888)'),
            (0x204044a0, bytes.fromhex('d0c0202f'), seth(0, a), 'show message box: FUN_202f3df8 call -> rec80 (SETH)'),
            (0x204044a4, bytes.fromhex('80e03df8'), or3(0, a), 'show message box: FUN_202f3df8 call -> rec80 (OR3)')]


def grain_sites(info):
    """[(addr, stock bytes, new bytes, why)] of film grain + vignette (grain/): kernel in the unreferenced
    FUN_2025bb0c, hook + per-film table in the unreferenced FUN_2011be58, hook site = the screennail resize
    call in FUN_2021ea8c.  info = the film-list layout of this build (must match grain/hook_cfg.inc)."""
    import re
    D = Path(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'grain'))
    d = (SRC_DIR / 'MLAUNCH3').read_bytes()
    cfg = (D / 'hook_cfg.inc').read_text()
    rc = int(re.search(r'ROWCODE, (0x[0-9a-f]+)', cfg).group(1), 16)
    nr = int(re.search(r'NROWS, (\d+)', cfg).group(1))
    assert (rc, nr) == (info['rowcode'], info['n']), 'hook_cfg.inc is from another film list: rerun gen_hook.py'
    nmk = {l.split()[2]: int(l.split()[0], 16) for l in (D / 'grain.nm').read_text().splitlines() if len(l.split()) == 3}
    nmh = {l.split()[2]: int(l.split()[0], 16) for l in (D / 'hook.nm').read_text().splitlines() if len(l.split()) == 3}
    kb, hb = (D / 'grain.bin').read_bytes(), (D / 'hook.bin').read_bytes()
    ka, ha = nmk['grain_run'], nmh['gr_hook']
    assert ka == 0x2025bb0c and len(kb) <= 1300, 'kernel outside the cave FUN_2025bb0c'
    assert ha == 0x2011be58 and len(hb) <= 1004, 'hook outside the cave FUN_2011be58'
    seth = lambda r, v: bytes.fromhex('d%xc0%04x' % (r, v >> 16))
    or3 = lambda r, v: bytes.fromhex('8%xe%x%04x' % (r, r, v & 0xffff))
    return [(ka, d[fo(ka):fo(ka) + len(kb)], kb, 'kernel grain_run (in unreferenced FUN_2025bb0c)'),
            (ha, d[fo(ha):fo(ha) + len(hb)], hb, 'hook gr_hook + fx table (in unreferenced FUN_2011be58)'),
            (0x2021eac4, bytes.fromhex('d0c02021'), seth(0, ha), 'screennail resize: FUN_202174a8 call -> gr_hook (SETH)'),
            (0x2021eac8, bytes.fromhex('80e074a8'), or3(0, ha), 'screennail resize: FUN_202174a8 call -> gr_hook (OR3)')]


def build(zpath, out_dir, with_lv=False, with_menu=False, with_lang=False, with_raw=False, with_films=False, with_packs=False, with_fdload=False, with_faceev=False, with_rec80=False,
          with_grain=False, with_more=False):
    z = zipfile.ZipFile(zpath)
    p = Patcher((SRC_DIR / 'MLAUNCH3').read_bytes())
    if with_lv:                         # 56 fps live view (build_lv.py patch A+B)
        import build_lv
        for a, old, new, why in build_lv.PATCH_A + build_lv.PATCH_B:
            p.put(a, bytes([new]), bytes([old]), 'live view: ' + why)
    for a, o, n in CODE:
        p.put(a, bytes.fromhex(n), bytes.fromhex(o), 'code')
    if with_fdload:                     # face detector loader (FACEDET.BIN from the card), face/fdload
        for a, o, n, why in fdload_sites():
            p.put(a, n, o, 'fdload: ' + why)
    if with_faceev:                     # +0.5 EV for spot-metered faces (face/faceev)
        for a, o, n, why in faceev_sites():
            p.put(a, n, o, 'faceev: ' + why)
    if with_rec80:                      # 80s "記録中…" screen after a shot (recmsg/fw)
        for a, o, n, why in rec80_sites():
            p.put(a, n, o, 'rec80: ' + why)
    if with_raw:                        # EXPERIMENT: hidden RAW (DNG) path. FUN_203c94d8 sets the RAW flag
        # (UI+0x29 -> shooting param+7) for quality code 0 or 6; the CX3 menu never gives those.
        # 6 -> 2: the "N" (Normal) quality rows record RAW + JPEG.  Stored setting stays a stock value.
        p.put(0x203c94e2, bytes.fromhex('6102'), bytes.fromhex('6106'), 'raw: quality N sets the RAW flag')
    if with_lang:                       # full Language list on a Japan-region body (+ fail-safe loader)
        import build_lang
        for a, o, n, why in build_lang.sites():
            assert p.get(a, len(o)) == o, f'{a:#x}: stock bytes differ ({why})'
            p.put(a, n, None, 'lang: ' + why)
    if with_menu:                       # 7-row Image Settings list: row 6 = code 2 (Astia), row 7 = code 5 (FILM6)
        import build_menu
        ms = build_menu.sites('Astia', 'Superia', FILM6[3])
        if with_packs:                  # film list with per-film tables: laid over the menu sites further down
            assert with_lang, 'the film list uses space that is dead only with the language patch'
            for a, o, n, why in ms:
                assert o is None or p.get(a, len(o)) == o, f'{a:#x}: stock bytes differ ({why})'
        elif with_films:                # scrolling film list (build_films.py) laid over the 7-row list
            import build_films
            assert with_lang, 'the film list uses space that is dead only with the language patch'
            for a, o, n, why in ms:
                assert o is None or p.get(a, len(o)) == o, f'{a:#x}: stock bytes differ ({why})'
            for a, n in build_films.overlay(ms, build_films.sites()):
                p.put(a, n, None, 'menu + film list')
        else:
            for a, o, n, why in ms:
                p.put(a, n, o, 'menu: ' + why)
    for off, (old, new) in LEVELS.items():
        p.put(ADJ + off, bytes(new), bytes(old), 'levels')
    C3 = list(p.get(CURVE + 3 * 0x21, 33))
    G3 = p.get(GAM + 3 * 0x3e, 0x3e)
    report = {}
    for lvl in (1, 2, 4, 5):            # same gamma knots for every contrast level -> only C_n differs
        p.put(GAM + lvl * 0x3e, G3, None, f'G{lvl} = G3')
    for lvl, (label, name) in FILM.items():
        par = FL.fit(FL.load_hald(z, name), False)
        cur = curve33(par['curve'], C3)
        if with_packs and lvl == 3:     # slot 3 is rewritten at run time; its static content = pack 0 (below)
            pack0 = (cur, par['z'])
        else:
            if lvl != 3 or cur != bytes(C3):
                p.put(CURVE + lvl * 0x21, cur, None, f'C{lvl} {label}')
            for k in range(4):
                idx = k * 5 + (6 - lvl)
                p.put(CMAT + idx * 0x60, build_cmat(p, k, par['z']), None, f'CMAT #{idx} {label}')
        cb, cr = par['off'].real, par['off'].imag
        assert round(cb) == 0 and round(cr) == 0, f'{label}: non-zero offset needs the toning patch'
        report[label] = dict(level=lvl, curve=list(cur), offset=(round(cb), round(cr)),
                             gain=[round(abs(v), 2) for v in par['z']])
    par = FL.fit(FL.load_hald(z, TRIX[1]), True)
    p.put(CURVE + 1 * 0x21, curve33(par['ycurve'], C3), None, 'C1 Tri-X')
    if with_menu:                       # colour L1 = 6th film, tone curve shared with FILM[FILM6[2]]
        from fit_shared import fit_fixed
        shared = FL.fit(FL.load_hald(z, FILM[FILM6[2]][1]), False)['curve']
        par6 = fit_fixed(FL.load_hald(z, FILM6[1]), shared)
        assert round(par6['off'].real) == 0 and round(par6['off'].imag) == 0, 'FILM6: non-zero offset'
        for k in range(4):
            idx = k * 5 + 5
            p.put(CMAT + idx * 0x60, build_cmat(p, k, par6['z']), None, f'CMAT #{idx} {FILM6[0]}')
        report[FILM6[0]] = dict(level=1, curve=f'shared C{FILM6[2]}', offset=(0, 0),
                                gain=[round(abs(v), 2) for v in par6['z']])
    else:
        for k in range(4):              # colour L1 = hue test chart slot (Setting, colour 1)
            idx = k * 5 + 5
            p.put(CMAT + idx * 0x60, test_cmat(p, k), None, f'CMAT #{idx} hue test')
    for a in SOFT:
        p.put(a, b'\x00\x00', None, 'sharpness L1 edge gain 0')
    if with_packs:                      # per-film packs + loader (film_packs.py, build_films.pack_sites)
        import build_films
        import film_packs as FP
        assert with_menu
        packs = [FP.make_pack(pack0[0], pack0[1], False)]
        qual = []
        if with_more:       # 12-19: BLOCKED. BIG_FREE is the second processor's program; v18 built this way bricked the camera
            raise SystemExit("'more' is disabled: it places data in BIG_FREE 0x204db5c8..0x204dcc24, which is the "
                             "second processor's program (v18 brick, docs/v18-brick-lessons.md)")
        pack_rows = build_films.PACK_ROWS + (build_films.MORE_ROWS if with_more else [])
        for row in pack_rows:
            label, name, mono = row[:3]
            par = FL.fit(FL.load_hald(z, name), mono)
            if len(row) > 3 and row[3] == 'skin':
                par = build_films.skin_tweak(par)
            if not mono:
                tol = build_films.OFF_TOL.get(label, 1.6)
                assert abs(par['off']) < tol, f'{label}: Cb/Cr offset {par["off"]} too large to drop'
            packs.append(FP.make_pack(curve33(par['ycurve' if mono else 'curve'], C3), par['z'] if not mono else None, mono))
            if not mono:                # camera integer arithmetic against the float tables of build_cmat
                ex = FP.expand_model(packs[-1][34:], FP.make_kt(p.get))
                dmax = max(abs(un_sm8(x) - un_sm8(y)) for k in range(4) for x, y in zip(ex[k], build_cmat(p, k, par['z'])))
                qual.append((label, dmax, round(abs(par['off']), 2)))
            report[label] = dict(pack=len(packs) - 1, mono=mono, offset=(0, 0),
                                 gain=[1.0] if mono else [round(abs(v), 2) for v in par['z']])
        print('packs: max table difference camera-integer vs float (1 = 1/32):', qual)
        kt = FP.make_kt(p.get)
        ex0 = FP.expand_model(packs[0][34:], kt)
        if packs[0][1:34] != bytes(C3):
            p.put(CURVE + 3 * 0x21, packs[0][1:34], None, 'C3 = pack 0 curve')
        for k in range(4):
            p.put(CMAT + (k * 5 + 3) * 0x60, ex0[k], None, f'CMAT #{k * 5 + 3} = pack 0 as the camera computes it')
        if with_fdload:
            fd_end = max(a + len(n) for a, o, n, w in fdload_sites() if a < 0x2011f11c)
            assert fd_end <= build_films.EXTRA_PACKS[0], 'loader overlaps the extra pack region'
        ps, info = build_films.pack_sites(p.get, packs, extra=build_films.EXTRA_PACKS,
                                          big=build_films.BIG_FREE if with_more else None, rows=pack_rows)
        for a, n in build_films.overlay(ms, ps):
            p.put(a, n, None, 'menu + film list + packs')
        print('film list rows', info['n'], 'W', info['w_len'], 'EXPAND', info['e_len'], 'free bytes D/CM/HV',
              info['free_d'], info['free_cm'], info['free_hv'])
        import json as _j
        (Path(out_dir) / 'packs_info.json').parent.mkdir(parents=True, exist_ok=True)
        (Path(out_dir) / 'packs_info.json').write_text(_j.dumps(dict(info, packs=[x.hex() for x in packs], kt=kt.hex(), sites=[(a, len(n), w) for a, n, w in ps]), indent=1))
        if with_grain:                  # film grain + vignette on the developed still (grain/)
            for a, o, n, why in grain_sites(info):
                p.put(a, n, o, 'grain: ' + why)
    else:
        assert not with_grain, 'grain needs the film list (packs)'

    f = p.f
    total = struct.unpack('>I', f[0x164:0x168])[0]
    start = struct.unpack('>I', f[0x20:0x24])[0]
    f[0x16c:0x170] = struct.pack('>I', ricoh_csum(bytes(f[0x200:0x200 + total]), start))
    out = Path(out_dir) / 'CX3 Update' / 'Firmware rel 1.11'
    out.mkdir(parents=True, exist_ok=True)
    (out / 'MLAUNCH3').write_bytes(f)
    shutil.copyfile(SRC_DIR / 'MLAUNCH8', out / 'MLAUNCH8')
    with open(Path(out_dir) / 'patch_log.txt', 'w', encoding='utf8') as lf:
        for a, o, n, why in p.log:
            lf.write(f'{a:#010x} file {fo(a):#08x} {why}\n  old {o}\n  new {n}\n')
        for k, v in report.items():
            lf.write(f'{k}: {v}\n')
    diff = sum(1 for i in range(len(f)) if f[i] != p.orig[i])
    print(f'{len(p.log)} patches, {diff} bytes differ, size {len(f)}, csum {f[0x16c:0x170].hex()}')
    for k, v in report.items():
        print(k, 'offset', v['offset'], 'gain', min(v['gain']), '-', max(v['gain']))


if __name__ == '__main__':
    build(sys.argv[1], sys.argv[2], with_lv='lv' in sys.argv[3:], with_menu='menu' in sys.argv[3:],
          with_lang='lang' in sys.argv[3:], with_raw='raw' in sys.argv[3:],
          with_films='films' in sys.argv[3:], with_packs='packs' in sys.argv[3:],
          with_fdload='fdload' in sys.argv[3:], with_faceev='faceev' in sys.argv[3:],
          with_rec80='rec80' in sys.argv[3:], with_grain='grain' in sys.argv[3:], with_more='more' in sys.argv[3:])
