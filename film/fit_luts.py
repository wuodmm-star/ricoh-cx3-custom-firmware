# Fit what the CX3 colour pipeline can do (one tone curve, a Cb/Cr offset and a
# complex chroma gain per 24 hue sectors) to open-source film HaldCLUTs
# (RawTherapee Film Simulation Collection, CC BY-SA 4.0), then preview
#   original | full LUT | camera-feasible fit
# Usage: python fit_luts.py <HaldCLUT.zip>
import io, json, sys, zipfile
import numpy as np
from PIL import Image, ImageDraw, ImageFont

FILMS = [  # (label, zip path, input shot)
    ('Fuji Provia 100F', 'HaldCLUT/Color/Fuji/Fuji Provia 100F.png'),
    ('Fuji Velvia 50', 'HaldCLUT/Color/Fuji/Fuji Velvia 50.png'),
    ('Fuji Astia 100F', 'HaldCLUT/Color/Fuji/Fuji Astia 100F.png'),
    ('Fuji 400H', 'HaldCLUT/Color/Fuji/Fuji 400H 2.png'),
    ('Fuji Superia 400', 'HaldCLUT/Color/Fuji/Fuji Superia 400 2.png'),
    ('Kodak Portra 400', 'HaldCLUT/Color/Kodak/Kodak Portra 400 2.png'),
    ('Kodak Ektar 100', 'HaldCLUT/Color/Kodak/Kodak Ektar 100.png'),
    ('Kodak Tri-X 400', 'HaldCLUT/Black-and-White/Kodak/Kodak TRI-X 400 2.png'),
    ('Fuji Acros 100', 'HaldCLUT/Black-and-White/Fuji/Fuji Neopan Acros 100.png'),
]
NS = 24


def load_hald(z, name):
    a = np.asarray(Image.open(io.BytesIO(z.read(name))).convert('RGB'), np.float32)
    n = round(a.shape[0] ** (2 / 3))  # cube size (144 for level 12)
    return a.reshape(n, n, n, 3)       # [b][g][r]


def apply_lut(lut, rgb):
    n = lut.shape[0]
    p = np.clip(rgb, 0, 255) / 255 * (n - 1)
    i0 = np.minimum(p.astype(int), n - 2)
    f = p - i0
    out = 0
    for db in (0, 1):
        for dg in (0, 1):
            for dr in (0, 1):
                w = ((f[..., 2] if db else 1 - f[..., 2]) * (f[..., 1] if dg else 1 - f[..., 1])
                     * (f[..., 0] if dr else 1 - f[..., 0]))
                out = out + w[..., None] * lut[i0[..., 2] + db, i0[..., 1] + dg, i0[..., 0] + dr]
    return out


def to_ycc(rgb):
    y = rgb @ np.array([0.299, 0.587, 0.114])
    return y, (rgb[..., 2] - y) * 0.564 + 1j * (rgb[..., 0] - y) * 0.713


def from_ycc(y, c):
    cb, cr = c.real, c.imag
    return np.stack([y + 1.403 * cr, y - 0.344 * cb - 0.714 * cr, y + 1.773 * cb], -1)


def sector_w(c):
    """linear interpolation weights between the 24 sector centres"""
    h = (np.angle(c) % (2 * np.pi)) / (2 * np.pi) * NS - 0.5
    k0 = np.floor(h).astype(int) % NS
    f = h - np.floor(h)
    return k0, (k0 + 1) % NS, f


def model(p, rgb):
    t = np.interp(rgb, np.arange(256), p['curve'])
    y, c = to_ycc(t)
    if p['mono']:
        return np.repeat(np.interp(y, np.arange(256), p['ycurve'])[..., None], 3, -1)
    k0, k1, f = sector_w(c)
    z = p['z'][k0] * (1 - f) + p['z'][k1] * f
    return from_ycc(y, c * z + p['off'])


