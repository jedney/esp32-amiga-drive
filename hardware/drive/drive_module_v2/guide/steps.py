"""Annotated images for each assembly step."""
import os, sys, math
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from glib import *
from glib import C as COL
import check as CK

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'img')
os.makedirs(OUT, exist_ok=True)
ONLY = sys.argv[1:]


def ghost(c, k=0.55):
    rgb = np.array(matplotlib.colors.to_rgb(c)); return tuple(rgb + (1 - rgb) * k)


def clip(m, x0, x1, y0, y1, z0, z1):
    return m ^ box(x0, x1, y0, y1, z0, z1)


def want(n):
    return not ONLY or n in ONLY


# common positioned parts (loaded = slider forward, holder low)
def base_parts(s=0.0, hz=HZ_LO, ghosted=()):
    g = lambda k, c: ghost(c) if k in ghosted else c
    return {
        'chassis': (chassis(), g('chassis', COL['chassis'])),
        'slider': (slider().translate([0, s, 0]), g('slider', COL['slider'])),
        'cap': (eject_cap().translate([0, s, 0]), g('cap', COL['cap'])),
        'frame': (front_frame(), g('frame', COL['frame'])),
        'holder': (holder().translate([0, 0, hz]), g('holder', COL['holder'])),
        'bridge': (pivot_bridge().translate([0, 0, hz]), g('bridge', COL['bridge'])),
        'arm': (arm_in_holder(PHI_REST).translate([0, 0, hz]), g('arm', COL['arm'])),
        'lever': (lever_rotated(0.0 if s > 3 else lever_theta_ride(), pin=False), g('lever', COL['lever'])),
        'finger': (rot_x(finger_pin(), -(0.0 if s > 3 else lever_theta_ride()), LV_PIV[0], LV_PIV[1]), g('lever', COL['steel'])),
    }


def led_parts(off=(0, 0, 0), bent=True):
    b, l = led(bent=bent)
    t = [LED_CX, LED_FACE_Y, LED_CZ]
    return [(Mesh.of(b).translate(t).translate(off), COL['led']), (Mesh.of(l).translate(t).translate(off), COL['steel'])]


def pin_x(y, z, x0, L):
    return Mesh.of(pin(L)).rotate('y', 90).translate([x0, y, z])


def pin_y(x, z, y0, L):
    return Mesh.of(pin(L)).rotate('x', -90).translate([x, y0, z])


def pin_z(x, y, z0, L):
    return Mesh.of(pin(L)).translate([x, y, z0])


def screw_at(x, y, ztop, L, up=False):
    s = Mesh.of(screw(L))
    if up:
        s = s.rotate('x', 180)
    return s.translate([x, y, ztop])


def ext_spring_between(p0, p1):
    """extension spring with loop centres at p0, p1 (pins vertical through the loops)"""
    p0, p1 = np.asarray(p0, float), np.asarray(p1, float)
    v = p1 - p0; span = np.linalg.norm(v[:2])
    m = Mesh.of(ext_spring(span)).rotate('y', 90)              # loops in the x-y plane
    ang = math.degrees(math.atan2(v[1], v[0])) - 90
    return m.rotate('z', ang).translate(p0)


# ============================================================ cover / hero
if want('hero'):
    s, hz = STROKE, HZ_HI
    P = base_parts(s, hz)
    parts = list(P.values())
    parts += [(fascia(), COL['fascia'])]
    for mx, my in MOUNT_HOLES:
        parts.append((bench_foot().translate([mx, my, -BENCH_FOOT_H]), COL['foot']))
    d, sh, lb = disk()
    off = [0, 76.7 - 93.9, hz + H_FLOOR]
    parts += [(Mesh.of(d).translate(off), COL['disk']), (Mesh.of(sh).translate(off), '#b8bcc2'), (Mesh.of(lb).translate(off), '#f3efe4')]
    parts += [(ext_spring_between([-15.2, 51, 9.4], [-16.5, 103 + s, 9.4]), COL['spring'])]
    img, pr = render(parts, W=1500, H=1000, elev=27, azim=-122)
    fig, ax = figure(img); save(fig, os.path.join(OUT, 'hero.png'))

