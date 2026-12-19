"""compare the simulator output with model.py (needs numpy in the WSL python)"""
import struct, sys, os
import numpy as np
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import model as M
d = open(sys.argv[1], 'rb').read(); o = 0; fails = 0
while o < len(d):
    w, h, p, gs, vs, seed, ret, ok = struct.unpack('>8I', d[o:o + 32]); o += 32
    a = np.frombuffer(d[o:o + p * h], np.uint8).reshape(h, p); o += p * h
    b = np.frombuffer(d[o:o + p * h], np.uint8).reshape(h, p); o += p * h
    valid = w % 8 == 0 and w >= 16 and 16 <= h <= 8192 and (gs or vs) and p >= 2 * w
    if valid:
        e = M.apply_yuyv(a, w, h, gs, vs, seed)
    else:
        e = a
    same = np.array_equal(b, e)
    nd = int((b != e).sum())
    msg = '%dx%d p%d g%d v%d seed %d: ret %d (want %d) regs %s, output %s' % (
        w, h, p, gs, vs, seed, ret, 0 if valid else 1, 'ok' if ok else 'BAD',
        'MATCH' if same else 'DIFF %d bytes' % nd)
    if not same or ret != (0 if valid else 1) or not ok: fails += 1
    if valid: msg += ', changed %d bytes, pad untouched %s' % (int((b[:, :2 * w] != a[:, :2 * w]).sum()), np.array_equal(b[:, 2 * w:], a[:, 2 * w:]))
    print(msg)
print('ALL OK' if fails == 0 else 'FAILURES %d' % fails)
