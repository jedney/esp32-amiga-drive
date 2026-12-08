import numpy as np, matplotlib, trimesh, manifold3d as m3
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from module import *
import os
REF_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'A1011_reference_1to1.stl')
from casefit import hz
from zrender import render

COL = {'chassis': '#a8a8a8', 'frame': '#bdbdbd', 'fascia': '#d8cfb8', 'slider': '#4f7cc4', 'cap': '#efe4c8',
       'holder': '#e3a440', 'bridge': '#f0c070', 'arm': '#c0392b', 'lever': '#2e9e5b', 'disk': '#40407a',
       'tray': '#7a5ea8', 'rc522': '#1f6f50', 'led': '#d1372b', 'leads': '#e0b000', 'case': '#e8c9a0', 'feet': '#777777'}


def assembly(s, edge, theta, phi, fascia_on=False, feet=False):
    h = hz(s)
    p = [('chassis', chassis()), ('frame', front_frame()), ('slider', slider().translate([0, s, 0])),
         ('cap', eject_cap().translate([0, s, 0])),
         ('holder', holder().translate([0, 0, h])), ('bridge', pivot_bridge().translate([0, 0, h])),
         ('arm', arm_in_holder(phi).translate([0, 0, h])), ('lever', lever_rotated(theta)),
         ('tray', rc522_tray()), ('rc522', rc522_dummy()), ('leads', rc522_leads()), ('led', led_dummy())]
    if fascia_on: p.append(('fascia', fascia()))
    if feet:
        p += [('feet', bench_foot().translate([mx, my, -BENCH_FOOT_H])) for mx, my in MOUNT_HOLES]
    if edge is not None:
        z0 = h + H_FLOOR
        p.append(('disk', box(0, DISK_W, edge - DISK_L, edge, z0, z0 + DISK_T)))
    return p


def case_shell():
    ref = trimesh.load(REF_PATH)
    mm = M(m3.Mesh(vert_properties=np.asarray(ref.vertices, np.float32), tri_verts=np.asarray(ref.faces, np.uint32)))
    inner = mm.translate([0, 0, -25.43]).scale([(140.1 - 4) / 140.1, (215.4 - 5.4) / 215.4, (50.9 - 4) / 50.9]).translate([0, -0.35, 25.43])
    mm = mm + box(-49.5, 50.5, -103.3, 2.0, 28.9, 37.6)   # the reference's slot is a deep pocket: fill it
    shell = mm - inner - box(-48.25, 49.3, -110, -95, 29.1, 37.35) - box(30.6, 49.9, -110, -95, 18.7, 26.6)
    return shell - box(-80, 80, -120, 120, 39.0, 60) - box(-80, -20, -120, 120, -1, 60)   # top off, left half off


def to_case(m):
    return m.translate([-CASE_DX, CASE_DY, CASE_DZ])


views = []
bench = [(m, COL[n], 1) for n, m in assembly(STROKE, None, 0.0, PHI_REST, fascia_on=True, feet=True)]
views.append((bench, 'Bench: module on its feet with the disposable fascia (ejected)', 26, -120))
op = [(m, COL[n], 1) for n, m in assembly(STROKE, TRIP_CHECK_EDGE, lever_theta_finger(TRIP_CHECK_EDGE), arm_phi_for_edge(TRIP_CHECK_EDGE))]
views.append((op, 'Module, disk pushed fully in (trip)', 38, -62))
shell = case_shell()
inc = [(to_case(m), COL[n], 1) for n, m in assembly(0.0, DISK_REST_EDGE, lever_theta_ride(), arm_phi_for_edge(DISK_REST_EDGE))]
inc.append((shell, COL['case'], 1))
views.append((inc, 'In the A1011 (cutaway): loaded, cap 8.3 mm proud', 30, -125))
under = [(m, COL[n], 1) for n, m in assembly(0.0, DISK_REST_EDGE, lever_theta_ride(), arm_phi_for_edge(DISK_REST_EDGE))]
views.append((under, 'Underside: RC522 MINI on its tray, header leads to the rear', -35, -60))
fig, axs = plt.subplots(2, 2, figsize=(16, 11.5))
for ax, (parts, title, el, az) in zip(axs.flat, views):
    ax.imshow(render(parts, W=900, H=640, elev=el, azim=az)); ax.set_title(title, fontsize=12); ax.axis('off')
plt.tight_layout(); plt.savefig('out/module_preview.png', dpi=90)
print('ok')