# ============================================================ step 0: fit coupon
if want('s0'):
    cp = coupon()
    parts = [(cp, COL['ghost'])]
    parts.append((pin_z(30, 14, 9, 12), COL['steel']))
    parts.append((pin_y(30, 20.0, 30, 12), COL['steel']))
    parts.append((Mesh.of(torsion_spring(leg0=9, leg1=9, a_leg1=120)).translate([72, 14, 14.5]), COL['spring']))
    img, pr = render(parts, W=1400, H=900, elev=30, azim=-62)
    fig, ax = figure(img)
    arrow(ax, pr((30, 14, 26)), pr((30, 14, 21.5)))
    arrow(ax, pr((30, 22, 20)), pr((30, 29, 20)))
    arrow(ax, pr((72, 14, 25.5)), pr((72, 14, 21.5)))
    label(ax, pr((14, 14, 4)), 'Vertical holes 3.25 / 3.30 / 3.35\n(● ●● ●●● from the chamfered corner)', (40, 800))
    label(ax, pr((46, 34, 20)), 'Horizontal holes 3.05 / 3.10 / 3.15', (300, 60))
    label(ax, pr((108, 34, 20)), 'Slots 3.05 / 3.10 / 3.15 wide', (900, 60))
    label(ax, pr((108, 14, 12)), 'Bosses Ø5.65 / 5.70 / 5.75\nwith Ø3.3 bores (arm spring + pin)', (820, 820))
    save(fig, os.path.join(OUT, 's0.png'))

# ============================================================ step 1: inserts into the ridge
if want('s1'):
    parts = [(chassis(), COL['chassis'])]
    for tx, ty in TRAY_INSERTS:
        parts.append((Mesh.of(insert()).translate([tx, ty, -12]), COL['brass']))
    img, pr = render(parts, W=1400, H=950, elev=-32, azim=-125, light=(0.4, -0.5, -0.8))
    fig, ax = figure(img)
    for tx, ty in TRAY_INSERTS:
        arrow(ax, pr((tx, ty, -7.5)), pr((tx, ty, -0.6)))
    label(ax, pr((45, 100, -12)), 'M2.5 heat-set inserts (×2)\ninto the ridge, from below,\nflush with the base', (980, 760))
    label(ax, pr((45, 60, 0)), 'Chassis turned over: seen from underneath', (90, 120), line=False)
    label(ax, pr((40, 0, 0)), 'front', pr((40, -6, 0)), line=False, fs=10)
    save(fig, os.path.join(OUT, 's1.png'))

# ============================================================ step 2: anchor pin + hook sleeve
if want('s2'):
    ch = clip(chassis(), -21, 30, 25, 70, -1, 30)
    ax_, ay_ = -15.2, 51.0
    parts = [(ch, COL['chassis']), (pin_z(ax_, ay_, 20, 12), COL['steel']),
             (hook_sleeve().translate([ax_, ay_, 36]), COL['sleeve'])]
    img, pr = render(parts, W=1400, H=950, elev=42, azim=-130)
    fig, ax = figure(img)
    arrow(ax, pr((ax_, ay_, 19.5)), pr((ax_, ay_, 7.5)))
    arrow(ax, pr((ax_, ay_, 35.5)), pr((ax_, ay_, 33)))
    label(ax, pr((ax_, ay_, 26)), '3 × 12 pin: press into hole y 51\n(inner row, 4th from the front)', (840, 260))
    label(ax, pr((ax_ + 2.7, ay_, 38)), 'Hook sleeve: slides over the pin,\nsits on the boss (sets the spring height)', (780, 90))
    label(ax, pr((-17.8, 37, 5.5)), 'Anchor holes y 37 – 57:\nmove the pin later to tune the spring pull', (60, 820))
    save(fig, os.path.join(OUT, 's2.png'))

