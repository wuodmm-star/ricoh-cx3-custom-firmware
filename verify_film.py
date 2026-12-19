"""Independent check of a built MLAUNCH3 (film, optionally + live view): every changed byte must lie
in an allowed region; header/checksum/size; MLAUNCH8 identical.  usage: python verify_film.py <dir>"""
import os
import struct
import sys
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from csum import ricoh_csum

SRC = Path(os.environ.get('CX3_FW_DIR', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'stock')))
fo = lambda a: a - 0x2004b000 + 0x200
ADJ = 0x2013ce04
d = Path(sys.argv[1]) / 'CX3 Update' / 'Firmware rel 1.11'
new, old = (d / 'MLAUNCH3').read_bytes(), (SRC / 'MLAUNCH3').read_bytes()

R = []  # (file_lo, file_hi, name)
add = lambda a, n, nm: R.append((fo(a), fo(a) + n, nm))
for a, n in [(0x20231d2c, 12), (0x20231db4, 12), (0x20231dd8, 12), (0x20231e08, 12), (0x202d01b6, 2),
             (0x20231888, 2), (0x203c74f8, 2), (0x201929c0, 2)] + [(a, 12) for a in (0x2019ba54, 0x2019ba68, 0x2019ba7c, 0x2019ba90, 0x2019baa4)]:
    add(a, n, 'code')
for o in (0x20e4, 0x20e7, 0x20ea, 0x20ed):
    add(ADJ + o, 3, 'levels')
for L in (1, 2, 4, 5):
    add(0x201b05da + L * 0x3e, 0x3e, f'G{L}')
for L in range(1, 6):
    add(0x201b0dff + L * 0x21, 0x21, f'C{L}')
for i in range(1, 21):
    add(0x201b13ec + i * 0x60, 0x60, f'CMAT#{i}')
for o in (0xcf0, 0xce6, 0xcc8, 0xcdc, 0xcd2):
    add(ADJ + o + 8, 2, 'tone slot4')
for i in (5, 10, 15, 20, 25, 26):
    add(0x201b01b3 + 2 * i, 2, 'shpC')
    add(0x201b029c + 2 * i, 2, 'shpD')
for a in (0x20239f14, 0x2021d918, 0x2021db1c, 0x2021e898, 0x2021f288, 0x20221ea4, 0x20222178, 0x20222500,
          0x2022d8e4, 0x2022e914, 0x2022ee04, 0x2022ef2c, 0x2022f140, 0x2027f430, 0x2027f738):
    add(a + 3, 1, 'lv ld24')
add(0x20292cc9, 1, 'lv ae')
if 'raw' in sys.argv[2:]:
    add(0x203c94e3, 1, 'raw')
if 'lang' in sys.argv[2:]:            # language unlock build
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import build_lang
    for a, o, n, why in build_lang.sites():
        add(a, len(n), 'lang')
if 'menu' in sys.argv[2:]:            # 7-row list build: sites of build_menu.py are allowed too
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import build_menu
    for a, o, n, why in build_menu.sites('Astia', 'Superia', (4, 3, 1)):
        add(a, len(n), 'menu')
if 'films' in sys.argv[2:]:           # scrolling film list (build_films.py)
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import build_films
    for a, n, why in build_films.sites():
        add(a, len(n), 'films')
if 'packs' in sys.argv[2:]:           # per-film packs: sites recorded by the build
    import json as _j
    _i = _j.loads((Path(sys.argv[1]) / 'packs_info.json').read_text())
    for a, n, w in _i['sites']:
        add(a, n, 'packs')
if 'fdload' in sys.argv[2:]:          # face detector loader (face/fdload)
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import build_film as _bf3
    for a, o, n, why in _bf3.fdload_sites():
        add(a, len(n), 'fdload')
if 'faceev' in sys.argv[2:]:          # face exposure bias (face/faceev)
    import build_film as _bf4
    for a, o, n, why in _bf4.faceev_sites():
        add(a, len(n), 'faceev')
if 'rec80' in sys.argv[2:]:           # 80s "recording" screen (recmsg/fw)
    import build_film as _bf5
    for a, o, n, why in _bf5.rec80_sites():
        add(a, len(n), 'rec80')
if 'grain' in sys.argv[2:]:           # film grain + vignette (grain/); needs 'packs'
    import build_film as _bf6
    for a, o, n, why in _bf6.grain_sites(_i):
        add(a, len(n), 'grain')
R.append((0x16c, 0x170, 'checksum'))

assert len(new) == len(old), 'size changed'
bad, hit = [], {}
for i in range(len(new)):
    if new[i] != old[i]:
        nm = next((r[2] for r in R if r[0] <= i < r[1]), None)
        if nm is None:
            bad.append(i)
        else:
            hit[nm.split('#')[0]] = hit.get(nm.split('#')[0], 0) + 1
print('changed bytes by region:', hit)
print('outside allowed regions:', [hex(b) for b in bad[:20]], 'count', len(bad))
total = struct.unpack('>I', new[0x164:0x168])[0]
start = struct.unpack('>I', new[0x20:0x24])[0]
calc = ricoh_csum(new[0x200:0x200 + total], start)
print('checksum stored %08x calc %08x %s' % (struct.unpack('>I', new[0x16c:0x170])[0], calc,
      'OK' if calc == struct.unpack('>I', new[0x16c:0x170])[0] else 'BAD'))
print('header 0..0x16c identical:', new[:0x16c] == old[:0x16c], ' 0x170..0x200 identical:', new[0x170:0x200] == old[0x170:0x200])
print('CMAT #28/#29 untouched:', all(new[fo(0x201b13ec + i * 0x60):fo(0x201b13ec + i * 0x60) + 96] ==
                                     old[fo(0x201b13ec + i * 0x60):fo(0x201b13ec + i * 0x60) + 96] for i in (28, 29)))
# curves monotonic, CMAT layout rule kept
for L in range(1, 6):
    c = new[fo(0x201b0dff + L * 0x21):][:33]
    assert all(c[j] <= c[j + 1] for j in range(32)), f'C{L} not monotonic'
for i in range(1, 21):
    e = new[fo(0x201b13ec + i * 0x60):][:96]
    for s in range(24):
        a, b, c, dd = e[4 * s:4 * s + 4]
        assert a == dd and a <= 127 and ((b == 0 and c == 0) or c == b ^ 0x80), (i, s, e[4 * s:4 * s + 4].hex())
print('curves monotonic, CMAT [a][b][b\'][a] rule OK')
print('MLAUNCH8 identical:', (d / 'MLAUNCH8').read_bytes() == (SRC / 'MLAUNCH8').read_bytes())
lv = new[fo(0x20239f14 + 3)] == 0x3c
print('live-view patch present:', lv)
print('PASS' if not bad and calc == struct.unpack('>I', new[0x16c:0x170])[0] else 'FAIL')
