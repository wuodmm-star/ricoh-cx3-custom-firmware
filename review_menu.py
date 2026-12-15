"""Independent review helpers for the 7-row menu patch (stock image scan)."""
import os
import struct, sys
SRC = os.path.join(os.environ.get('CX3_FW_DIR', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'stock')), 'MLAUNCH3')
d = open(SRC, 'rb').read()
BASE = 0x2004b000
fo = lambda a: a - BASE + 0x200
# sections (load, size) from header
secs = []
for i in range(16):
    rom, load, size, z, zs = struct.unpack('>5I', d[0x20 + i*20: 0x34 + i*20])
    if size: secs.append((load, size, rom))
def sx(v, bits): return v - (1 << bits) if v & (1 << (bits-1)) else v
def branches():
    """yield (addr, target, kind) for every aligned word that decodes as a branch (conservative linear scan)"""
    for load, size, rom in secs:
        for a in range(load, load + (size & ~3), 4):
            o = a - load + rom + 0x200
            w = struct.unpack('>I', d[o:o+4])[0]
            h, l = w >> 16, w & 0xffff
            if h & 0x8000:
                op = h >> 12; sub = (h >> 4) & 0xf
                if op == 0xb and sub in (0, 1, 8, 9, 0xa, 0xb, 0xc, 0xd):
                    yield a, a + sx(l, 16) * 4, 'b16'
                elif (h >> 8) in (0xfc, 0xfd, 0xfe, 0xff):
                    yield a, a + sx(w & 0xffffff, 24) * 4, 'b24'
            else:
                for k, x in ((0, h), (2, l & 0x7fff if False else l)):
                    if (x >> 8) in (0x7c, 0x7d, 0x7e, 0x7f):
                        yield a + k, a + sx(x & 0xff, 8) * 4, 'b8'
def consts():
    """yield (addr, value) for SETH+OR3/ADD3 pairs, LD24, and raw 32-bit words"""
    for load, size, rom in secs:
        for a in range(load, load + (size & ~3) - 4, 4):
            o = a - load + rom + 0x200
            w, w2 = struct.unpack('>II', d[o:o+8])
            if (w >> 16) & 0xf0ff == 0xd0c0:
                r = (w >> 24) & 0xf; hi = w & 0xffff
                if (w2 >> 16) & 0xf0f0 in (0x80e0, 0x80a0) and ((w2 >> 24) & 0xf) == ((w2 >> 16) & 0xf) == r:
                    lo = w2 & 0xffff
                    v = (hi << 16 | lo) if (w2 >> 16) & 0xf0 == 0xe0 else ((hi << 16) + sx(lo, 16)) & 0xffffffff
                    yield a, v, 'seth'
            if (w >> 28) == 0xe: yield a, w & 0xffffff, 'ld24'
            yield a, w, 'word'
if __name__ == '__main__':
    chains = [(0x203f992c, 0x34), (0x203f7410, 0x34), (0x203f6180, 0x34), (0x203f7e48, 0x34), (0x203f82ac, 0x34), (0x203e367c, 0x80)]
    B = list(branches())
    for s, n in chains:
        ins = [(hex(a), hex(t), k) for a, t, k in B if s < t < s + n and not (s <= a < s + n)]
        st = [(hex(a), k) for a, t, k in B if t == s and not (s <= a < s + n)]
        print('chain %x: outside branches into body %s ; to start %s' % (s, ins, st))
    lo, hi = 0x2044fc20, 0x2044fc40
    for a, v, k in consts():
        if lo <= v < hi or any(s < v < s + n for s, n in chains) or v in (0x20367dd8,):
            print('const %-5s at %08x = %08x' % (k, a, v))
