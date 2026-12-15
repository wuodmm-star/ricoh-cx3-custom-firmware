"""Scrolling FILM list on the ADJ Image Settings popup (design: menu_ui/films_plan.txt, encoder:
menu_ui/films_mk.py).  Needs the 'menu' and 'lang' groups (the new code lives in space that only the
language patch makes dead).  sites(n, names, films) -> [(addr, new bytes, why)], to be laid over the
menu sites (it supersedes parts of them)."""
import os
import importlib.util
import sys

# first test (12-14): 12 rows to exercise the never-used scroll path.  Rows 8..12 are NOT films, they mix
# the existing tables (contrast level, sharpness level, colour level) so that the preview visibly changes.
TEST_N = 12
TEST_NAMES = ['Velvia', 'Provia', 'Setting', 'Tri-X', 'Ektar', 'Astia', 'Superia'] + ['Test %d' % i for i in range(8, 13)]
TEST_MIX = {8: (5, 3, 1), 9: (1, 3, 5), 10: (2, 3, 4), 11: (4, 3, 2), 12: (3, 3, 5)}


def _mk(n):
    argv = sys.argv
    sys.argv = ['films_mk', str(n)]
    try:
        spec = importlib.util.spec_from_file_location('films_mk_%d' % n, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'menu_ui', 'films_mk.py'))
        m = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(m)
    finally:
        sys.argv = argv
    return m


def sites(n=TEST_N, names=TEST_NAMES, mix=TEST_MIX, default=(4, 3, 1)):
    m = _mk(n)
    assert len(names) == n and sorted(mix) == list(range(8, n + 1))
    m.NAMES = list(names)
    m.FILMS = [tuple(default) + (0x17,)] * 8 + [tuple(mix[f]) + (0x10 + f,) for f in range(8, n + 1)]
    ids = [f[3] for f in m.FILMS[8:]]
    assert len(set(ids)) == len(ids) and all(9 < i < 0xff and i != 0x17 for i in ids)
    assert all(1 <= v <= 5 for f in m.FILMS for v in f[:3])
    return m.film_sites()


def overlay(menu_sites, film_sites):
    """byte map of the menu sites with the film-list sites laid over them -> contiguous runs [(addr, bytes)]"""
    b = {}
    for a, o, n, why in menu_sites:
        for k, v in enumerate(n):
            b[a + k] = v
    for a, n, why in film_sites:
        for k, v in enumerate(n):
            b[a + k] = v
    runs, cur = [], None
    for a in sorted(b):
        if cur and a == cur[0] + len(cur[1]):
            cur[1].append(b[a])
        else:
            cur = [a, bytearray([b[a]])]
            runs.append(cur)
    return [(a, bytes(v)) for a, v in runs]


# ---------------------------------------------------------------------------------------------------
# 12-14: film list with PER-FILM tables (film_packs.py).  Rows 1..7 as before (levels), rows 8.. = packs.
PACK_ROWS = [  # label (<= 8 glyphs), HaldCLUT path, black-and-white
    ('Ptra160', 'HaldCLUT/Color/Kodak/Kodak Portra 160 2.png', False),
    ('Ptra400', 'HaldCLUT/Color/Kodak/Kodak Portra 400 2.png', False),
    ('Ptra800', 'HaldCLUT/Color/Kodak/Kodak Portra 800 2.png', False),
    ('Reala', 'HaldCLUT/Color/Fuji/Fuji Superia Reala 100.png', False),
    ('Sup200', 'HaldCLUT/Color/Fuji/Fuji Superia 200.png', False),
    ('Elite', 'HaldCLUT/Color/Kodak/Kodak Elite Chrome 200.png', False),
    ('Vista', 'HaldCLUT/Color/Agfa/Agfa Vista 200.png', False),
    ('Sensia', 'HaldCLUT/Color/Fuji/Fuji Sensia 100.png', False),
    ('X-Pro', 'HaldCLUT/Color/Lomography/Lomography X-Pro Slide 200.png', False),
    ('Ultra', 'HaldCLUT/Color/Agfa/Agfa Ultra Color 100.png', False),
    ('Acros', 'HaldCLUT/Black-and-White/Fuji/Fuji Neopan Acros 100.png', True),
    ('Neo1600', 'HaldCLUT/Black-and-White/Fuji/Fuji Neopan 1600 2.png', True),
    ('HP5', 'HaldCLUT/Black-and-White/Ilford/Ilford HP5 2.png', True),
    ('Pola672', 'HaldCLUT/Black-and-White/Polaroid/Polaroid 672.png', True),
]
BASE_NAMES = ['Velvia', 'Provia', 'Setting', 'Tri-X', 'Ektar', 'Astia', 'Superia']
FIRST_ID = 0x18
E_BASE = 0x20332ab4                     # region B+C behind APPLY / GETROW
W_BASE = 0x2033300c                     # region D


