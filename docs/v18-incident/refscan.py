"""Conservative reference scanner for the stock CX3 image (films plan helper).
refs(lo,hi) -> list of (addr, value, kind) for anything that could point into [lo,hi):
 branch targets (8/16/24 bit, incl. BL), SETH Rn + {OR3, ADD3, load/store disp} on Rn within 12 words,
 raw 32-bit big-endian values at ANY byte offset."""
import sys, struct, pickle, bisect, os
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
import review_menu as RM
d = RM.d
SECS = [(l, s, r) for l, s, r in RM.secs if l >= 0x20000000]
def sx(v, b): return v - (1 << b) if v & (1 << (b - 1)) else v
def words():
    for load, size, rom in SECS:
        base = rom + 0x200
        for a in range(load, load + (size & ~3), 4):
            yield a, struct.unpack('>I', d[a - load + base:a - load + base + 4])[0]
_cache = {}
def build():
    if _cache: return _cache
    br, se = [], []
    W = {}
    for a, w in words(): W[a] = w
    for a, w in W.items():
        h, l = w >> 16, w & 0xffff
        if h & 0x8000:
            op, sub = h >> 12, (h >> 4) & 0xf
            if op == 0xb and sub in (0, 1, 8, 9, 0xa, 0xb, 0xc, 0xd):
                br.append((a, (a + sx(l, 16) * 4) & 0xffffffff, 'b16'))
            elif (h >> 8) in (0xfc, 0xfd, 0xfe, 0xff):
                br.append((a, (a + sx(w & 0xffffff, 24) * 4) & 0xffffffff, 'b24'))
            if (h & 0xf0ff) == 0xd0c0:           # SETH Rn,#l
                rn = (h >> 8) & 0xf
                for k in range(1, 13):
                    w2 = W.get(a + 4 * k)
                    if w2 is None: break
                    h2, l2 = w2 >> 16, w2 & 0xffff
                    if not (h2 & 0x8000): continue
                    op2, sub2, src = h2 >> 12, (h2 >> 4) & 0xf, h2 & 0xf
                    if src != rn: 
                        if (h2 & 0xf0ff) == 0xd0c0 and ((h2 >> 8) & 0xf) == rn: break   # re-SETH of same reg
                        continue
                    if op2 == 0x8 and sub2 == 0xe:
                        se.append((a, (l << 16) | l2, 'seth+or3@%x' % (a + 4 * k)))
                    elif op2 == 0x8 and sub2 == 0xa:
                        se.append((a, ((l << 16) + sx(l2, 16)) & 0xffffffff, 'seth+add3@%x' % (a + 4 * k)))
                    elif op2 == 0xa and sub2 in (0, 2, 4, 8, 9, 0xa, 0xb, 0xc):
                        se.append((a, ((l << 16) + sx(l2, 16)) & 0xffffffff, 'seth+mem@%x' % (a + 4 * k)))
        else:
            for k, x in ((0, h), (2, l)):
                if (x & 0x7fff) >> 8 in (0x7c, 0x7d, 0x7e, 0x7f):
                    br.append((a + k, (a + sx(x & 0xff, 8) * 4) & 0xffffffff, 'b8'))
    _cache.update(br=br, se=se)
    return _cache
def raw_refs(lo, hi):
    out = []
    for load, size, rom in SECS:
        base = rom + 0x200
        blob = d[base:base + size]
        pref = set((v >> 8) for v in range(lo & ~0xff, hi + 0x100, 0x100))
        for p in pref:
            pb = struct.pack('>I', p << 8)[:3]
            i = blob.find(pb)
            while i >= 0:
                if i + 4 <= len(blob):
                    v = struct.unpack('>I', blob[i:i + 4])[0]
                    if lo <= v < hi: out.append((load + i, v, 'raw'))
                i = blob.find(pb, i + 1)
    return out
def refs(lo, hi, inside_ok=True):
    c = build()
    out = [(a, t, k) for a, t, k in c['br'] if lo <= t < hi]
    out += [(a, v, k) for a, v, k in c['se'] if lo <= v < hi]
    out += raw_refs(lo, hi)
    return sorted(set(out))
idx = None
def owner(a):
    global idx, fns
    if idx is None:
        idx = pickle.load(open(os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'film', 'idx.pkl'), 'rb'))
        fns = sorted(int(k[4:], 16) for k in idx)
    i = bisect.bisect_right(fns, a) - 1
    return 'FUN_%08x' % fns[i]
if __name__ == '__main__':
    for arg in sys.argv[1:]:
        lo, hi = [int(x, 16) for x in arg.split('-')] if '-' in arg else (int(arg, 16), int(arg, 16) + 1)
        print('== refs into %08x..%08x' % (lo, hi))
        for a, v, k in refs(lo, hi):
            tag = 'INSIDE' if lo <= a < hi else ''
            print('  %08x -> %08x  %-22s %s %s' % (a, v, k, owner(a), tag))