def fit(lut, mono):
    g = np.arange(256, dtype=float)
    grey = apply_lut(lut, np.repeat(g[:, None], 3, 1))
    p = {'mono': mono}
    if mono:
        p['curve'] = g
        # mono path: Y of the input -> output grey level
        yy, _ = to_ycc(np.repeat(g[:, None], 3, 1))
        p['ycurve'] = np.maximum.accumulate(grey.mean(1))
        return p
    p['curve'] = np.maximum.accumulate(grey.mean(1))
    _, cg = to_ycc(grey)
    p['off'] = cg[40:220].mean()
    # chroma samples on a grid, mid luminance, real colours
    s = np.linspace(8, 247, 40)
    rgb = np.stack(np.meshgrid(s, s, s, indexing='ij'), -1).reshape(-1, 3)
    tgt = apply_lut(lut, rgb)
    y0, c0 = to_ycc(np.interp(rgb, g, p['curve']))
    _, ct = to_ycc(tgt)
    keep = (np.abs(c0) > 6) & (np.abs(c0) < 70) & (y0 > 25) & (y0 < 235) & (tgt.min(1) > 2) & (tgt.max(1) < 253)
    c0, ct = c0[keep], ct[keep] - p['off']
    k0, k1, f = sector_w(c0)
    A = np.zeros((len(c0), NS), complex)
    A[np.arange(len(c0)), k0] = 1 - f
    A[np.arange(len(c0)), k1] += f
    A = A * c0[:, None]
    lam = 0.3 * np.abs(c0).mean()  # smoothness between neighbouring sectors
    D = (np.eye(NS) - np.roll(np.eye(NS), 1, 1)) * lam * np.sqrt(len(c0) / NS)
    z, *_ = np.linalg.lstsq(np.vstack([A, D]), np.concatenate([ct, np.zeros(NS)]), rcond=None)
    p['z'] = z
    return p


def main(zpath):
    z = zipfile.ZipFile(zpath)
    W = 640
    shot = Image.open('shots/RIMG0001.JPG').convert('RGB')
    shot = np.asarray(shot.resize((W, W * shot.height // shot.width), Image.LANCZOS), float)
    h = shot.shape[0]
    font = ImageFont.truetype('C:/Windows/Fonts/msyh.ttc', 22)
    sheet = Image.new('RGB', (W * 3, (h + 34) * len(FILMS)), 'white')
    d = ImageDraw.Draw(sheet)
    report = {}
    for r, (label, name) in enumerate(FILMS):
        lut = load_hald(z, name)
        mono = 'Black-and-White' in name
        p = fit(lut, mono)
        full = apply_lut(lut, shot)
        cam = model(p, shot)
        err = np.abs(full - cam).mean()
        y = r * (h + 34)
        for col, (im, t) in enumerate([(shot, '原片 (标准)'), (full, label + ' 完整LUT'),
                                       (cam, f'相机能做到的 (平均误差 {err:.1f}/255)')]):
            sheet.paste(Image.fromarray(np.clip(im, 0, 255).astype(np.uint8)), (col * W, y + 34))
            d.text((col * W + 8, y + 4), t, fill='black', font=font)
        report[label] = {'err': round(float(err), 2),
                         'curve33': [round(float(v), 1) for v in np.interp(np.arange(33) * 8, np.arange(256),
                                                                          p['ycurve' if mono else 'curve'])]}
        if not mono:
            report[label]['offset_cb_cr'] = [round(p['off'].real, 1), round(p['off'].imag, 1)]
            report[label]['sector_gain'] = [round(float(v), 2) for v in np.abs(p['z'])]
            report[label]['sector_hue_deg'] = [round(float(v), 1) for v in np.degrees(np.angle(p['z']))]
        print(label, 'err', round(float(err), 2))
    sheet.save('film/lut_fit_sheet.jpg', quality=88)
    json.dump(report, open('film/lut_fit.json', 'w'), indent=1, ensure_ascii=False)


if __name__ == '__main__':
    main(sys.argv[1])
