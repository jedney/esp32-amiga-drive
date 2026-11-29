"""Assembly-guide helpers: bought-part models, an outlined z-buffer renderer with a 3D->pixel
projection, and matplotlib annotation helpers. Module coordinates (x = disk x, y = into the drive,
z = up from the base underside)."""
import math, os, sys
import numpy as np
import manifold3d as m3
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.patches import FancyArrowPatch

MOD = os.environ.get('MODULE_SRC', os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'source'))
sys.path.insert(0, MOD)
from module import *          # noqa: E402,F401
from cadlib import box, cyl_z, union, on_bed   # noqa: E402


def lever_print(angle):
    """lever as printed (hub face down), as export.py does"""
    return on_bed(lever(angle).rotate([0, 90, 0]))

# ------------------------------------------------------------------ mesh container
class Mesh:
    def __init__(self, V, F):
        self.V = np.asarray(V, float); self.F = np.asarray(F, int)

    @staticmethod
    def of(obj):
        if isinstance(obj, Mesh):
            return obj
        m = obj.to_mesh()
        return Mesh(np.asarray(m.vert_properties)[:, :3], np.asarray(m.tri_verts))

    def translate(self, t):
        return Mesh(self.V + np.asarray(t, float), self.F)

    def rotate(self, axis, deg, about=(0, 0, 0)):
        a = math.radians(deg); c, s = math.cos(a), math.sin(a)
        R = {'x': [[1, 0, 0], [0, c, -s], [0, s, c]], 'y': [[c, 0, s], [0, 1, 0], [-s, 0, c]],
             'z': [[c, -s, 0], [s, c, 0], [0, 0, 1]]}[axis]
        p = np.asarray(about, float)
        return Mesh((self.V - p) @ np.array(R).T + p, self.F)


def merge(meshes):
    V, F, off = [], [], 0
    for m in meshes:
        m = Mesh.of(m); V.append(m.V); F.append(m.F + off); off += len(m.V)
    return Mesh(np.concatenate(V), np.concatenate(F))


def tube(pts, r, sides=8, caps=True):
    """sweep a circle of radius r along a polyline"""
    P = np.asarray(pts, float); n = len(P)
    T = np.gradient(P, axis=0); T /= np.linalg.norm(T, axis=1, keepdims=True) + 1e-12
    ref = np.array([0, 0, 1.0]) if abs(T[0][2]) < 0.9 else np.array([1.0, 0, 0])
    N = np.cross(T[0], ref); N /= np.linalg.norm(N); frames = []
    for i in range(n):                      # parallel transport
        if i:
            N = N - np.dot(N, T[i]) * T[i]; N /= np.linalg.norm(N) + 1e-12
        B = np.cross(T[i], N); frames.append((N.copy(), B))
    ang = np.linspace(0, 2 * np.pi, sides, endpoint=False)
    V = np.array([P[i] + r * (np.cos(a) * frames[i][0] + np.sin(a) * frames[i][1]) for i in range(n) for a in ang])
    F = []
    for i in range(n - 1):
        for j in range(sides):
            a, b = i * sides + j, i * sides + (j + 1) % sides
            c, d = a + sides, b + sides
            F += [[a, b, d], [a, d, c]]
    if caps:
        V = np.vstack([V, P[0], P[-1]]); c0, c1 = len(V) - 2, len(V) - 1
        for j in range(sides):
            F.append([c0, (j + 1) % sides, j])
            F.append([c1, (n - 1) * sides + j, (n - 1) * sides + (j + 1) % sides])
    return Mesh(V, F)


def helix(rm, z0, z1, turns, seg=14, phase=0.0):
    t = np.linspace(0, turns, int(turns * seg) + 1)
    return np.stack([rm * np.cos(2 * np.pi * t + phase), rm * np.sin(2 * np.pi * t + phase), z0 + (z1 - z0) * t / turns], 1)


