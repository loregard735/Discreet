# Z-buffer preview renderer for STL files (numpy + matplotlib, no GUI needed).
# usage: python3 render_preview.py out.png ELEV AZIM file.stl:#color[:dx:dy:dz] ...
import sys, struct, numpy as np, matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt


def load(fn):
    b = open(fn, 'rb').read()
    if b[:5] == b'solid' and b'facet' in b[:300]:
        v = [list(map(float, l.split()[1:4])) for l in b.decode().splitlines() if l.strip().startswith('vertex')]
        return np.array(v).reshape(-1, 3, 3)
    n = struct.unpack('<I', b[80:84])[0]
    a = np.frombuffer(b[84:84 + n * 50], dtype=np.dtype([('n', '<3f4'), ('v', '<9f4'), ('a', '<u2')]))
    return a['v'].reshape(-1, 3, 3).astype(float)


def main():
    out, elev, azim = sys.argv[1], np.radians(float(sys.argv[2])), np.radians(float(sys.argv[3]))
    tris, cols = [], []
    for it in sys.argv[4:]:
        fn, col, *rest = it.split(':')
        off = np.array([float(x) for x in rest] + [0] * (3 - len(rest)))
        t = load(fn) + off
        tris.append(t); cols.append(np.tile(matplotlib.colors.to_rgb(col), (len(t), 1)))
    T = np.vstack(tris); C = np.vstack(cols)
    d = np.array([np.cos(elev) * np.cos(azim), np.cos(elev) * np.sin(azim), np.sin(elev)])
    r = np.cross([0, 0, 1.0], d); r /= np.linalg.norm(r); u = np.cross(d, r)
    P = np.stack([T @ r, T @ u, T @ d], -1)
    nrm = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0]); ln = np.linalg.norm(nrm, axis=1); ok = ln > 1e-12
    P, C, nrm = P[ok], C[ok], nrm[ok] / ln[ok, None]
    L = 0.6 * d + 0.5 * u + 0.3 * r; L /= np.linalg.norm(L)
    sh = 0.30 + 0.70 * np.abs(nrm @ L)
    W = 1100
    mn = P[:, :, :2].reshape(-1, 2).min(0); mx = P[:, :, :2].reshape(-1, 2).max(0)
    s = (W - 40) / max(mx - mn); H = int((mx[1] - mn[1]) * s) + 40
    XY = (P[:, :, :2] - mn) * s + 20; XY[:, :, 1] = H - XY[:, :, 1]
    Z = P[:, :, 2]
    zb = np.full((H, W), -1e18); img = np.ones((H, W, 3))
    for i in range(len(P)):
        (x0, y0), (x1, y1), (x2, y2) = XY[i]
        xa, xb = int(max(min(x0, x1, x2), 0)), int(min(max(x0, x1, x2) + 1, W - 1))
        ya, yb = int(max(min(y0, y1, y2), 0)), int(min(max(y0, y1, y2) + 1, H - 1))
        if xb < xa or yb < ya:
            continue
        den = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2)
        if abs(den) < 1e-12:
            continue
        gx, gy = np.meshgrid(np.arange(xa, xb + 1) + 0.5, np.arange(ya, yb + 1) + 0.5)
        a = ((y1 - y2) * (gx - x2) + (x2 - x1) * (gy - y2)) / den
        b = ((y2 - y0) * (gx - x2) + (x0 - x2) * (gy - y2)) / den
        c = 1 - a - b
        m = (a >= -1e-6) & (b >= -1e-6) & (c >= -1e-6)
        if not m.any():
            continue
        z = a * Z[i, 0] + b * Z[i, 1] + c * Z[i, 2]
        sub = zb[ya:yb + 1, xa:xb + 1]; w = m & (z > sub)
        sub[w] = z[w]; img[ya:yb + 1, xa:xb + 1][w] = C[i] * sh[i]
    valid = zb > -1e17
    zz = np.where(valid, zb, np.nan); g = np.zeros_like(zb)
    g[1:] = np.nan_to_num(np.abs(np.diff(zz, axis=0)), nan=99)
    g[:, 1:] = np.maximum(g[:, 1:], np.nan_to_num(np.abs(np.diff(zz, axis=1)), nan=99))
    img[(g > 3.6 / s) & valid] *= 0.45
    plt.imsave(out, np.clip(img, 0, 1))


if __name__ == '__main__':
    main()