# ============================================================ step 3a: slider spring pin
if want('s3'):
    sl = slider()
    parts = [(sl, COL['slider']), (pin_z(SPRING_TAB_PIN[0], SPRING_TAB_PIN[1], 20, 12), COL['steel'])]
    img, pr = render(parts, W=1400, H=900, elev=35, azim=-130)
    fig, ax = figure(img)
    arrow(ax, pr((-16.5, 103, 19.5)), pr((-16.5, 103, 10)))
    label(ax, pr((-16.5, 103, 26)), '3 × 12 pin down through the left rear tab,\nflush with the underside', (700, 110))
    label(ax, pr((-4, 60, 20)), 'Slider', (140, 300))
    save(fig, os.path.join(OUT, 's3a.png'))
    # 3b: eject cap, slider turned upside down on the bench
    flip = lambda m: Mesh.of(m).rotate('y', 180)
    slc = flip(clip(sl, 50, 101, -1, 45, -1, 30))
    capm = flip(eject_cap().translate([0, -18, 0]))
    scr = flip(screw_at(CAP_SCREW[0], CAP_SCREW[1], -14, 5, up=True))
    parts = [(slc, COL['slider']), (capm, COL['cap']), (scr, COL['screw'])]
    img, pr = render(parts, W=1400, H=950, elev=38, azim=-62)
    fig, ax = figure(img)
    F = lambda p: pr((-p[0], p[1], -p[2]))
    arrow(ax, F((85, -12, 4.3)), F((85, 3, 4.3)), lw=3)
    arrow(ax, F((85, 7, -13.5)), F((85, 7, 1.5)))
    label(ax, F((80, -20, 4)), "Eject cap: slide its tongue into the socket\nunder the slider's front edge", (60, 860))
    label(ax, F((85, 7, -16)), 'M2.5 × 5 through the\ntongue into the slider', (1000, 90))
    label(ax, F((70, 25, 3)), 'Slider turned upside down', (60, 70), line=False)
    save(fig, os.path.join(OUT, 's3b.png'))

# ============================================================ step 4: drive light
if want('s4'):
    ch = clip(chassis(), -12, 18, -1, 22, -1, 30)
    parts = [(ch, COL['chassis'])] + led_parts((0, 0, 26))
    img, pr = render(parts, W=1400, H=950, elev=35, azim=-128)
    fig, ax = figure(img)
    arrow(ax, pr((LED_CX - 4.2, 2, 25)), pr((LED_CX - 4.2, 2, 4)))
    label(ax, pr((LED_CX - 2.5, LED_FACE_Y, 26)), 'ZD0230: lens to the front', (1000, 110))
    label(ax, pr((LED_CX + 1.27, LED_FACE_Y + 9.2, 20)), 'Bend both leads down 90°,\n~2 mm behind the flange.\nAnode = longer lead: mark it first', (60, 330))
    label(ax, pr((LED_CX, 4.5, 2.9)), 'Pocket at the front-left of the base:\nbody on the floor, flange in its slot,\nleads down through the slot', (760, 780))
    label(ax, pr((0, 0, 0)), 'Fit the light BEFORE the slider:\nthe slider covers the pocket', (60, 860), color=ACCENT, line=False)
    save(fig, os.path.join(OUT, 's4.png'))

# ============================================================ step 5: slider onto the dovetail
if want('s5'):
    dy = -125
    parts = [(chassis(), COL['chassis'])] + led_parts() + [(slider().translate([0, dy, 0]), COL['slider']),
                                                          (eject_cap().translate([0, dy, 0]), COL['cap'])]
    img, pr = render(parts, W=1400, H=950, elev=32, azim=-145)
    fig, ax = figure(img)
    arrow(ax, pr((45, dy + 112, 9)), pr((45, 10, 9)), lw=3)
    label(ax, pr((45, 60, 6)), 'Dovetail ridge', (980, 300))
    label(ax, pr((85, dy + 2, 3)), 'Cap runs in the notch\nat the front of the base', (980, 840))
    label(ax, pr((45, dy + 60, 20)), 'Slide the slider on from the front', (120, 120), line=False)
    save(fig, os.path.join(OUT, 's5.png'))