# ------------------------------------------------------------------ bought parts (axis-aligned, local)
def pin(L, d=3.0):
    """steel dowel pin along +z from 0..L with small chamfers"""
    c = 0.3
    return union([cyl_z(0, 0, d / 2 - c, 0, L), cyl_z(0, 0, d / 2, c, L - c)])


def screw(L, d=2.5, head_d=4.6, head_h=1.7):
    """pan-head screw, head on top at z = 0..head_h, shank down to -L"""
    parts = [cyl_z(0, 0, head_d / 2, 0, head_h)]
    pitch = 0.45; z = -L
    while z < -0.05:
        parts.append(cyl_z(0, 0, d / 2, z, z + pitch * 0.55))
        parts.append(cyl_z(0, 0, d / 2 - 0.2, z, min(z + pitch, 0)))
        z += pitch
    s = union(parts)
    slot = union([box(-0.35, 0.35, -1.7, 1.7, head_h - 0.7, head_h + 1), box(-1.7, 1.7, -0.35, 0.35, head_h - 0.7, head_h + 1)])
    return s - slot


def insert(L=4.0, od=3.6, bore=2.5):
    """knurled brass heat-set insert, z 0..L"""
    teeth = 14; pts = []
    for i in range(teeth * 2):
        a = math.pi * i / teeth; r = od / 2 if i % 2 == 0 else od / 2 - 0.3
        pts.append((r * math.cos(a), r * math.sin(a)))
    body = m3.Manifold.extrude(m3.CrossSection([pts]), L)
    band = cyl_z(0, 0, od / 2 - 0.3, L * 0.45, L * 0.6)
    return (body - box(-5, 5, -5, 5, L * 0.45, L * 0.6)) + band - cyl_z(0, 0, bore / 2, -1, L + 1)


def ext_spring(span, od=6.35, wire=0.71, stretch_body=None):
    """extension spring along +y; hook (loop) centres at y = 0 and y = span, axis at z = 0"""
    rm = (od - wire) / 2
    loop_c0, loop_c1 = 0.0, span
    b0, b1 = loop_c0 + rm, loop_c1 - rm          # body runs between the loops
    turns = max(4.0, (b1 - b0) / (wire * 1.05)) if stretch_body is None else stretch_body
    h = helix(rm, b0, b1, turns, seg=12)                 # local z = along spring
    body = h[:, [0, 2, 1]]                               # -> y along spring, (x, z) round it
    # loops in the y-z plane (a pin through them runs along x)
    a = np.linspace(0.0, 2 * np.pi * 0.9, 30)
    l0 = np.stack([np.zeros_like(a), loop_c0 + rm * np.cos(a), rm * np.sin(a)], 1)
    l1 = np.stack([np.zeros_like(a), loop_c1 - rm * np.cos(a), rm * np.sin(a)], 1)
    return merge([tube(body, wire / 2, 6), tube(l0, wire / 2, 6), tube(l1, wire / 2, 6),
                  tube([l0[-1], body[0]], wire / 2, 6), tube([body[-1], l1[-1]], wire / 2, 6)])


def torsion_spring(od=7.87, wire=0.91, turns=4.5, a0=0.0, leg0=31.8, leg1=31.8, a_leg1=None, z0=0.0):
    """torsion spring on the z axis; legs run straight out from the coil ends.
    a0: angle of the first leg (deg); the second leg leaves after `turns`; a_leg1 overrides its direction"""
    rm = (od - wire) / 2
    z1 = z0 + turns * wire * 1.1
    h = helix(rm, z0 + wire / 2, z1, turns, seg=16, phase=math.radians(a0))
    e0, e1 = h[0], h[-1]
    d0 = np.array([math.cos(math.radians(a0)), math.sin(math.radians(a0)), 0])
    a1 = a0 + turns * 360 if a_leg1 is None else a_leg1
    d1 = np.array([math.cos(math.radians(a1)), math.sin(math.radians(a1)), 0])
    L0 = [e0, e0 + d0 * (leg0 - rm)]
    L1 = [e1, e1 + d1 * (leg1 - rm)]
    return merge([tube(h, wire / 2, 6), tube(L0, wire / 2, 6), tube(L1, wire / 2, 6)])


