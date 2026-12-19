"""Film grain + vignette for the CX3 still path: integer reference model.

The M32R kernel (grain.S) must reproduce this BYTE FOR BYTE; the simulator test compares the two.
Everything is integer and depends only on (Y plane, w, h, grp, gs, vs, seed).

Per shot:
  1. xorshift32 state s = seed (0 -> 1).
  2. TILE 128x128 bytes: v = sum of 4 six-bit fields of one xorshift word (0..252, mean 126);
     GBLUR[gs] passes of a wrapped [1 2 1]/4 blur, rows then columns, rounding (+2)>>2;
     nq = clamp(((v - 126) * NS[passes]) >> 7 (arithmetic) + 8, 0, 15)    -> noise index, 8 = none.
  3. G table 16 x 256 (4 KB, fits the D-cache): a(y) = 64 + ((y*(255-y)*192) >> 14);
     d = ((n-8) * a * GAMP[gs] + 1024) >> 11 (arithmetic); G[n][y] = clamp(y + d, 0, 255).
  4. GV table 256 x u16: f = (i*(256+i)) >> 9; GV[i] = 256 - ((VK[vs] * f) >> 8).
  5. Image in 64x64 blocks.  At the start of every block row (y % 64 == 0) one xorshift word per block
     (left to right): ox = r & 63, oy = (r >> 8) & 63.  Noise of pixel (x, y) = TILE[oy + y%64][ox + x%64].
  6. Vignette per group of grp pixels (grp = 16 = 8 words [Y0 Y1 Cb Cr]; the last group may have 8 px):
     xg = x - x % grp; u = 2*xg - (w-1); v = 2*y - (h-1); d = u*u + v*v; dmax = (w-1)^2 + (h-1)^2;
     M = (255 << 16) // (dmax >> 8); i = min(((d >> 8) * M) >> 16, 255); gain = GV[i].
  7. y1 = (Y * gain) >> 8; out = G[noise][y1].
"""
import numpy as np

T = 128                      # tile side
B = 64                       # block side
GAMP = [0, 7, 11, 16]        # grain amplitude  (Y std in mid-tones ~ 0.37 * GAMP)
GBLUR = [0, 1, 1, 2]         # blur passes = grain size
NS = {1: 28, 2: 38}          # normalises the blurred noise to nq std ~ 3
VK = [0, 64, 110, 160]       # corner darkening / 256  (0, -0.4, -0.8, -1.4 EV)

M32 = 0xffffffff


class Rng:
    def __init__(self, seed):
        self.s = (seed & M32) or 1

    def next(self):
        s = self.s
        s ^= (s << 13) & M32
        s ^= s >> 17
        s ^= (s << 5) & M32
        self.s = s
        return s


def blur_wrap(a, axis):
    a = a.astype(np.int32)
    return ((np.roll(a, 1, axis) + 2 * a + np.roll(a, -1, axis) + 2) >> 2)


def make_tile(rng, gs):
    raw = np.empty(T * T, np.int32)
    for i in range(T * T):
        r = rng.next()
        raw[i] = (r & 63) + ((r >> 8) & 63) + ((r >> 16) & 63) + ((r >> 24) & 63)
    t = raw.reshape(T, T)
    p = GBLUR[gs]
    for _ in range(p):
        t = blur_wrap(t, 1)
        t = blur_wrap(t, 0)
    nq = ((t - 126) * NS[p]) >> 7
    return np.clip(nq + 8, 0, 15).astype(np.uint8)


def g_table(gs):
    y = np.arange(256, dtype=np.int64)
    a = 64 + ((y * (255 - y) * 192) >> 14)
    n = np.arange(16, dtype=np.int64)[:, None] - 8
    d = (n * a[None, :] * GAMP[gs] + 1024) >> 11
    return np.clip(y[None, :] + d, 0, 255).astype(np.uint8)


def gv_table(vs):
    i = np.arange(256, dtype=np.int64)
    f = (i * (256 + i)) >> 9
    return (256 - ((VK[vs] * f) >> 8)).astype(np.int64)


