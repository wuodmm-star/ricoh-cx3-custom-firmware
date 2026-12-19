"""judge the hook simulator run (out.bin from build.sh) against model.py and the expected call sequence"""
import struct, sys, os
import numpy as np
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import model as M
IMG = 0x20900000; W, H, P = 320, 240, 640
FX = {'tri': (3, 2), 'xpro': (2, 3), 'velvia': (1, 1)}
# name, effect or None, expected call log, aspect, old priority, (w, h, first row)
OK = 'WHTpiSmiSGR'
CASES = [('Tri-X normal', 'tri', OK, 0, 27, (W, H, 0)), ('continuous', None, 'R', 0, None, None),
         ('scene 0x15', None, 'R', 0, None, None), ('scene 5', None, 'R', 0, None, None), ('Setting row', None, 'R', 0, None, None),
         ('NR sem busy', None, 'WHTR', 0, None, None), ('row/code mismatch -> Velvia', 'velvia', OK, 0, 27, (W, H, 0)),
         ('0x61 + 1:1', None, 'R', 3, None, None), ('0x61 + 3:2', 'xpro', OK, 1, 27, (W, H, 0)),
         ('scratch too small', None, 'WHR', 0, None, None), ('X-Pro getpri<0', 'xpro', 'WHTpfiSmiSGR', 0, 30, (W, H, 0)),
         ('row 0 code 12 -> Velvia', 'velvia', OK, 0, 27, (W, H, 0)),
         ('RAW + JPEG', None, 'R', 0, None, None), ('base not 0x8', None, 'WHR', 0, None, None),
         ('NR buffer not 0x8', None, 'WHR', 0, None, None), ('window 1 row too tall', None, 'WHR', 0, None, None),
         ('3:2 crop rows 20..219', 'tri', OK, 1, 27, (W, 200, 20)), ('crop 1 row past end', None, 'WHR', 1, None, None),
         ('1:1 232 wide (8-px edge)', 'tri', OK, 3, 27, (232, H, 0))]
d = open(sys.argv[1], 'rb').read(); o = 0; fails = 0
for name, fx, log, asp, oldp, win in CASES:
    hd = struct.unpack('>34I', d[o:o + 136]); o += 136
    a = np.frombuffer(d[o:o + P * H], np.uint8).reshape(H, P); o += P * H
    b = np.frombuffer(d[o:o + P * H], np.uint8).reshape(H, P); o += P * H
    ret, r8, *r9_13, spd = hd[:8]
    rec = hd[8:]
    lg = bytes(struct.pack('>4I', *rec[21:25]))[:rec[25]].decode()
    errs = []
    if ret != 0x55: errs.append('return %x' % ret)
    if r8 != IMG or list(r9_13) != [0x40404009 + i for i in range(5)] or spd: errs.append('regs/sp after return')
    if rec[0] != 1 or rec[1] != IMG or rec[2] != IMG or list(rec[3:8]) != [0x40404009 + i for i in range(5)]:
        errs.append('resize call: count %d r4 %x r8..r13 %s' % (rec[0], rec[1], [hex(x) for x in rec[2:8]]))
    if lg != log: errs.append('call log %s want %s' % (lg, log))
    if fx:
        gs, vs = FX[fx]
        ww, hh, r0 = win
        e = a.copy()
        e[r0:r0 + hh] = M.apply_yuyv(a[r0:r0 + hh], ww, hh, gs, vs, 1000 ^ IMG)
        if rec[8] != 1 or rec[9] != 3000 or rec[10] != 1: errs.append('semaphore take %d (%d) give %d' % tuple(rec[8:11]))
        if rec[11] != 2 or rec[12:16] != (0x1b, 60, 0x1b, oldp): errs.append('priority %s' % (rec[11:16],))
        if rec[16] != (8 << 8 | asp): errs.append('size args %x' % rec[16])
    else:
        e = a
        if rec[10] or rec[11]: errs.append('give/setpri on a skipped shot')
    if not np.array_equal(b, e): errs.append('frame DIFF %d bytes' % int((b != e).sum()))
    print('%-28s %s  log %-13s %s' % (name, ('g%d v%d' % FX[fx]) if fx else 'skip ', lg, 'OK' if not errs else 'FAIL ' + '; '.join(errs)))
    fails += bool(errs)
print('ALL OK' if not fails else 'FAILURES %d' % fails)
