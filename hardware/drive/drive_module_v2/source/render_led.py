"""Diagram: the activity LED under the reference A1011 LED slot (front view + section)."""
import os, sys
import trimesh
import matplotlib; matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.patches import Rectangle
from module import *

T = lambda m: trimesh.Trimesh(m.to_mesh().vert_properties[:, :3], m.to_mesh().tri_verts).apply_translation([-CASE_DX, CASE_DY, CASE_DZ])
lx0, lx1 = LED_CX - LED_W / 2 - CASE_DX, LED_CX + LED_W / 2 - CASE_DX
lz0, lz1 = LED_CZ - LED_T / 2 + CASE_DZ, LED_CZ + LED_T / 2 + CASE_DZ
REF_SLOT = (-43.65, -37.42, 19.30, 20.87)
REF_LINE = (-70.07, -43.65, 19.30, 20.97)
RED, MOD, BEIGE, DARK = '#d1372b', '#9fb3c8', '#d8cfb4', '#6b6350'
fig, (a1, a2) = plt.subplots(1, 2, figsize=(14, 5.2))

a1.add_patch(Rectangle((-60, 13.2), 25, 16, fc=BEIGE, ec='none'))
a1.add_patch(Rectangle((REF_LINE[0], REF_LINE[2]), REF_LINE[1] - REF_LINE[0], REF_LINE[3] - REF_LINE[2], fc='#bfb597', ec=DARK, lw=0.6))
a1.add_patch(Rectangle((REF_SLOT[0], REF_SLOT[2]), REF_SLOT[1] - REF_SLOT[0], REF_SLOT[3] - REF_SLOT[2], fill=False, ec='k', lw=1.2, ls='--'))
a1.add_patch(Rectangle((lx0 - 0.1, lz0 - 0.1), lx1 - lx0 + 0.2, lz1 - lz0 + 0.2, fc=RED, ec='k', lw=0.8))
a1.annotate('reference LED slot\n6.23 × 1.57 (dashed)', (REF_SLOT[1], REF_SLOT[3]), (-37.5, 25.5), fontsize=9, arrowprops=dict(arrowstyle='-'))
a1.annotate('ZD0230 window 5.17 × 2.18\nlens 0.6 lower than the slot', (lx1, lz0), (-37.5, 15.0), fontsize=9, color=RED, arrowprops=dict(arrowstyle='-', color=RED))
a1.annotate('decorative line\n(re-centre on the lens)', (-50, 20.1), (-59.5, 24.5), fontsize=9, arrowprops=dict(arrowstyle='-'))
a1.add_patch(Rectangle((-60, 17.95), 25, 3.0, fill=False, ec='#3b6ea8', ls=':', lw=1.2))
a1.text(-59.6, 17.3, 'module base (behind the wall)', color='#3b6ea8', fontsize=8.5)
a1.set_xlim(-60, -28); a1.set_ylim(13, 29); a1.set_aspect('equal'); a1.grid(alpha=0.25)
a1.set_title('Front view (case x, z, mm)', fontsize=11)

X = LED_CX - CASE_DX
for m, fc in ((chassis(), MOD), (front_frame(), MOD), (slider(), '#c8d6a0'), (led_dummy(), RED)):
    s = T(m).section(plane_origin=[X, 0, 0], plane_normal=[1, 0, 0])
    if s is not None:
        for p in s.discrete:
            a2.fill(p[:, 1], p[:, 2], color=fc, ec=DARK, lw=0.5)
a2.add_patch(Rectangle((-103.19, 13.2), 2.7, 16, fc=BEIGE, ec=DARK, lw=0.6))
a2.add_patch(Rectangle((-103.25, lz0 - 0.1), 2.8, lz1 - lz0 + 0.2, fc='w', ec='none'))
s = T(led_dummy()).section(plane_origin=[X, 0, 0], plane_normal=[1, 0, 0])
for p in s.discrete:
    a2.fill(p[:, 1], p[:, 2], color=RED, ec=DARK, lw=0.5)
for txt, xy, xt, c in (('case front wall', (-102, 26), (-111, 27.5), 'k'),
                       ('ZD0230 (lens 0.2 behind the face)', (-99, lz1), (-111, 23.5), RED),
                       ('slider (slides on the base): 0.15 above the flange', (-95.5, 21.2), (-97, 26.5), '#5c7a1f'),
                       ('pocket in the chassis base:\nbody floor 0.41, flange + leads through', (-97, 18.2), (-97, 14.0), '#3b6ea8'),
                       ('front-frame lip', (-99.5, 22.5), (-111, 20.0), '#3b6ea8')):
    a2.annotate(txt, xy, xt, fontsize=8.5, color=c, arrowprops=dict(arrowstyle='-', color=c, lw=0.8))
a2.set_xlim(-112, -86); a2.set_ylim(12, 29); a2.set_aspect('equal'); a2.grid(alpha=0.25)
a2.set_title(f'Section through the LED (x {X:.1f}): case y, z, mm', fontsize=11)
plt.tight_layout(); plt.savefig(sys.argv[1] if len(sys.argv) > 1 else 'led.png', dpi=140); print('ok')
