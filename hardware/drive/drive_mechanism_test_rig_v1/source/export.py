import os, trimesh, numpy as np
from rig import *
os.makedirs('out', exist_ok=True)

def lever_print(angle):
    m = lever(angle).rotate([0, 90, 0])
    return on_bed(m)

items = {
    'rig_chassis': on_bed(chassis()),
    'rig_bezel': on_bed(bezel().rotate([90, 0, 0])),
    'rig_slider': on_bed(slider()),
    'rig_holder': on_bed(holder()),
    'rig_pivot_bridge': on_bed(pivot_bridge()),
    'rig_arm': on_bed(arm()),
    'rig_latch_lever_A_hold': lever_print(-8.0),
    'rig_latch_lever_B_neutral': lever_print(0.0),
    'rig_latch_lever_C_easy': lever_print(8.0),
    'rig_hook_sleeve': on_bed(hook_sleeve()),
    'rig_latch_spring_spacer': on_bed(latch_spacer()),
    'fit_coupon': on_bed(coupon()),
}
for name, man in items.items():
    path = f'out/{name}.stl'
    export(man, path)
    t = trimesh.load(path)
    b = man.bounding_box()
    print(f"{name:24s} closed={t.is_watertight} vol={t.volume/1000:6.2f}cm3 size={b[3]-b[0]:.1f}x{b[4]-b[1]:.1f}x{b[5]-b[2]:.1f}")