def pack_sites(get, packs, default=(4, 3, 1)):
    """get(addr, n) -> stock bytes; packs = [82-byte pack 0 (default look), pack 1, ...] in row order.
    -> ([(addr, new, why)], info)"""
    import struct
    import film_packs as FP
    nf = len(packs) - 1
    assert nf == len(PACK_ROWS) and all(len(x) == FP.PACK for x in packs)
    n = 7 + nf
    m = _mk(n)
    names = BASE_NAMES + [r[0] for r in PACK_ROWS]
    # layout
    hv0, hv1 = FP.FILL_HV
    cm0, cm1 = FP.FILL_CM
    n_hv = min(len(packs), (hv1 - hv0 - (n + 1)) // FP.PACK)
    pack_addr = [hv0 + i * FP.PACK for i in range(n_hv)]
    rowcode = hv0 + n_hv * FP.PACK
    assert rowcode + n + 1 <= hv1
    kt = cm0
    a = kt + 288
    for i in range(n_hv, len(packs)):
        pack_addr.append(a); a += FP.PACK
    ptab = (a + 3) & ~3
    dblk = ptab + 4 * len(packs)
    assert dblk + 4 <= cm1, 'colour-table filler too small'
    w, e, lab = FP.code(W_BASE, E_BASE, dblk, ptab, kt)
    labels = E_BASE + len(e)
    assert labels + 4 * n <= m.REG_BC[1], 'region B+C too small: %x' % (labels + 4 * n)
    filmtab = W_BASE + len(w)
    texts = filmtab + 4 * (n + 1)
    m.ROWCODE, m.FILMTAB, m.N = rowcode, filmtab, n
    rowcodes = [0xff, 9, 1, 4, 3, 6, 2, 5] + [5] * nf
    films = [tuple(default) + (0x17,)] * 8 + [(3, 3, 3, FIRST_ID + i) for i in range(nf)]
    s = []
    tp, tx = [], b''
    for nm in names:
        tp.append(texts + len(tx)); tx += m.enc(nm)
    assert texts + len(tx) <= m.REG_D[1], 'region D too small: %x' % (texts + len(tx))
    s.append((0x20368a44, struct.pack('>IB', labels, n), 'list table entry 5: label array, row count'))
    s.append((0x2031e73c, m.P(0x2bcb) + m.P(0x7000), 'list label fetch (cursor <= 8): text pointers'))
    s.append((0x2031e7c8, m.P(0x2bc8) + m.P(0x7000), 'list label fetch (scrolled): text pointers'))
    s.append((0x2031e94c, bytes.fromhex('b1080001'), 'list 5 skips the detail table'))
    s.append((0x203e367c, m.call_site(0, m.APPLY, m.P(m.BRA8((0x203e36fc - 0x203e3688) // 4))), 'cursor moved: APPLY'))
    s.append((0x203f992c, m.call_site(1, m.GETROW, m.P(m.MV(8, 0)) + m.P(m.BRA8((0x203f9960 - 0x203f993c) // 4))), 'open list: GETROW'))
    s.append((0x203f9b10, m.call_site(0, m.APPLY, m.P(m.BRA8((0x203f9b84 - 0x203f9b1c) // 4))), 'confirm: APPLY'))
    s.append((0x202d01c4, bytes.fromhex('0028'), 'jump table: code 8 shares the code-4 case'))
    s.append((0x20231d74, m.code_hook(), 'FUN_20231c38 case 5: levels + id from FILMTAB'))
    s.append((m.APPLY, m.code_apply(), 'NEW code APPLY'))
    s.append((m.GETROW, m.code_getrow(), 'NEW code GETROW'))
    s.append((E_BASE, e, 'NEW code EXPAND (colour tables from 24 hue gains)'))
    s.append((labels, b''.join(struct.pack('>I', t) for t in tp), 'NEW label array'))
    s.append((W_BASE, w, 'NEW code W (loads the pack of the selected film)'))
    s.append((filmtab, b''.join(bytes(f) for f in films), 'NEW table FILMTAB'))
    s.append((texts, tx, 'NEW label texts'))
    s.append((FP.HOOK, struct.pack('>HHHH', 0xd3c0, lab['W'] >> 16, 0x83e3, lab['W'] & 0xffff), 'FUN_202315cc calls W instead of FUN_20231c38'))
    for i, pk in enumerate(packs):
        s.append((pack_addr[i], pk, 'pack %d' % i))
    s.append((rowcode, bytes(rowcodes), 'NEW table ROWCODE'))
    s.append((kt, FP.make_kt(get), 'KT: stock Standard colour tables + blend indices'))
    s.append((ptab, b''.join(struct.pack('>I', x) for x in pack_addr), 'pack pointer table'))
    s.append((dblk, bytes([0, nf, FIRST_ID, 0]), 'D: loaded film, number of films, first film id'))
    # nothing overlaps
    seen = {}
    for a, b, why in s:
        for k in range(len(b)):
            assert a + k not in seen, 'overlap %x: %s / %s' % (a + k, why, seen[a + k])
            seen[a + k] = why
    info = dict(n=n, labels=labels, filmtab=filmtab, texts=texts, rowcode=rowcode, kt=kt, ptab=ptab, dblk=dblk,
                pack_addr=pack_addr, lab=lab, names=names, w_len=len(w), e_len=len(e),
                free_d=m.REG_D[1] - (texts + len(tx)), free_cm=cm1 - (dblk + 4), free_hv=hv1 - (rowcode + n + 1))
    return s, info
