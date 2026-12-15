"""Independent check of the live-view 56 fps patch proposal (read-only, writes nothing)."""
import os
import struct
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from csum import ricoh_csum

SRC = os.path.join(os.environ.get('CX3_FW_DIR', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'stock')), 'MLAUNCH3')
f = bytearray(open(SRC, 'rb').read())


def fo(a):
    return a - 0x2004b000 + 0x200


o = fo(0x201ac230)
while True:
    code, lp, ln = struct.unpack('>IHH', f[o:o + 8])
    if code == 0x7fffffff:
        break
    if code >> 16 == 0x12:
        print('mode %08x line %4d lines %4d -> %.1f fps' % (code, lp, ln, 58.91e6 / (lp * ln)))
    o += 8

SITES = [0x20239f14, 0x2021d918, 0x2021db1c, 0x2021e898, 0x2021f288, 0x20221ea4, 0x20222178, 0x20222500,
         0x2022d8e4, 0x2022e914, 0x2022ee04, 0x2022ef2c, 0x2022f140, 0x2027f430, 0x2027f738]
print('15 sites are ld24 #0x12001e:',
      all(f[fo(a)] >> 4 == 0xe and f[fo(a) + 1:fo(a) + 4] == b'\x12\x00\x1e' for a in SITES))
alls = [i - 0x200 + 0x2004b000 for i in range(0x200, len(f) - 4, 2) if f[i] >> 4 == 0xe and f[i + 1:i + 4] == b'\x12\x00\x1e']
print('all ld24 #0x12001e in file:', len(alls), ' left unpatched:', [hex(a) for a in alls if a not in SITES])
for a in SITES:
    f[fo(a) + 3] = 0x3c
total = struct.unpack('>I', f[0x164:0x168])[0]
print('csum A   : %08x' % ricoh_csum(bytes(f[0x200:0x200 + total]), 0))
print('patch B site bytes:', f[fo(0x20292cc8):fo(0x20292cc8) + 2].hex())
f[fo(0x20292cc8) + 1] = 0x3d
print('csum A+B : %08x' % ricoh_csum(bytes(f[0x200:0x200 + total]), 0))