def comp_spring(od=4.19, L=24.1, wire=0.36, coils=18):
    """compression spring along +z, closed ends"""
    rm = (od - wire) / 2
    end = wire * 2
    p0 = helix(rm, wire / 2, wire / 2 + end, 2.0, seg=14)
    p1 = helix(rm, p0[-1][2], L - wire / 2 - end, coils - 4, seg=14, phase=0)
    p2 = helix(rm, p1[-1][2], L - wire / 2, 2.0, seg=14)
    pts = np.vstack([p0, p1[1:], p2[1:]])
    return tube(pts, wire / 2, 6)


def led(bent=False):
    """ZD0230: lens face at y = 0, body towards +y, leads out the back (anode +x, longer)"""
    b = box(-2.485, 2.485, 0, 6.2, -0.99, 0.99)
    f = box(-2.51, 2.51, 6.2, 7.2, -1.4, 1.4)
    leads = []
    for dx, L in ((1.27, 26.0), (-1.27, 25.0)):
        if bent:
            leads.append(box(dx - 0.25, dx + 0.25, 7.2, 9.4, -0.25, 0.25))
            leads.append(box(dx - 0.25, dx + 0.25, 8.9, 9.4, -L + 2.2, 0.25))
        else:
            leads.append(box(dx - 0.25, dx + 0.25, 7.2, 7.2 + L, -0.25, 0.25))
    return union([b, f]), union(leads)


def rc522_board():
    """RC522 MINI in board frame: u along x (0 = far end, header at 37.5), v along y, antenna side up (z 0..1.6).
    returns dict of coloured pieces"""
    pcb = box(0, 37.5, 0, 25.0, 0, 1.6)
    holes = [cyl_z(u, v, 1.1, -1, 3) for u, v in ((2.25, 2.0), (2.25, 23.0), (35.25, 2.0), (8.8, 5.8), (8.8, 19.2), (29.1, 12.1))]
    pcb = pcb - union(holes)
    coil = box(3.0, 33.0, 1.5, 23.5, 1.6, 1.64) - box(5.0, 31.0, 3.5, 21.5, 1.5, 2)
    chip = box(15.2, 20.8, 9.7, 15.3, -0.9, 0)
    xtal = box(17.6, 21.2, 4.6, 6.6, -0.8, 0)
    parts_ = union([box(4.2, 6.5, 6 + i * 2.1, 7.2 + i * 2.1, -0.55, 0) for i in range(7)] + [box(7.8, 11.6, 9 + i * 3.4, 11.8 + i * 3.4, -1.0, 0) for i in range(2)])
    hdr = box(34.9, 37.4, 1.5, 23.5, -2.54, 0)
    pins_, housings, wires = [], [], []
    cols = ['#d23c3c', '#e08a2b', '#e6d02a', '#3aa84a', '#3a6fd2', '#222222', '#8a4fc8', '#f2f2f2']
    for i in range(8):
        v = 2.1 + i * 2.54
        pins_.append(box(37.4, 41.5, v - 0.32, v + 0.32, -1.6, -0.96))
        pins_.append(box(36.0, 36.6, v - 0.32, v + 0.32, 0, 1.8))            # tail on the antenna side
        housings.append(box(41.0, 55.0, v - 1.25, v + 1.25, -2.55, 0.0))
        wires.append((cols[i], tube([[55, v, -1.27], [62, v, -1.27], [70, v, -2.5 - i * 0.6], [80, v + (i - 3.5) * 1.4, -6 - i * 0.6]], 0.55, 6)))
    return {'pcb': pcb, 'coil': coil, 'chips': union([chip, xtal, parts_]), 'header': hdr,
            'pins': union(pins_), 'housings': union(housings), 'wires': wires}


