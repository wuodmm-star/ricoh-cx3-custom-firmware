"""Which existing tone curve suits an extra film best?  Fit its chroma gains with the curve fixed
to each already-used film curve and report the model error against the full LUT.
usage: python film/fit_shared.py <HaldCLUT.zip> "<lut path in zip>" """
import os
import sys, zipfile
import numpy as np
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'film'))
import fit_luts as FL

def fit_fixed(lut, curve):
    """same as FL.fit (colour) but with a given tone curve"""
    g = np.arange(256, dtype=float)
    p = {'mono': False, 'curve': np.asarray(curve, float)}
    grey = FL.apply_lut(lut, np.repeat(g[:, None], 3, 1))
    _, cg = FL.to_ycc(grey)
    p['off'] = cg[40:220].mean()
    s = np.linspace(8, 247, 40)
    rgb = np.stack(np.meshgrid(s, s, s, indexing='ij'), -1).reshape(-1, 3)
    tgt = FL.apply_lut(lut, rgb)
    y0, c0 = FL.to_ycc(np.interp(rgb, g, p['curve']))
    _, ct = FL.to_ycc(tgt)
    keep = (np.abs(c0) > 6) & (np.abs(c0) < 70) & (y0 > 25) & (y0 < 235) & (tgt.min(1) > 2) & (tgt.max(1) < 253)
    c0, ct = c0[keep], ct[keep] - p['off']
    k0, k1, f = FL.sector_w(c0)
    NS = FL.NS
    A = np.zeros((len(c0), NS), complex)
    A[np.arange(len(c0)), k0] = 1 - f
    A[np.arange(len(c0)), k1] += f
    A = A * c0[:, None]
    lam = 0.3 * np.abs(c0).mean()
    D = (np.eye(NS) - np.roll(np.eye(NS), 1, 1)) * lam * np.sqrt(len(c0) / NS)
    z, *_ = np.linalg.lstsq(np.vstack([A, D]), np.concatenate([ct, np.zeros(NS)]), rcond=None)
    p['z'] = z
    return p

def err(lut, p, img):
    return float(np.abs(np.clip(FL.model(p, img), 0, 255) - FL.apply_lut(lut, img)).mean())
