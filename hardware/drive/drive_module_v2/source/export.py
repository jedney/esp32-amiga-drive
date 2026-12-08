import os, trimesh
from module import *
os.makedirs('out/stl', exist_ok=True)


def lever_print(angle):
    return on_bed(lever(angle).rotate([0, 90, 0]))


face_down = lambda m: on_bed(m.rotate([90, 0, 0]))
items = {
    'mod_chassis': on_bed(chassis()),
    'mod_front_frame': face_down(front_frame()),
    'mod_slider': on_bed(slider()),
    'mod_eject_cap': on_bed(eject_cap_button().rotate([-90, 0, 0])),   # back face (pocket) down
    'mod_eject_cap_tongue': on_bed(eject_cap_tongue()),                # flat
    'mod_holder': on_bed(holder()),
    'mod_pivot_bridge': on_bed(pivot_bridge().rotate([180, 0, 0])),   # top face down: lip and groove face up
    'mod_arm': on_bed(arm()),
    'mod_latch_lever_A_hold': lever_print(-8.0),
    'mod_latch_lever_B_neutral': lever_print(0.0),
    'mod_latch_lever_C_easy': lever_print(8.0),
    'mod_hook_sleeve': on_bed(hook_sleeve()),
    'mod_latch_spring_spacer': on_bed(latch_spacer()),
    'mod_rc522_tray': on_bed(rc522_tray()),
    'bench_fascia': face_down(fascia()),
    'bench_foot_x4': on_bed(bench_foot()),
    'mod_holder_stop_shim': on_bed(holder_stop_shim()),   # only to convert a printed v2 holder
    'fit_coupon_holder': on_bed(coupon_holder()),   # floor down, as the holder
    'fit_coupon': on_bed(coupon()),
    'fit_dovetail': on_bed(coupon_dovetail()),   # ridge base down, groove bar floor down (as printed)
}
for name, man in items.items():
    path = f'out/stl/{name}.stl'
    export(man, path)
    t = trimesh.load(path)
    b = man.bounding_box()
    print(f"{name:26s} closed={t.is_watertight} vol={t.volume/1000:6.2f}cm3 size={b[3]-b[0]:.1f}x{b[4]-b[1]:.1f}x{b[5]-b[2]:.1f}")