def disk():
    d = box(0.2, 89.8, 0.2, 93.7, 0, 3.3)
    shutter = box(30, 60, 78, 93.75, 3.3, 3.32)
    label = box(11, 79, 0.2, 54, 3.3, 3.31)
    return d, shutter, label


# ------------------------------------------------------------------ renderer
def _edges(idb, zb, nb, zth):
    e = np.zeros(idb.shape, bool)
    for dy, dx in ((0, 1), (1, 0)):
        a = (slice(0, idb.shape[0] - dy), slice(0, idb.shape[1] - dx))
        b = (slice(dy, None), slice(dx, None))
        diff = (idb[a] != idb[b]) | (np.abs(zb[a] - zb[b]) > zth) | ((nb[a] * nb[b]).sum(-1) < 0.82)
        e[a] |= diff
    return e


def render(parts, W=1400, H=1000, elev=28, azim=-125, extra=(), pad=0.05, ss=2, light=(0.45, -0.55, 0.85), edges=True):
    """parts: list of (mesh-like, colour). Returns (image, proj) where proj(xyz) -> pixel (x, y)."""
    e, a = np.radians(elev), np.radians(azim)
    d = np.array([np.cos(e) * np.cos(a), np.cos(e) * np.sin(a), np.sin(e)])
    up = np.array([0, 0, 1.0]); r = np.cross(up, d); r /= np.linalg.norm(r); u = np.cross(d, r)
    L = np.array(light, float); L /= np.linalg.norm(L)
    Ts, Cs, Ns, Is = [], [], [], []
    for k, (obj, col) in enumerate(parts):
        m = Mesh.of(obj); T = m.V[m.F]
        n = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0]); n /= np.linalg.norm(n, axis=1, keepdims=True) + 1e-12
        rgb = np.array(matplotlib.colors.to_rgb(col))
        s = 0.42 + 0.5 * np.clip(n @ L, 0, 1) + 0.18 * np.clip(n @ d, 0, 1)
        Ts.append(T); Cs.append(np.clip(rgb[None] * s[:, None], 0, 1)); Ns.append(n); Is.append(np.full(len(T), k))
    T = np.concatenate(Ts); C = np.concatenate(Cs); N = np.concatenate(Ns); I = np.concatenate(Is)
    P = np.stack([T @ r, T @ u, T @ d], -1)
    pts = P.reshape(-1, 3)
    if len(extra):
        E = np.asarray(extra, float); pts = np.vstack([pts, np.stack([E @ r, E @ u, E @ d], -1)])
    Wp, Hp = W * ss, H * ss
    xmin, ymin = pts[:, 0].min(), pts[:, 1].min(); xmax, ymax = pts[:, 0].max(), pts[:, 1].max()
    sc = min(Wp * (1 - 2 * pad) / (xmax - xmin), Hp * (1 - 2 * pad) / (ymax - ymin))
    ox = Wp / 2 - sc * (xmin + xmax) / 2; oy = Hp / 2 + sc * (ymin + ymax) / 2
    X = P[..., 0] * sc + ox; Y = oy - P[..., 1] * sc; Z = P[..., 2]
    img = np.ones((Hp, Wp, 3)); zb = np.full((Hp, Wp), -1e9); idb = np.full((Hp, Wp), -1); nb = np.zeros((Hp, Wp, 3))
    for i in range(len(X)):
        x0, x1, x2 = X[i]; y0, y1, y2 = Y[i]
        bx0 = max(int(np.floor(min(x0, x1, x2))), 0); bx1 = min(int(np.ceil(max(x0, x1, x2))), Wp - 1)
        by0 = max(int(np.floor(min(y0, y1, y2))), 0); by1 = min(int(np.ceil(max(y0, y1, y2))), Hp - 1)
        if bx1 < bx0 or by1 < by0:
            continue
        den = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2)
        if abs(den) < 1e-12:
            continue
        xs, ys = np.meshgrid(np.arange(bx0, bx1 + 1) + 0.5, np.arange(by0, by1 + 1) + 0.5)
        al = ((y1 - y2) * (xs - x2) + (x2 - x1) * (ys - y2)) / den
        be = ((y2 - y0) * (xs - x2) + (x0 - x2) * (ys - y2)) / den
        ga = 1 - al - be
        mask = (al >= -1e-6) & (be >= -1e-6) & (ga >= -1e-6)
        if not mask.any():
            continue
        z = al * Z[i, 0] + be * Z[i, 1] + ga * Z[i, 2]
        sl = (slice(by0, by1 + 1), slice(bx0, bx1 + 1))
        upd = mask & (z > zb[sl])
        zb[sl][upd] = z[upd]; img[sl][upd] = C[i]; idb[sl][upd] = I[i]; nb[sl][upd] = N[i]
    if edges:
        ed = _edges(idb, zb, nb, 1.2)
        ed &= ~((idb == -1) & np.roll(idb == -1, 1, 0) & np.roll(idb == -1, 1, 1))
        img[ed] = img[ed] * 0.25
    img = img.reshape(H, ss, W, ss, 3).mean(axis=(1, 3))

    def proj(p):
        p = np.asarray(p, float)
        return ((p @ r) * sc + ox) / ss, (oy - (p @ u) * sc) / ss
    return img, proj


