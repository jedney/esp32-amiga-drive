"""Diagram: the RC522 MINI on its tray under the base (plan view from below, and a section)."""
import sys
import trimesh
import matplotlib; matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.patches import Rectangle, Circle
from module import *

T = lambda m: trimesh.Trimesh(m.to_mesh().vert_properties[:, :3], m.to_mesh().tri_verts)
fig, (a1, a2) = plt.subplots(1, 2, figsize=(14, 7), gridspec_kw={'width_ratios': [1.1, 1]})
TRAY, PCB, LEAD, TAGC = '#7a5ea8', '#1f6f50', '#e0b000', '#c0392b'

s = T(rc522_tray()).section(plane_origin=[0, 0, TRAY_TOP - 0.8], plane_normal=[0, 0, 1])
for p in s.discrete:
    a1.fill(p[:, 0], p[:, 1], color=TRAY, alpha=0.35, ec=TRAY)
a1.add_patch(Rectangle((RC_X0, RC_Y0), RC_W, RC_L, fill=False, ec=PCB, lw=2))
for u, v in RC_PEGS:
    x, y = rc_xy(u, v); a1.add_patch(Circle((x, y), 1.8, fc=TRAY, ec='k', lw=0.6)); a1.add_patch(Circle((x, y), 0.85, fc='w', ec='k', lw=0.6))
x, y = rc_xy(*RC_PAD_B); a1.add_patch(Circle((x, y), 1.5, fc=TRAY, ec='k', lw=0.6))
a1.add_patch(Rectangle((RC_X0 + 1.5, RC_Y0 + 34.6), RC_W - 3, RC_YH + RC_LEADS - RC_Y0 - 34.6, fc=LEAD, alpha=0.35, ec=LEAD))
a1.add_patch(Circle(TAG_XY, 17.5, fill=False, ec=TAGC, ls='--', lw=1.5))
for ix, iy in TRAY_INSERTS:
    a1.add_patch(Circle((ix, iy), 1.45, fc='w', ec='k'))
a1.annotate('Ø35 tag in a loaded disk', (TAG_XY[0] - 12, TAG_XY[1] + 12.5), (-8, 60), color=TAGC, fontsize=9, arrowprops=dict(arrowstyle='-', color=TAGC))
a1.annotate('RC522 MINI 37.5 × 25\n(antenna side up)', (RC_X0, RC_Y0 + 30), (-8, 92), color=PCB, fontsize=9, arrowprops=dict(arrowstyle='-', color=PCB))
a1.annotate('header + jumper leads\n≥ 20 mm (22 kept clear)', (RC_X0 + 20, RC_YH + 12), (40, 118), color='#8a6d00', fontsize=9, arrowprops=dict(arrowstyle='-', color='#8a6d00'))
a1.annotate('pegs in the 2 corner and\n2 inner M2 holes', rc_xy(2.25, 2.0), (-8, 47), fontsize=9, arrowprops=dict(arrowstyle='-'))
a1.annotate('pad under the inner hole\nnear the header', rc_xy(*RC_PAD_B), (44, 82), fontsize=9, arrowprops=dict(arrowstyle='-'))
a1.annotate('tray screws into the\nridge inserts (M2.5)', TRAY_INSERTS[0], (50, 60), fontsize=9, arrowprops=dict(arrowstyle='-'))
a1.annotate('to the ESP32 (rear)', (26.5, 121), (14, 124.5), fontsize=9)
a1.set_xlim(-10, 66); a1.set_ylim(43, 127); a1.set_aspect('equal'); a1.grid(alpha=0.25)
a1.set_title('Under the module base (module x, y, mm)', fontsize=11)

X = TAG_XY[0]
for m, fc, al in ((chassis(), '#a8a8a8', 1), (rc522_tray(), TRAY, 1), (rc522_dummy(), PCB, 1), (rc522_leads(), LEAD, 0.6)):
    s = T(m).section(plane_origin=[X, 0, 0], plane_normal=[1, 0, 0])
    if s is not None:
        for p in s.discrete:
            a2.fill(p[:, 1], p[:, 2], color=fc, alpha=al, ec='k', lw=0.4)
a2.annotate('base 3.0 (0.8 over the\nheader-tail groove)', (RC_Y0 + RC_HDR_U, 2.6), (64, 6.5), fontsize=9, arrowprops=dict(arrowstyle='-'))
a2.annotate('PCB 1.6 (thinner boards\nsit on the pads with a gap)', (70, -0.8), (52, -10), fontsize=9, arrowprops=dict(arrowstyle='-'))
a2.annotate('tray 1.6 (parts space 1.8)', (75, -4.4), (78, -11.5), fontsize=9, arrowprops=dict(arrowstyle='-'))
a2.annotate('header body + Dupont housings', (105, -3), (100, 9), color='#8a6d00', fontsize=9, arrowprops=dict(arrowstyle='-', color='#8a6d00'))
a2.set_xlim(50, 125); a2.set_ylim(-14, 12); a2.set_aspect('equal'); a2.grid(alpha=0.25)
a2.set_title(f'Section at x {X} (module y, z, mm)', fontsize=11)
plt.tight_layout(); plt.savefig(sys.argv[1] if len(sys.argv) > 1 else 'rc522.png', dpi=130); print('ok')
