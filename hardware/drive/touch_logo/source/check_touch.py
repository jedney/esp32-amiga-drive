"""Checks: wall thickness in front of the copper, and clearance between the tape and the module."""
import os, sys
import numpy as np, trimesh
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from touch_logo import *
import check as mchk
from module import CASE_DX, CASE_DY, CASE_DZ

ref = load_ref()
c = coupon(ref)
t = trimesh.Trimesh(*[np.asarray(a) for a in (c.to_mesh().vert_properties[:, :3], c.to_mesh().tri_verts)])
print('coupon watertight', t.is_watertight)


def thickness(x, z):
    loc, _, _ = t.ray.intersects_location([[x, FRONT - 5, z]], [[0, 1, 0]])
    ys = sorted(loc[:, 1])
    return ys[0], ys[1], ys[1] - ys[0]


for name, (x, z) in {'recess floor': (-59.6, 35.0), 'artwork': (-59.6, 31.0),
                     'wall beside logo (in pocket)': (-52.75, 35.0), 'wall outside pocket': (-50.0, 35.0)}.items():
    f, b, d = thickness(x, z)
    print(f'{name:30s} front {f:8.2f} back {b:8.2f} plastic {d:.2f} mm')

# tape vs module parts, every mechanism state check.py uses (bench-only fascia and its pins excluded)
tp = tape()
grow = tp + tape().translate([0, 0.15, 0])   # 0.15 mm in front of the module must stay clear
worst = {}
import module as M
for s in (0.0, M.STROKE):
    for hz in (M.HZ_LO, M.HZ_HI):
        parts = [('chassis', M.chassis()), ('frame', M.front_frame()), ('slider', M.slider().translate([0, s, 0])),
                 ('cap', M.eject_cap().translate([0, s, 0])), ('holder', M.holder().translate([0, 0, hz]))]
        parts += [p for p in mchk.pins_static() if p[0] != 'fascia_pin']
        for n, p in parts:
            pc = p.translate([-CASE_DX, CASE_DY, CASE_DZ])
            v = (pc ^ grow).volume()
            worst[n] = max(worst.get(n, 0), v)
print('tape+0.15 overlap with module parts (mm3):', {k: round(v, 4) for k, v in worst.items() if v > 0} or 'none')
# wall patch vs module
wall = logo_wall(SIDE_OUT, -48.6, 24, 46, ref)
fr = M.front_frame().translate([-CASE_DX, CASE_DY, CASE_DZ])
print('wall overlap with front frame (mm3):', round((wall ^ fr).volume(), 4))
print('gap tape -> module front face: %.2f mm' % ((CASE_DY) - (INNER - POCKET + TAPE_T)))