def gain_map(w, h, grp, vs):
    gv = gv_table(vs)
    dmax = (w - 1) ** 2 + (h - 1) ** 2
    M = (255 << 16) // (dmax >> 8)
    xg = np.arange(w) - np.arange(w) % grp
    u = 2 * xg - (w - 1)
    v = 2 * np.arange(h) - (h - 1)
    d = (u[None, :].astype(np.int64) ** 2) + (v[:, None].astype(np.int64) ** 2)
    i = np.minimum(((d >> 8) * M) >> 16, 255)
    return gv[i]


def noise_map(w, h, gs, seed):
    rng = Rng(seed)
    tile = make_tile(rng, gs) if gs else np.full((T, T), 8, np.uint8)
    nbx = (w + B - 1) // B
    out = np.empty((h, w), np.uint8)
    for by in range(0, h, B):
        offs = []
        for bx in range(nbx):
            r = rng.next()
            offs.append((r & 63, (r >> 8) & 63))
        rows = min(B, h - by)
        for bx, (ox, oy) in enumerate(offs):
            x0 = bx * B
            cols = min(B, w - x0)
            out[by:by + rows, x0:x0 + cols] = tile[oy:oy + rows, ox:ox + cols]
    return out


def apply_y(Y, grp, gs, vs, seed):
    """Y: uint8 (h, w) -> new uint8 Y"""
    h, w = Y.shape
    gain = gain_map(w, h, grp, vs)
    y1 = (Y.astype(np.int64) * gain) >> 8
    nq = noise_map(w, h, gs, seed)
    return g_table(gs)[nq, y1]


def apply_c(C, w, h, grp, vs, cgrp_x=2):
    """optional chroma vignette (C - 128) * gain >> 8 for a 4:2:2 C plane of shape (h, w//2) per component.
    The gain of chroma column k is the gain of luma pixel 2k."""
    gain = gain_map(w, h, grp, vs)[:, ::cgrp_x]
    c = C.astype(np.int64) - 128
    return (128 + ((c * gain) >> 8)).astype(np.uint8)


# per film row (1..23) defaults: (grain 0-3, vignette 0-3)
FILM_FX = {
    'Velvia': (1, 1), 'Provia': (1, 1), 'Setting': (0, 0), 'Tri-X': (3, 2), 'Ektar': (1, 1),
    'Astia': (1, 1), 'Superia': (2, 1), 'Ptra160': (1, 1), 'Ptra400': (2, 1), 'Ptra800': (3, 1),
    'Reala': (1, 1), 'Sup200': (2, 1), 'Elite': (1, 1), 'Vista': (2, 1), 'Sensia': (1, 1),
    'X-Pro': (2, 3), 'Ultra': (2, 2), 'Acros': (1, 1), 'Neo1600': (3, 2), 'HP5': (3, 2),
    'Pola672': (2, 3), '400H': (2, 1), 'Portrait': (1, 1),
    # 12-18 v18 films (build flag 'more')
    'HG1600': (3, 1), 'EBX100': (1, 1), 'Kchrome': (1, 2), 'E100VS': (1, 1), 'Polachr': (2, 2), 'Precisa': (1, 1),
    'Sup400': (2, 1), 'T3200': (3, 2), 'APX25': (1, 1), 'FP3000': (2, 2), 'Rollei': (2, 2), 'BW400': (2, 1),
}


def apply_yuyv(buf, w, h, gs, vs, seed):
    """buf: uint8 (h, pitch), each line = w/2 words [Y0 Y1 Cb Cr] (the CX3 developed frame).
    Y: as apply_y (vignette groups of 16 px = 8 words).  Cb/Cr: C' = ((C * g) >> 8) + 128 - (g >> 1)
    (= 128 + (C - 128) g / 256 for even g; leaves 128 at 128 for every g).  Returns a new array."""
    out = buf.copy()
    a = buf[:, :2 * w]
    Y = np.empty((h, w), np.uint8)
    Y[:, 0::2] = a[:, 0::4]
    Y[:, 1::2] = a[:, 1::4]
    Y2 = apply_y(Y, 16, gs, vs, seed)
    g = gain_map(w, h, 16, vs)[:, 0::2]
    o = out[:, :2 * w]
    o[:, 0::4] = Y2[:, 0::2]
    o[:, 1::4] = Y2[:, 1::2]
    for k in (2, 3):
        c = a[:, k::4].astype(np.int64)
        o[:, k::4] = (((c * g) >> 8) + 128 - (g >> 1)).astype(np.uint8)
    return out
