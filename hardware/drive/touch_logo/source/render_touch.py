"""Diagram: front view of the electrode behind the logo, and a section through the wall."""
import os, sys
import numpy as np, trimesh
import matplotlib; matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.patches import Rectangle, Polygon
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from touch_logo import *
import module as M

ref = load_ref()
wall = logo_wall(SIDE_OUT, -45.0, 22, 47, ref) + box(SIDE_OUT, SIDE_IN, FRONT, -88.0, 22, 47)
tw = lambda m: trimesh.Trimesh(m.to_mesh().vert_properties[:, :3], m.to_mesh().tri_verts)
W = tw(wall)
frame = tw(M.front_frame().translate([-M.CASE_DX, M.CASE_DY, M.CASE_DZ]))
chas = tw(M.chassis().translate([-M.CASE_DX, M.CASE_DY, M.CASE_DZ]))
BEIGE, DARK, CU, MOD = '#d8cfb4', '#6b6350', '#c87533', '#9fb3c8'

fig, (a1, a2) = plt.subplots(1, 2, figsize=(14, 6.2), gridspec_kw={'width_ratios': [1.25, 1]})

# ---- front view (looking at the drive), electrode dashed behind the logo
sec = W.section(plane_origin=[0, FRONT + 0.05, 0], plane_normal=[0, 1, 0])
for poly in sec.discrete:
    a1.fill(poly[:, 0], poly[:, 2], color=BEIGE, ec=DARK, lw=0.6)
sec2 = W.section(plane_origin=[0, FRONT + 1.0, 0], plane_normal=[0, 1, 0])
for poly in sec2.discrete:
    a1.plot(poly[:, 0], poly[:, 2], color=DARK, lw=0.5)
ex0, ex1, ez0, ez1 = ELECTRODE
a1.add_patch(Rectangle((ex0, ez0), ex1 - ex0, ez1 - ez0, fill=False, ec=CU, lw=2, ls='--'))
a1.add_patch(Rectangle((SIDE_IN, TAIL_Z[0]), ex0 - SIDE_IN, TAIL_Z[1] - TAIL_Z[0], fc=CU, alpha=0.5, ec=CU))
ux = [x - M.CASE_DX for x in M.UPRIGHT_X[0]]
a1.add_patch(Rectangle((ux[0], M.BASE_T + M.CASE_DZ), ux[1] - ux[0], M.UPRIGHT_TOP - M.BASE_T, fill=False, ec='#3b6ea8', lw=1.2, ls=':'))
sx0 = M.CASE_SLOT[0] - M.CASE_DX
a1.add_patch(Rectangle((sx0, M.CASE_SLOT[2] + M.CASE_DZ), -45 - sx0, M.CASE_SLOT[3] - M.CASE_SLOT[2], fc='#222'))
a1.annotate('copper electrode 14 × 14 mm\n(behind the wall)', (ex1, ez1), (ex1 + 1.5, ez1 + 3), color=CU, fontsize=9,
            arrowprops=dict(arrowstyle='-', color=CU))
a1.annotate('tail round the corner,\nback along the side wall', (SIDE_IN + 0.3, 34.9), (SIDE_OUT - 1, 16.5), color=CU, fontsize=9,
            arrowprops=dict(arrowstyle='-', color=CU))
a1.annotate("module front frame upright\n(behind the tape, 0.4 mm clear)", (ux[1], 23), (-56, 16.0), color='#3b6ea8', fontsize=9,
            arrowprops=dict(arrowstyle='-', color='#3b6ea8'))
a1.text(-46.6, 33, 'slot', color='w', fontsize=9, ha='center', va='center')
a1.set_xlim(-72, -45); a1.set_ylim(14, 48); a1.set_aspect('equal')
a1.set_title('Front view: logo with the electrode behind it (case x, z in mm)', fontsize=11)

# ---- section at x = -59.6 (through the logo centre): y (front at left) vs z
X = -59.6
for mesh, fc in ((W, BEIGE), (frame, MOD), (chas, MOD)):
    s = mesh.section(plane_origin=[X, 0, 0], plane_normal=[1, 0, 0])
    if s is None:
        continue
    for poly in s.discrete:
        a2.fill(poly[:, 1], poly[:, 2], color=fc, ec=DARK, lw=0.6)
y0 = INNER - POCKET
a2.add_patch(Rectangle((y0, ELECTRODE[2]), TAPE_T * 2.5, ELECTRODE[3] - ELECTRODE[2], fc=CU, ec=CU))
a2.add_patch(Polygon([[-110.5, 34.5], [-102.3, 34.2], [-102.3, 36.4], [-110.5, 37.5]], closed=True, fc='#e9b9a0', ec='#a0705a'))
a2.text(-110.3, 38.0, 'finger', fontsize=9)
for zz, tz, lbl in ((38.5, 42.0, '1.0 mm plastic at the recess floor'), (31.0, 27.0, '2.1 mm at the artwork')):
    a2.annotate(lbl, (-101.6, zz), (-110.7, tz), fontsize=9, arrowprops=dict(arrowstyle='-', lw=0.8))
a2.annotate('0.3 mm pocket + copper tape', (y0 + 0.1, 42.0), (-99.4, 44.8), color=CU, fontsize=9, bbox=dict(boxstyle='round,pad=0.15', fc='w', ec='none'),
            arrowprops=dict(arrowstyle='-', color=CU))
bb = dict(boxstyle='round,pad=0.15', fc='w', ec='none')
a2.annotate('module (front frame)', (-99.0, 25), (-99.2, 19.0), color='#3b6ea8', fontsize=9, bbox=bb,
            arrowprops=dict(arrowstyle='-', color='#3b6ea8'))
a2.annotate('wall 2.7 mm', (-103.19, 45.5), (-110.5, 45.0), fontsize=9, arrowprops=dict(arrowstyle='-', lw=0.8))
a2.set_xlim(-111, -93); a2.set_ylim(18, 47); a2.set_aspect('equal')
a2.set_title('Section through the logo (x −59.6): case y, z in mm', fontsize=11)
for a in (a1, a2):
    a.grid(alpha=0.25)
plt.tight_layout()
out = sys.argv[1] if len(sys.argv) > 1 else 'touch_logo.png'
plt.savefig(out, dpi=140)
print('ok')
