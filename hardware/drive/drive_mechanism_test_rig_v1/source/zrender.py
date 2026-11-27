"""Tiny numpy z-buffer renderer for previews."""
import numpy as np
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt


def look(elev, azim):
    e, a = np.radians(elev), np.radians(azim)
    d = np.array([np.cos(e) * np.cos(a), np.cos(e) * np.sin(a), np.sin(e)])  # towards camera
    up = np.array([0, 0, 1.0])
    r = np.cross(up, d); r /= np.linalg.norm(r)
    u = np.cross(d, r)
    return r, u, d


def render(parts, W=900, H=640, elev=30, azim=-60, light=(0.4, -0.6, 0.9), pad=0.06, bounds=None):
    r, u, d = look(elev, azim)
    L = np.array(light, float); L /= np.linalg.norm(L)
    tris, cols = [], []
    for man, color, alpha in parts:
        m = man.to_mesh(); v = np.asarray(m.vert_properties)[:, :3]; f = np.asarray(m.tri_verts)
        t = v[f]
        n = np.cross(t[:, 1] - t[:, 0], t[:, 2] - t[:, 0]); n /= (np.linalg.norm(n, axis=1, keepdims=True) + 1e-12)
        s = 0.35 + 0.65 * np.clip(n @ L, 0, 1) * 0.9 + 0.1 * np.clip(n @ d, 0, 1)
        c = np.clip(np.array(matplotlib.colors.to_rgb(color))[None] * s[:, None], 0, 1)
        tris.append(t); cols.append(c)
    T = np.concatenate(tris); C = np.concatenate(cols)
    P = np.stack([T @ r, T @ u, T @ d], axis=-1)  # screen x, y, depth (bigger = closer)
    allp = P.reshape(-1, 3) if bounds is None else bounds
    xmin, ymin = allp[:, 0].min(), allp[:, 1].min(); xmax, ymax = allp[:, 0].max(), allp[:, 1].max()
    sc = min(W * (1 - 2 * pad) / (xmax - xmin), H * (1 - 2 * pad) / (ymax - ymin))
    ox = W / 2 - sc * (xmin + xmax) / 2; oy = H / 2 + sc * (ymin + ymax) / 2
    X = P[..., 0] * sc + ox; Y = oy - P[..., 1] * sc; Z = P[..., 2]
    img = np.ones((H, W, 3)); zb = np.full((H, W), -1e9)
    for i in range(len(X)):
        x0, x1, x2 = X[i]; y0, y1, y2 = Y[i]
        bx0 = max(int(np.floor(min(x0, x1, x2))), 0); bx1 = min(int(np.ceil(max(x0, x1, x2))), W - 1)
        by0 = max(int(np.floor(min(y0, y1, y2))), 0); by1 = min(int(np.ceil(max(y0, y1, y2))), H - 1)
        if bx1 < bx0 or by1 < by0:
            continue
        den = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2)
        if abs(den) < 1e-12:
            continue
        xs, ys = np.meshgrid(np.arange(bx0, bx1 + 1) + 0.5, np.arange(by0, by1 + 1) + 0.5)
        a = ((y1 - y2) * (xs - x2) + (x2 - x1) * (ys - y2)) / den
        b = ((y2 - y0) * (xs - x2) + (x0 - x2) * (ys - y2)) / den
        c = 1 - a - b
        mask = (a >= 0) & (b >= 0) & (c >= 0)
        if not mask.any():
            continue
        z = a * Z[i, 0] + b * Z[i, 1] + c * Z[i, 2]
        sub = zb[by0:by1 + 1, bx0:bx1 + 1]
        upd = mask & (z > sub)
        sub[upd] = z[upd]
        img[by0:by1 + 1, bx0:bx1 + 1][upd] = C[i]
    return img
