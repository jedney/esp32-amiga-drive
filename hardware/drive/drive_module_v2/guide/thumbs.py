"""Thumbnails for the printed-parts and hardware sheets."""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from glib import *
from glib import C as COL

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'img', 'thumbs')
os.makedirs(OUT, exist_ok=True)


def thumb(name, parts, elev=30, azim=-60, W=520, H=400, pad=0.08):
    img, _ = render(parts, W=W, H=H, elev=elev, azim=azim, pad=pad)
    plt.imsave(os.path.join(OUT, name + '.png'), np.clip(img, 0, 1))


# ---------------- printed parts, shown as they sit on the print bed
printed = {
    'fit_coupon': (coupon(), COL['ghost'], 35, -60),
    'fit_dovetail': (coupon_dovetail(), COL['ghost'], 40, -60),
    'mod_chassis': (chassis(), COL['chassis'], 35, -125),
    'mod_front_frame': (front_frame(), COL['frame'], 25, -110),
    'mod_slider': (slider(), COL['slider'], 35, -125),
    'mod_eject_cap': (eject_cap_button(), COL['cap'], 25, -120),
    'mod_eject_cap_tongue': (eject_cap_tongue(), COL['cap'], 45, -120),
    'mod_holder': (holder(), COL['holder'], 40, -125),
    'mod_pivot_bridge': (pivot_bridge(), COL['bridge'], 45, -120),
    'mod_arm': (arm_in_holder(), COL['arm'], 45, -120),
    'mod_latch_lever_A_hold': (lever_print(-8.0), COL['lever'], 60, -70),
    'mod_latch_lever_B_neutral': (lever_print(0.0), COL['lever'], 60, -70),
    'mod_latch_lever_C_easy': (lever_print(8.0), COL['lever'], 60, -70),
    'mod_hook_sleeve': (hook_sleeve(), COL['sleeve'], 35, -60),
    'mod_latch_spring_spacer': (latch_spacer(), COL['sleeve'], 35, -60),
    'mod_rc522_tray': (rc522_tray(), COL['tray'], 40, -125),
    'bench_fascia': (fascia(), COL['fascia'], 20, -110),
    'bench_foot_x4': (bench_foot(), COL['foot'], 30, -60),
}
for n, (m, c, e, a) in printed.items():
    thumb(n, [(m, c)], e, a)

# ---------------- hardware
thumb('hw_pin12', [(pin(12).translate([0, 0, 0]), COL['steel'])], 15, -60)
thumb('hw_pin20', [(pin(20), COL['steel']), (pin(15).translate([7, 0, 0]), COL['steel'])], 15, -60)
for L in (5, 6, 8):
    thumb(f'hw_screw{L}', [(screw(L), COL['screw'])], 20, -60)
thumb('hw_insert', [(insert(), COL['brass'])], 30, -60)
thumb('hw_ext_spring', [(Mesh.of(ext_spring(50.8 - 4.9)).rotate('z', 90), COL['spring'])], 30, -100, W=620, H=300)
thumb('hw_torsion_spring', [(torsion_spring(a0=0, a_leg1=110), COL['spring'])], 55, -60)
thumb('hw_torsion_trimmed', [(torsion_spring(a0=0, a_leg1=110, leg0=11, leg1=11), COL['spring'])], 55, -60)
thumb('hw_comp_spring', [(Mesh.of(comp_spring()).rotate('y', 90), COL['spring'])], 25, -70, W=620, H=300)
b, l = led()
thumb('hw_led', [(b, COL['led']), (l, COL['steel'])], 30, -50)
b, l = led(bent=True)
thumb('hw_led_bent', [(b, COL['led']), (l, COL['steel'])], 12, 5)
rc = rc522_board()
pp = [(rc['pcb'], COL['pcb']), (rc['coil'], COL['coil']), (rc['chips'], '#4a4a4a'), (rc['header'], COL['header']),
      (rc['pins'], '#d4c27a'), (rc['housings'], COL['housing'])] + [(w, c) for c, w in rc['wires']]
thumb('hw_rc522', pp, 40, -60, W=620, H=400)
pp_under = [(Mesh.of(m).rotate('x', 180), c) for m, c in pp]
thumb('hw_rc522_under', pp_under, 40, -60, W=620, H=400)
print('ok')