# ============================================================ step 6: front frame
if want('s6'):
    lift = 18
    parts = [(chassis(), COL['chassis']), (slider(), ghost(COL['slider'])), (eject_cap(), ghost(COL['cap']))] + led_parts()
    parts.append((front_frame().translate([0, 0, lift]), COL['frame']))
    for fx, fy in FRAME_PINS:
        parts.append((pin_z(fx, fy, -26, 12), COL['steel']))
    img, pr = render(parts, W=1400, H=950, elev=12, azim=-118)
    fig, ax = figure(img)
    arrow(ax, pr((45, 1.5, lift + 3)), pr((45, 1.5, 3.6)))
    for fx, fy in FRAME_PINS:
        arrow(ax, pr((fx, fy, -13.5)), pr((fx, fy, -1)))
    label(ax, pr((45, 0, lift + 8)), 'Front frame: lip wall + uprights,\nseated on the front of the base', (520, 90))
    label(ax, pr((-16.5, 4, -26)), '3 × 12 pins (×2) pressed UP from\nunderneath, through the base\ninto the uprights', (60, 860))
    save(fig, os.path.join(OUT, 's6.png'))

# ============================================================ step 7: holder sub-assembly
if want('s7'):
    hz = 0
    hold = holder()
    reg = (55, 96, 85, 127, -1, 40)
    parts = [(clip(hold, *reg), COL['holder'])]
    lift_arm, lift_spr, lift_br, lift_pin = 6, 16, 28, 40
    parts.append((arm_in_holder(PHI_REST).translate([0, 0, lift_arm]), COL['arm']))
    a_arm = arm_std_angle(PHI_REST)
    sp = torsion_spring(leg0=11, leg1=11, a0=a_arm, a_leg1=109, turns=4.5, z0=0)
    parts.append((Mesh.of(sp).translate([PIV[0], PIV[1], ARM_Z[1] + lift_spr]), COL['spring']))
    parts.append((pivot_bridge().translate([0, 0, lift_br]), COL['bridge']))
    parts.append((pin_z(PIV[0], PIV[1], lift_pin + ARM_PIN_Z0, ARM_PIN_L), COL['steel']))
    for gx in GUIDE_PIN_X:
        if gx > 50:
            parts.append((pin_y(gx, GUIDE_PIN_ZL, H_RW1 + 10, 12), COL['steel']))
    img, pr = render(parts, W=1400, H=1050, elev=30, azim=-130)
    fig, ax = figure(img)
    px, py = PIV
    ox = 5.5
    for z0, z1 in ((H_FLOOR + lift_pin - 0.5, SHELF[5] + lift_br + 1.0), (SHELF[4] + lift_br - 1, BOSS_TOP + lift_arm + 0.5),
                   (ARM_Z[1] + lift_spr - 0.5, BOSS_TOP + lift_arm + 0.6), (ARM_Z[0] + lift_arm - 0.5, ARM_Z[0] + 0.3)):
        arrow(ax, pr((px - ox, py - ox, z0)), pr((px - ox, py - ox, z1)), lw=2.0, ms=14)
    for gx in GUIDE_PIN_X:
        if gx > 50:
            arrow(ax, pr((gx, H_RW1 + 9.5, GUIDE_PIN_ZL)), pr((gx, H_RW1 + 0.5, GUIDE_PIN_ZL)), lw=2.0, ms=14)
    label(ax, pr((px, py, lift_pin + ARM_PIN_Z0 + ARM_PIN_L)), '⑤ 3 × 20 pin: down through the bridge and arm\ninto the floor, 2.0 out underneath (press)', (620, 60))
    label(ax, pr((76, 108, lift_br + 14.8)), '④ Pivot bridge: drops onto the two\ntall pegs, holds the top of the pin', (60, 150))
    label(ax, pr((px - 3, py + 3, ARM_Z[1] + lift_spr + 3)), '③ Arm spring 7.87 OD on the arm\'s boss.\nOne leg on the arm\'s post, the other\nagainst a holder post (preload)', (40, 400))
    label(ax, pr((px - 15, py - 20, lift_arm + 4)), '② Arm on the washer, tip pointing\ntowards the disk', (900, 960))
    label(ax, pr((60, H_RW1 + 16, GUIDE_PIN_ZL + 1)), '① Guide pins 3 × 12 (×2) pressed\nthrough the rear wall, 8 mm out the back', (40, 920))
    label(ax, pr((72, 100, 0)), 'Holder, rear-right corner', (1000, 700), line=False)
    save(fig, os.path.join(OUT, 's7.png'))
    # torsion-spring leg detail (top view, assembled)
    parts = [(clip(hold, 62, 96, 88, 120, -1, 40), COL['holder']), (arm_in_holder(PHI_REST), COL['arm']),
             (Mesh.of(sp).translate([px, py, ARM_Z[1] + 0.1]), COL['spring'])]
    img, pr = render(parts, W=1000, H=900, elev=80, azim=-90)
    fig, ax = figure(img)
    lp = (px + LEGPOST_R * math.cos(math.radians(a_arm)), py + LEGPOST_R * math.sin(math.radians(a_arm)), 10)
    label(ax, pr(lp), 'Moving leg against\nthe arm\'s post', (60, 760))
    hp = (px + POST_R * math.cos(math.radians(109)), py + POST_R * math.sin(math.radians(109)), 10)
    label(ax, pr(hp), 'Fixed leg against a holder\npost: 79° … 154°, every 15°.\nFurther round = more preload', (520, 60))
    label(ax, pr((px, py, 10)), 'Legs trimmed to ~11 mm', (640, 820))
    save(fig, os.path.join(OUT, 's7b.png'))