# ------------------------------------------------------------------ annotation
ACCENT = '#c0392b'
INK = '#1d1d1f'


def figure(img, w_in=10.0):
    H, W = img.shape[:2]
    fig = plt.figure(figsize=(w_in, w_in * H / W), dpi=170)
    ax = fig.add_axes([0, 0, 1, 1]); ax.imshow(img); ax.set_xlim(0, W); ax.set_ylim(H, 0); ax.axis('off')
    return fig, ax


def arrow(ax, p0, p1, color=ACCENT, lw=2.4, style='-|>', rad=0.0, ms=18):
    ax.add_patch(FancyArrowPatch(p0, p1, arrowstyle=style, mutation_scale=ms, lw=lw, color=color,
                                 connectionstyle=f'arc3,rad={rad}', zorder=5))


def label(ax, xy, text, at, color=INK, fs=14.5, ha='left', box=True, line=True):
    kw = dict(fontsize=fs, color=color, ha=ha, va='center', zorder=6,
              bbox=dict(boxstyle='round,pad=0.3', fc='white', ec=color, lw=0.9, alpha=0.95) if box else None)
    if line:
        kw['arrowprops'] = dict(arrowstyle='-', color=color, lw=1.1, shrinkA=0, shrinkB=2)
    ax.annotate(text, xy=xy, xytext=at, **kw)


def badge(ax, xy, n, color=ACCENT, fs=16):
    ax.text(xy[0], xy[1], str(n), fontsize=fs, color='white', ha='center', va='center', zorder=7, fontweight='bold',
            bbox=dict(boxstyle='circle,pad=0.3', fc=color, ec='white', lw=1.2))


def save(fig, path):
    fig.savefig(path, dpi=170); plt.close(fig)


# colours
C = dict(chassis='#a7a9ac', frame='#7f97a8', slider='#4f7cc0', holder='#5b5fa8', arm='#d0562f', lever='#3e9a5a',
         cap='#e8dcc0', bridge='#d79b3d', tray='#8d6fc2', fascia='#d9ccab', foot='#7d7d7d', sleeve='#e0a23a',
         steel='#8e959c', spring='#c9ced4', brass='#c9a23f', screw='#5a6068', led='#e23a2e', pcb='#2a2d33',
         coil='#d9dde2', header='#f0c419', housing='#1b1b1b', disk='#2d3a6b', ghost='#d6d8db', ghost2='#e4e5e7')
