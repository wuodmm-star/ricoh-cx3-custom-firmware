"""7-row "Image Settings" list for the CX3 (rows 6/7 = image-setting codes 2 and 5).
Patch sites come from menu_ui/menu_sites.txt (old bytes are asserted by the builder); the plan was
re-checked 12-14: chain decode, register liveness, branch scan (review_menu.py), table references.
Used groups: CORE (21 sites), LABEL BLOCKS (with our own texts), alt-icon2 (code 2: no status icon),
alt-noslider5 (code 5 is a fixed look, no slider screen)."""
import os
import hashlib
import re
from pathlib import Path

PLAN = Path(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'menu_ui', 'menu_sites.txt'))
STOCK_M3 = Path(os.path.join(os.environ.get('CX3_FW_DIR', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'stock')), 'MLAUNCH3'))
GROUPS = ('--- CORE', '--- LABEL BLOCKS', '--- ALTERNATIVE: no status icon for code 2',
          '--- ALTERNATIVE: code 5 without slider screen')
# page-2 glyph codes (menu_ui/font_page2.png, letters cross-checked on existing strings)
G2 = {'A': 0x11, 's': 0x34, 't': 0x29, 'i': 0x0e, 'a': 0x0b, 'S': 0x1e, 'u': 0x2e, 'p': 0x1a, 'e': 0x15, 'r': 0x12,
      'P': 0x33, 'o': 0x1d, 'F': 0x3d, 'l': 0x1b, 'm': 0x19, 'E': 0x21, 'k': 0x28, 'V': 0x14, 'v': 0x30, 'T': 0x39,
      'X': 0x01, 'x': 0x2f, 'd': 0x13, 'n': 0x0d, 'c': 0x27, 'h': 0x2b, 'g': 0x0c, 'f': 0x0f, 'y': 0x10}
TEXT_A, TEXT_B = 0x203f7e60, 0x203f7e6c          # inside the dead tail 0x203f7e60..0x203f7e7b (28 bytes)
SLOT_A, SLOT_B = 0x203e369c, 0x203e36c8          # 11 language pointers each
LEVELS5 = 0x203f6198                             # 3 bytes in the dead tail of the chain at 0x203f6180


def enc(s):
    return b''.join(bytes([2, G2[c]]) for c in s) + b'\x00'


def plan_sites():
    """[(addr, old, new, group, note)] for the groups we use"""
    out, grp, cur = [], None, None
    for line in PLAN.read_text(encoding='utf8').splitlines():
        if line.startswith('---'):
            grp = line if any(line.startswith(g) for g in GROUPS) else None
            continue
        if grp is None:
            continue
        m = re.match(r'\d+\s+addr 0x([0-9a-f]+)\s+file', line)
        if m:
            cur = [int(m.group(1), 16), None, None, grp, '']
            continue
        if cur is None:
            continue
        s = line.strip()
        if s.startswith('oldsha '):         # long stock run: read from the stock file, check its hash
            n, h = s.split()[1:3]
            o = STOCK_M3.read_bytes()[cur[0] - 0x2004b000 + 0x200:][:int(n)]
            assert hashlib.sha256(o).hexdigest()[:16] == h, '%#x: stock bytes differ' % cur[0]
            cur[1] = o
        elif s.startswith('old '):
            cur[1] = bytes.fromhex(s[4:].replace(' ', ''))
        elif s.startswith('new '):
            cur[2] = bytes.fromhex(s[4:].replace(' ', ''))
            out.append(tuple(cur)); cur = None
        elif s:
            cur[4] = s
    return out


def sites(name_a, name_b, levels_b):
    ta, tb = enc(name_a), enc(name_b)
    assert TEXT_A + len(ta) <= TEXT_B and TEXT_B + len(tb) <= 0x203f7e7c, 'label text does not fit'
    res = []
    for addr, old, new, grp, note in plan_sites():
        if grp.startswith('--- LABEL'):
            if addr == SLOT_A:
                new = TEXT_A.to_bytes(4, 'big') * 11
            elif addr == SLOT_B:
                new = TEXT_B.to_bytes(4, 'big') * 11
            else:
                continue                      # the two text blocks are written below with our own text
        res.append((addr, old, new, note))
    res.append((TEXT_A, None, ta, f'label text "{name_a}"'))
    res.append((TEXT_B, None, tb, f'label text "{name_b}"'))
    # code 5 (row 7): fixed levels from LEVELS5 instead of the user slider set 2 (sysinfo+0x1b2..)
    res.append((0x20231d74, bytes.fromhex('d0c02014a0c08a44'),
                bytes.fromhex('d0c0%04x80e0%04x' % ((LEVELS5 - 0x1b2) >> 16, (LEVELS5 - 0x1b2) & 0xffff)),
                'code 5 levels: base = LEVELS5 - 0x1b2 (was sysinfo pointer)'))
    res.append((LEVELS5, None, bytes(levels_b), 'code 5 levels [contrast, sharpness, colour]'))
    return res


if __name__ == '__main__':
    for a, o, n, why in sites('Astia', 'Superia', (4, 3, 1)):
        print('%08x %-3d %s' % (a, len(n), why))