# ============================================================ step 8: holder into the chassis + cam pins
if want('s8'):
    P = base_parts(0.0, HZ_LO, ghosted=('chassis', 'slider', 'cap', 'frame'))
    up, fwd = 28, -10
    parts = [P['chassis'], P['slider'], P['cap'], P['frame']] + led_parts()
    for k in ('holder', 'bridge', 'arm'):
        m, c = P[k]; parts.append((m.translate([0, fwd, up]), c))
    parts.append((Mesh.of(torsion_spring(leg0=11, leg1=11, a0=arm_std_angle(PHI_REST), a_leg1=109)).translate([PIV[0], PIV[1] + fwd, HZ_LO + ARM_Z[1] + up]), COL['spring']))
    for gx in GUIDE_PIN_X:
        parts.append((pin_y(gx, GUIDE_PIN_ZL + HZ_LO + up, H_RW1 + fwd, 12), COL['steel']))
    img, pr = render(parts, W=1400, H=1000, elev=30, azim=-128)
    fig, ax = figure(img)
    for x in (-3.4, 93.4):
        arrow(ax, pr((x, 40 + fwd, HZ_LO + up - 1)), pr((x, 40 + fwd, HZ_LO + 1)), lw=3.2, ms=24)
    arrow(ax, pr((93.4, 30 + fwd, HZ_LO - 1)), pr((93.4, 30 + 4, HZ_LO - 1)), lw=3.2, ms=24)
    label(ax, pr((20, H_RW1 + 4.5, 22)), 'Rear guide posts: the guide pins\nslide back into their vertical slots', (930, 90))
    label(ax, pr((30, 10, HZ_LO + up + 7)), '1. Slider fully FORWARD.\n2. Lower the holder in, a little forward.\n3. Slide it back onto the rear posts.', (40, 90), line=False)
    save(fig, os.path.join(OUT, 's8a.png'))
    # 8b cam pins from inside
    P = base_parts(0.0, HZ_LO, ghosted=('chassis', 'frame', 'cap'))
    parts = [P['chassis'], P['slider'], P['holder'], P['frame']] + led_parts()
    for y in CAM_PIN_Y:
        parts.append((pin_x(y, CAM_PIN_ZL + HZ_LO, 8, 12), COL['steel']))
        parts.append((pin_x(y, CAM_PIN_ZL + HZ_LO, 72, 12), COL['steel']))
    img, pr = render(parts, W=1400, H=950, elev=40, azim=-118)
    fig, ax = figure(img)
    zc = CAM_PIN_ZL + HZ_LO
    for y in CAM_PIN_Y:
        arrow(ax, pr((7, y, zc)), pr((-9, y, zc)), lw=3.2, ms=24)
        arrow(ax, pr((85, y, zc)), pr((100, y, zc)), lw=3.2, ms=24)
    label(ax, pr((-8, 84, zc)), '3 × 12 cam pins (×4): from INSIDE the\nholder, out through its walls into\nthe slider\'s cam slots (press in the holder)', (40, 90))
    label(ax, pr((97, 18, zc)), 'Pins stick out past the slider\nwalls by ~2.5 mm', (930, 860))
    save(fig, os.path.join(OUT, 's8b.png'))

