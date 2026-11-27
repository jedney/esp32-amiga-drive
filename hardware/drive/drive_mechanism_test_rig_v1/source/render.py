import numpy as np, matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from rig import *
from zrender import render

def hz_at(s):
    if s <= RAMP_S0: return HZ_LO
    if s >= RAMP_S1: return HZ_HI
    return HZ_LO + (s - RAMP_S0) / (RAMP_S1 - RAMP_S0) * (HZ_HI - HZ_LO)

COL = {'chassis': '#a8a8a8', 'bezel': '#d8cfb8', 'slider': '#4f7cc4', 'holder': '#e3a440',
       'bridge': '#f0c070', 'arm': '#c0392b', 'lever': '#2e9e5b', 'disk': '#40407a'}

def assembly(s, edge, theta, phi, bez=False):
    hz = hz_at(s)
    p = [('chassis', chassis()), ('slider', slider().translate([0, s, 0])),
         ('holder', holder().translate([0, 0, hz])), ('bridge', pivot_bridge().translate([0, 0, hz])),
         ('arm', arm_in_holder(phi).translate([0, 0, hz])), ('lever', lever_rotated(theta))]
    if bez: p.append(('bezel', bezel()))
    if edge is not None:
        z0 = hz + H_FLOOR
        p.append(('disk', box(0, DISK_W, edge - DISK_L, edge, z0, z0 + DISK_T)))
    return [(m, COL[n], 1) for n, m in p]

views = [
 (assembly(STROKE, None, 0.0, PHI_REST, bez=True), 'Assembled, ejected (no disk)', 28, -118),
 (assembly(STROKE, None, 0.0, PHI_REST), 'Ejected, bezel removed: holder up, slider back, latched', 38, -62),
 (assembly(STROKE, 99.3, lever_theta_finger(99.3), arm_phi_for_edge(99.3)), 'Disk pushed fully in: arm swung, finger has lifted the latch', 38, -62),
 (assembly(0.0, 96.9, lever_theta_ride(), arm_phi_for_edge(96.9)), 'Loaded: slider forward, holder and disk dropped', 38, -62),
]
fig, axs = plt.subplots(2, 2, figsize=(16, 11.5))
for ax, (parts, title, el, az) in zip(axs.flat, views):
    ax.imshow(render(parts, W=900, H=640, elev=el, azim=az)); ax.set_title(title, fontsize=12); ax.axis('off')
plt.tight_layout(); plt.savefig('out/rig_preview.png', dpi=90)

# close-up of the arm and latch region from above-rear
fig, axs = plt.subplots(1, 2, figsize=(16, 7))
for ax, (s, edge, th, phi, title) in zip(axs, [
        (STROKE, 85.0, 0.0, arm_phi_for_edge(85.0), 'Disk part-way in: arm loading, latch tooth in slider notch'),
        (STROKE, 99.3, lever_theta_finger(99.3), arm_phi_for_edge(99.3), 'Trip: disk edge pushes the finger, tooth lifts out')]):
    parts = assembly(s, edge, th, phi)
    ax.imshow(render(parts, W=900, H=640, elev=40, azim=-20))
    ax.set_title(title, fontsize=12); ax.axis('off')
plt.tight_layout(); plt.savefig('out/rig_latch_detail.png', dpi=90)
print('ok')