# ============================================================ step 9: slider spring
if want('s9'):
    reg = (-22, 12, 25, 115, -1, 30)
    P = base_parts(0.0, HZ_LO)
    parts = [(clip(P['chassis'][0], *reg), COL['chassis']), (clip(P['slider'][0], *reg), COL['slider']),
             (clip(P['holder'][0], *reg), ghost(COL['holder'])),
             (pin_z(-15.2, 51, 0.6, 12), COL['steel']), (hook_sleeve().translate([-15.2, 51, ANCHOR_TOP]), COL['sleeve']),
             (pin_z(SPRING_TAB_PIN[0], SPRING_TAB_PIN[1], 3.0, 12), COL['steel'])]
    parts.append((ext_spring_between([-15.2, 51, SPRING_HOOK_Z + 0.4], [-16.5, 103, SPRING_HOOK_Z + 0.4]), COL['spring']))
    img, pr = render(parts, W=1400, H=950, elev=45, azim=-150)
    fig, ax = figure(img)
    label(ax, pr((-15.2, 51, 10)), 'Front hook over the anchor pin,\nresting on the hook sleeve', (860, 140))
    label(ax, pr((-16.5, 103, 10)), 'Rear hook over the slider\'s\nspring pin', (80, 160))
    label(ax, pr((-16, 77, 10)), 'Extension spring 6.35 × 50.8 (0.71 wire)\npulls the slider forward', (700, 860))
    label(ax, pr((-17.8, 41, 5.5)), 'More pull: move the anchor pin forward.\nLess: move it back. Aim for 3–5 N latched.', (40, 860), color=ACCENT)
    save(fig, os.path.join(OUT, 's9.png'))

# ============================================================ step 10: latch
if want('s10'):
    reg = (60, 112, 75, 130, -1, 30)
    P = base_parts(STROKE, HZ_HI)
    parts = [(clip(P['chassis'][0], *reg), COL['chassis']), (clip(P['slider'][0], *reg), ghost(COL['slider'])),
             (clip(P['holder'][0], *reg), ghost(COL['holder']))]
    lv = Mesh.of(lever(0.0)).translate([0, 0, 14])
    parts.append((lv, COL['lever']))
    parts.append((Mesh.of(finger_pin()).translate([0, 0, 14]), COL['steel']))
    sx = (LV_HUB_X[0] + LV_HUB_X[1]) / 2
    sp = Mesh.of(comp_spring()).rotate('x', -90).translate([sx, 86, LATCH_SPRING_Z])
    parts.append((sp, COL['spring']))
    parts.append((pin_x(LV_PIV[0], LV_PIV[1], LV_BOSS_X1 + 9, 12), COL['steel']))
    img, pr = render(parts, W=1400, H=1000, elev=30, azim=-35, extra=[(130, 104, 8)])
    fig, ax = figure(img)
    arrow(ax, pr((sx, 110.6, LATCH_SPRING_Z)), pr((sx, 118, LATCH_SPRING_Z)), lw=3, ms=22)
    arrow(ax, pr((100, 96, 12 + 14)), pr((100, 96, 13)), lw=3, ms=22)
    arrow(ax, pr((LV_BOSS_X1 + 8.5, LV_PIV[0], LV_PIV[1])), pr((LV_BOSS_X1 + 0.5, LV_PIV[0], LV_PIV[1])), lw=3, ms=22)
    label(ax, pr((sx, 95, LATCH_SPRING_Z)), '① Compression spring 4.19 × 24.1\ninto the pocket in the spring post', (60, 100))
    label(ax, pr((95, 92, 30)), '② Lever (start with B ●●), its 3 × 20 finger pin\npressed to the bottom of its hole: hold the eject\ncap in and drop the lever straight down, hub between\nthe cheek and the bracket, spring over its peg', (60, 800))
    label(ax, pr((LV_BOSS_X1 + 12, LV_PIV[0], LV_PIV[1])), '③ 3 × 12 pivot pin from the\nboss face, flush with the boss', (960, 820))
    save(fig, os.path.join(OUT, 's10.png'))
    # lever variants
    parts = []
    for i, a in enumerate((-8.0, 0.0, 8.0)):
        parts.append((Mesh.of(lever_print(a)).translate([i * 22, 0, 0]), COL['lever']))
    img, pr = render(parts, W=1400, H=620, elev=60, azim=-70, pad=0.16)
    fig, ax = figure(img)
    for i, t in enumerate(('A  ●\nholds harder', 'B  ●●\nneutral: start here', 'C  ●●●\nreleases easier')):
        x, _ = pr((i * 22 + 7, 7, 10))
        ax.text(x, 610, t, fontsize=16, ha='center', va='bottom', color=INK)
    save(fig, os.path.join(OUT, 's10b.png'))

# ============================================================ step 11: RC522 MINI
if want('s11'):
    rc = rc522_board()

    def bm(m, dz=0):
        return Mesh.of(m).rotate('z', 90).translate([RC_X0 + RC_W, RC_Y0, dz - 1.6])
    keys = (('pcb', COL['pcb']), ('coil', COL['coil']), ('chips', '#4a4a4a'), ('header', COL['header']), ('pins', '#d4c27a'), ('housings', COL['housing']))
    # (a) board onto the tray, from above
    lift = 16
    parts = [(rc522_tray(), COL['tray'])]
    parts += [(bm(rc[k], lift), c) for k, c in keys] + [(bm(w, lift), c) for c, w in rc['wires']]
    img, pr = render(parts, W=1400, H=950, elev=40, azim=-125)
    fig, ax = figure(img)
    for u, v in ((2.25, 2.0), (2.25, 23.0)):
        x, y = rc_xy(u, v)
        arrow(ax, pr((x, y, lift - 2.5)), pr((x, y, -1.2)), lw=2.6, ms=20)
    label(ax, pr((RC_X0 + 8, RC_Y0 + 14, lift + 0.1)), 'Antenna side (printed coil) UP', (40, 100))
    label(ax, pr((26.5, RC_YH + 14, lift - 3)), 'Leads on first, header end to the rear.\nRun them straight back ≥ 20 mm', (740, 90))
    label(ax, pr((RC_X0 + 2, RC_Y0 + 2.25, -1.8)), 'Four pegs: the two corner holes and\nthe two inner holes at the far end', (40, 860))
    label(ax, pr((RC_X0 + 12.5, RC_Y0 + RC_HDR_U, lift + 1.8)), 'Header solder tails: trim to ≤ 1.8 mm\n(they sit in a 2 mm groove in the base)', (860, 860))
    save(fig, os.path.join(OUT, 's11a.png'))
    # (b) tray up under the base, from below
    drop = -16
    base = clip(chassis(), -5, 70, 40, 129, -1, 30)
    parts = [(base, ghost(COL['chassis'], 0.3)), (rc522_tray().translate([0, 0, drop]), COL['tray'])]
    parts += [(bm(rc[k], drop), c) for k, c in keys] + [(bm(w, drop), c) for c, w in rc['wires']]
    for tx, ty in TRAY_INSERTS:
        parts.append((screw_at(tx, ty, TRAY_TOP - TRAY_T + drop - 14, 8, up=True), COL['screw']))
    img, pr = render(parts, W=1400, H=1000, elev=-30, azim=-120, light=(0.4, -0.5, -0.8))
    fig, ax = figure(img)
    for tx, ty in TRAY_INSERTS:
        arrow(ax, pr((tx, ty, TRAY_TOP - TRAY_T + drop - 14.5)), pr((tx, ty, TRAY_TOP - TRAY_T + drop - 0.5)), lw=2.6, ms=20)
        arrow(ax, pr((tx + 3.5, ty, TRAY_TOP + drop + 1)), pr((tx + 3.5, ty, -0.6)), lw=2.6, ms=20)
    label(ax, pr((45, 100, TRAY_TOP - TRAY_T + drop - 16)), 'M2.5 × 8 (×2) through the tray\ninto the ridge inserts', (960, 880))
    label(ax, pr((26.5, 70, drop - 4)), 'Tray with the board on it, offered up\nunder the base (board against the base)', (40, 880))
    label(ax, pr((40, 80, 0)), 'Chassis seen from underneath', (40, 90), line=False)
    save(fig, os.path.join(OUT, 's11b.png'))

# ============================================================ step 12: bench feet + fascia
if want('s12'):
    s, hz = STROKE, HZ_HI
    P = base_parts(s, hz)
    parts = list(P.values()) + led_parts()
    parts.append((ext_spring_between([-15.2, 51, 9.4], [-16.5, 103 + s, 9.4]), COL['spring']))
    dz = -22
    for mx, my in MOUNT_HOLES:
        parts.append((bench_foot().translate([mx, my, -BENCH_FOOT_H + dz]), COL['foot']))
        parts.append((Mesh.of(insert()).translate([mx, my, dz + 6]), COL['brass']))
        parts.append((screw_at(mx, my, BASE_T + 14, 6), COL['screw']))
    fy = -30
    parts.append((fascia().translate([0, fy, 0]), COL['fascia']))
    for fx, fz in FASCIA_PIN:
        parts.append((pin_y(fx, fz, fy - 16, 12), COL['steel']))
    img, pr = render(parts, W=1500, H=1050, elev=24, azim=-124)
    fig, ax = figure(img)
    for mx, my in MOUNT_HOLES:
        arrow(ax, pr((mx, my, dz + 1)), pr((mx, my, -1.0)), lw=2)
        arrow(ax, pr((mx, my, BASE_T + 13.5)), pr((mx, my, BASE_T + 2)), lw=2)
    arrow(ax, pr((45, fy + 3, 12)), pr((45, CASE_FRONT_Y - 0.5, 12)), lw=3)
    label(ax, pr((-16.5, 14, dz - BENCH_FOOT_H)), 'Bench feet (×4): heat-set an M2.5\ninsert into the top of each', (40, 930))
    label(ax, pr((107.5, 14, BASE_T + 16)), 'M2.5 × 6 (×4) down through the\nmounting holes into the feet', (980, 90))
    label(ax, pr((-16.5, fy - 16, 18)), 'Fascia: 3 × 12 pins (×2) through the\nfascia into the uprights', (40, 120))
    save(fig, os.path.join(OUT, 's12.png'))

# ============================================================ step 13: test and tune
if want('s13'):
    s, hz = 0.0, HZ_LO
    P = base_parts(s, hz)
    parts = list(P.values()) + led_parts()
    parts.append((ext_spring_between([-15.2, 51, 9.4], [-16.5, 103, 9.4]), COL['spring']))
    parts.append((Mesh.of(torsion_spring(leg0=11, leg1=11, a0=arm_std_angle(PHI_REST), a_leg1=109)).translate([PIV[0], PIV[1], hz + ARM_Z[1]]), COL['spring']))
    d, sh, lb = disk()
    off = [0, 97 - 93.9, hz + H_FLOOR]
    parts += [(Mesh.of(d).translate(off), COL['disk']), (Mesh.of(sh).translate(off), '#b8bcc2'), (Mesh.of(lb).translate(off), '#f3efe4')]
    for mx, my in MOUNT_HOLES:
        parts.append((bench_foot().translate([mx, my, -BENCH_FOOT_H]), COL['foot']))
    parts.append((fascia(), COL['fascia']))
    img, pr = render(parts, W=1500, H=1050, elev=55, azim=-115)
    fig, ax = figure(img)
    pts = [((-17, 47, 6), 1, (40, 260)), ((PIV[0] - 6, PIV[1] + 5, hz + 12), 2, (1250, 140)), ((103, 104, 18), 3, (1300, 520)),
           ((26.5, 77.5, hz + 6), 4, (560, 140)), ((LED_CX, -3, 2), 5, (90, 860)), ((85, -12, 4), 6, (760, 960))]
    for p, n, at in pts:
        xy = pr(p)
        ax.annotate('', xy=xy, xytext=at, arrowprops=dict(arrowstyle='-', color=ACCENT, lw=1.2))
        badge(ax, at, n)
    save(fig, os.path.join(OUT, 's13.png'))

print('done', ONLY or 'all')
