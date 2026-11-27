"""
Retro Amiga Drive - load/eject mechanism test rig v1.
Assembly coordinates (mm):
  X across the drive (disk x 0..90, model coords)
  Y into the drive (0 = bezel front face, disk trailing edge rests at Y 3 when loaded)
  Z up (0 = underside of chassis base)
Holder parts are modelled in holder-local Z (0 = holder underside) and placed at HZ.
Slider parts are modelled at the loaded position (offset S = 0); ejected S = 7.
"""
import math
from cadlib import *

# ---------------------------------------------------------------- fits (tune from the coupon)
D_PRESS = 3.00      # modelled hole for a pressed 3 mm pin
D_RUN = 3.30        # modelled hole a 3 mm pin turns in
SLOT_W = 3.30       # cam slot / guide slot width for 3 mm pins

# ---------------------------------------------------------------- disk + key heights
DISK_W, DISK_L, DISK_T = 90.0, 93.9, 3.3
BASE_T = 3.0
HZ_LO, HZ_HI = 8.6, 11.6          # holder underside, loaded / raised
H_FLOOR = 2.0
STROKE = 7.0                       # slider travel loaded -> latched
RAMP_S0, RAMP_S1 = 1.7, 6.7        # cam ramp runs over this slider offset range
SLOT_Z0 = HZ_HI + H_FLOOR - 0.5    # bezel slot bottom = lip height (clears in last 0.5 of lift)
SLOT_Z1 = HZ_HI + H_FLOOR + DISK_T + 0.8

# holder
HX0, HX1 = -3.4, 93.4              # outer faces of holder walls
HXI0, HXI1 = -0.4, 90.4            # inner faces
HY0 = 3.5
H_RW0, H_RW1 = 113.5, 117.5        # holder rear wall
H_WALL_TOP = 7.2
CAM_PIN_Y = (18.0, 84.0)
CAM_PIN_ZL = 4.0                   # holder-local
GUIDE_PIN_X = (20.0, 60.0)
GUIDE_PIN_ZL = 5.0
PIV = (80.0, 104.5)                # arm pivot
POST_R, POST_RAD = 7.5, 1.2
POST_ANGLES = (79, 94, 109, 124, 139, 154)
PEG_POSTS = (94, 139)
SHELF = (70.0, 90.4, 102.0, 113.5, 12.8, 14.8)   # x0 x1 y0 y1 z0 z1 (local)
NOTCH_Y = (96.5, 104.5)            # finger notch in right holder wall
OVERTRAVEL_Y = 100.0              # disk leading-edge hard stop

# arm (pivot-local, holder-local z)
ARM_R = 30.0
ARM_W = 5.0
ARM_Z = (2.3, 5.3)
BOSS_R = 2.55                      # torsion spring 7.87 OD / 6.0 ID sits on this
BOSS_TOP = 12.3
TAIL_R = (3.0, 7.8)
TAIL_W = 3.0
LEGPOST_R = 7.5

# slider
SW_L = (-8.9, -3.9)
SW_R = (93.9, 98.9)
S_Y0, S_Y1 = 3.0, 110.0            # walls (front face touches bezel when loaded)
SF_Y0, SF_Y1 = 6.5, 104.0          # floor
S_FLOOR_Z = (3.0, 8.0)
S_WALL_TOP = 21.0
RIDGE_X = 45.0
RIDGE_W0, RIDGE_W1, RIDGE_H = 8.0, 14.0, 3.0
DOVE_CLR = 0.3

# latch lever
LV_TOOTH_X = (99.4, 104.6)          # tooth/finger plate
LV_HUB_X = (104.4, 109.0)           # hub plate (outboard of the catch tab)
LV_PIV = (104.0, 6.6)              # (y, z) pivot axis along X, level with the catch
FINGER = (85.0, 99.4, 97.3, 100.3, 14.7, 16.9)   # x0 x1 y0 y1 z0 z1
TOOTH = (92.5, 95.5, 4.5, 8.0)     # y0 y1 z0 z1 (at rest, latched)
TAB_TOP = 6.0
LATCH_SPRING_Z = 15.5
LATCH_POCKET_END = 126.0           # 4.19 x 24.1 spring installs at 20 mm (web back face at y 106)
NOTCH_D = 1.5

# chassis
CH_X = (-23.0, 118.0)
CH_Y = (0.0, 129.0)
BEZEL_PIN = ((-13.5, 12.0), (108.0, 12.0))   # (x, z)
SPRING_TAB_PIN = (-16.5, 103.0)               # slider-local (x, y)
ANCHOR_ROWS = ((-17.8, (37, 41, 45, 49, 53, 57)), (-15.2, (39, 43, 47, 51, 55)))
ANCHOR_TOP = 5.5                   # boss top; a printed sleeve lifts the hook to the tab height
SPRING_HOOK_Z = 9.0


def arm_std_angle(phi):
    """arm direction as a standard angle (deg) for phi measured from -Y towards -X"""
    return 270.0 - phi


def arm_phi_for_edge(edge_y):
    """arm angle when the tip pad touches a disk leading edge at edge_y"""
    dy = (edge_y + ARM_W / 2) - PIV[1]
    return math.degrees(math.acos(-dy / ARM_R))


PHI_REST = arm_phi_for_edge(77.0)
PHI_TRIP = arm_phi_for_edge(99.3)
PHI_OVER = arm_phi_for_edge(OVERTRAVEL_Y)


# ================================================================= holder
def holder():
    parts = []
    # floor
    parts.append(box(HX0 + 0.2, HX1 - 0.2, HY0 + 0.3, H_RW1 - 0.1, 0, H_FLOOR))
    # side walls with top lips (one L-profile each, 45-degree lip undersides)
    lw = [(HX0, 0), (HXI0, 0), (HXI0, 5.6), (HXI0 + 1.5, 7.1), (HXI0 + 1.5, H_WALL_TOP), (HX0, H_WALL_TOP)]
    rw = [(HXI1, 0), (HX1, 0), (HX1, H_WALL_TOP), (HXI1 - 1.5, H_WALL_TOP), (HXI1 - 1.5, 7.1), (HXI1, 5.6)]
    for p in (lw, rw):
        parts.append(prism_xz(p, HY0, H_RW0 + 0.5))
    # rear wall
    parts.append(box(HX0 + 0.3, HX1 - 0.3, H_RW0, H_RW1, 0, H_WALL_TOP - 0.3))
    # tall rear-right walls that carry the separate pivot bridge (shelf)
    sx0, sx1, sy0, sy1, sz0, sz1 = SHELF
    parts.append(box(sx0, HX1 - 0.2, H_RW0 + 0.2, H_RW1 - 0.2, 0.3, sz0))   # rear wall, tall part
    parts.append(box(HXI1 - 0.3, HX1 - 0.2, NOTCH_Y[1] + 0.5, H_RW0 + 0.3, 0.3, sz0))  # right wall, tall part
    # spring-leg posts; two of them run on up as locating pegs for the bridge
    for a in POST_ANGLES:
        px = PIV[0] + POST_R * math.cos(math.radians(a))
        py = PIV[1] + POST_R * math.sin(math.radians(a))
        top = sz1 - 0.2 if a in PEG_POSTS else sz0
        parts.append(cyl_z(px, py, POST_RAD, H_FLOOR, top))
    # washer the arm hub sits on
    parts.append(cyl_z(PIV[0], PIV[1], 3.0, H_FLOOR, ARM_Z[0]))
    # overtravel stop (left, clear of arm and latch finger)
    parts.append(box(4.0, 18.0, OVERTRAVEL_Y, OVERTRAVEL_Y + 3.5, H_FLOOR, 5.0))
    h = union(parts)

    cuts = []
    # floor window (lighter, less drag; hub never touches)
    cuts.append(box(7.6, 82.4, 14.0, 90.0, -1, H_FLOOR + 0.01))
    # lead-in chamfer on floor front edge
    cuts.append(prism_yz([(HY0 - 0.01, H_FLOOR + 0.01), (HY0 + 1.2, H_FLOOR + 0.01), (HY0 - 0.01, H_FLOOR - 1.2)],
                         HX0 - 1, HX1 + 1))
    # latch-finger notch in the right wall (open top)
    cuts.append(box(HXI1 - 1.6, HX1 + 0.01, NOTCH_Y[0], NOTCH_Y[1], H_FLOOR, 30))
    # cam pin holes (press) through the side walls, along X
    for y in CAM_PIN_Y:
        for x0, x1 in ((HX0 - 0.1, HXI0 + 0.1), (HXI1 - 0.1, HX1 + 0.1)):
            cuts.append(hole_x(y, CAM_PIN_ZL, D_PRESS / 2, x0, x1, tear=False))
    # guide pin holes (press) through the rear wall, along Y
    for x in GUIDE_PIN_X:
        cuts.append(hole_y(x, GUIDE_PIN_ZL, D_PRESS / 2, H_RW0 - 0.1, H_RW1 + 0.1))
    # arm pivot pin: press in the floor
    cuts.append(cyl_z(PIV[0], PIV[1], D_PRESS / 2, -1, H_FLOOR + 0.5))
    return h - union(cuts)


def pivot_bridge():
    """separate shelf that holds the top of the arm pin (holder-local coords)"""
    sx0, sx1, sy0, sy1, sz0, sz1 = SHELF
    b = box(sx0, sx1, sy0, sy1, sz0, sz1)
    cuts = [cyl_z(PIV[0], PIV[1], D_PRESS / 2, sz0 - 1, sz1 + 1)]
    for a in PEG_POSTS:
        px = PIV[0] + POST_R * math.cos(math.radians(a))
        py = PIV[1] + POST_R * math.sin(math.radians(a))
        cuts.append(cyl_z(px, py, POST_RAD + 0.2, sz0 - 1, sz1 + 1))
    return b - union(cuts)


# ================================================================= arm (pivot-local xy, holder-local z)
def arm(phi=None):
    if phi is None:
        phi = PHI_REST
    a = math.radians(arm_std_angle(phi))
    ux, uy = math.cos(a), math.sin(a)
    parts = []
    z0, z1 = ARM_Z
    parts.append(cyl_z(0, 0, 4.0, z0, z1))
    # bar to the tip pad
    tip = (ARM_R * ux, ARM_R * uy)
    bar = CS.batch_hull([circle2(0, 0, ARM_W / 2), circle2(tip[0], tip[1], ARM_W / 2)])
    parts.append(bar.extrude(z1 - z0).translate([0, 0, z0]))
    # tail (rest stop), opposite the bar
    t = (math.cos(a + math.pi), math.sin(a + math.pi))
    n = (-t[1], t[0])
    p = [(t[0] * TAIL_R[0] + n[0] * TAIL_W / 2, t[1] * TAIL_R[0] + n[1] * TAIL_W / 2),
         (t[0] * TAIL_R[1] + n[0] * TAIL_W / 2, t[1] * TAIL_R[1] + n[1] * TAIL_W / 2),
         (t[0] * TAIL_R[1] - n[0] * TAIL_W / 2, t[1] * TAIL_R[1] - n[1] * TAIL_W / 2),
         (t[0] * TAIL_R[0] - n[0] * TAIL_W / 2, t[1] * TAIL_R[0] - n[1] * TAIL_W / 2)]
    parts.append(prism_xy(p, z0, z1))
    # spring boss and the post the moving leg bears on
    parts.append(cyl_z(0, 0, BOSS_R, z1, BOSS_TOP))
    parts.append(cyl_z(LEGPOST_R * ux, LEGPOST_R * uy, POST_RAD, z1, BOSS_TOP))
    am = union(parts)
    am = am - cyl_z(0, 0, D_RUN / 2, z0 - 1, BOSS_TOP + 1)
    return am


def arm_in_holder(phi=None):
    return arm(phi).translate([PIV[0], PIV[1], 0])


# ================================================================= slider (loaded position)
def cam_slot_profile():
    """slots in the slider walls, (y,z) profile"""
    zl = HZ_LO + CAM_PIN_ZL
    zh = HZ_HI + CAM_PIN_ZL
    out = None
    for yp in CAM_PIN_Y:
        pts = [(yp - STROKE - 1.0, zh), (yp - RAMP_S1, zh), (yp - RAMP_S0, zl), (yp + 0.5, zl)]
        s = slot2(pts, SLOT_W / 2)
        out = s if out is None else out + s
    return out


def slider():
    parts = []
    z0 = S_FLOOR_Z[0]
    parts.append(box(SW_L[0], SW_R[1], SF_Y0, SF_Y1, *S_FLOOR_Z))
    for x0, x1 in (SW_L, SW_R):
        parts.append(box(x0, x1, S_Y0, S_Y1, z0, S_WALL_TOP))
    # left spring anchor tab
    parts.append(box(-19.0, SW_L[0] + 0.01, 98.0, 108.0, z0, SPRING_HOOK_Z))
    # right latch catch tab
    parts.append(box(SW_R[1] - 0.01, 104.0, 80.0, 96.5, z0, TAB_TOP))
    # eject button
    parts.append(box(94.0, 99.4, -8.0, S_Y0 + 1.0, S_FLOOR_Z[0], 12.0))
    s = union(parts)

    cuts = []
    # floor windows
    cuts.append(box(0.0, 36.0, 14.0, 96.0, z0 - 1, 9))
    cuts.append(box(54.0, 90.0, 14.0, 96.0, z0 - 1, 9))
    # dovetail groove (wide inside, narrow at the opening)
    w0 = RIDGE_W0 + 2 * DOVE_CLR
    w1 = RIDGE_W1 + 2 * DOVE_CLR
    hgt = RIDGE_H + DOVE_CLR
    groove = [(RIDGE_X - w0 / 2, z0 - 0.5), (RIDGE_X + w0 / 2, z0 - 0.5),
              (RIDGE_X + w0 / 2, z0), (RIDGE_X + w1 / 2, z0 + hgt),
              (RIDGE_X - w1 / 2, z0 + hgt), (RIDGE_X - w0 / 2, z0)]
    cuts.append(prism_xz(groove, SF_Y0 - 1, SF_Y1 + 1))
    # cam slots through both walls
    prof = cam_slot_profile()
    for x0, x1 in (SW_L, SW_R):
        cuts.append(prism_yz(prof, x0 - 0.1, x1 + 0.1))
    # latch finger window in the right wall
    cuts.append(box(SW_R[0] - 0.1, SW_R[1] + 0.1, 89.0, 105.0, 12.6, 19.2))
    # spring pin hole in the left tab (through; pin bottom runs in a groove in the base)
    cuts.append(cyl_z(SPRING_TAB_PIN[0], SPRING_TAB_PIN[1], D_PRESS / 2, z0 - 1, SPRING_HOOK_Z + 1))
    # latch notch in the right tab
    ny0, ny1 = TOOTH[0] - STROKE, TOOTH[1] - STROKE
    cuts.append(box(SW_R[1] - 0.1, 104.1, ny0 - 1.5, ny1 + 0.3, TAB_TOP - NOTCH_D, TAB_TOP + 1))
    return s - union(cuts)


# ================================================================= latch lever (assembly coords, at rest)
def lever(tooth_angle=0.0):
    """tooth_angle > 0: rear (latch) face leans back at the top -> easier release;
    < 0: undercut -> holds harder"""
    y0, y1, tz0, tz1 = TOOTH
    py, pz = LV_PIV
    ta = math.tan(math.radians(tooth_angle))
    tooth = CS([ccw([(y0, tz0), (y1, tz0), (y1 + ta * (tz1 - tz0), tz1), (y0, tz1)])])
    tp = tooth + rect2(y0, 100.5, tz1 - 0.01, 17.5)
    tplate = prism_yz(tp, LV_TOOTH_X[0], LV_TOOTH_X[1])
    hp = (circle2(py, pz, 3.5) + rect2(py - 3.5, py + 2.0, pz, 17.5) + rect2(96.0, py + 2.0, 9.0, 17.5))
    hp = (hp + tp) - circle2(py, pz, D_RUN / 2)   # hub plate also carries the tooth outline: no overhangs when printed hub-face down
    hplate = prism_yz(hp, LV_HUB_X[0], LV_HUB_X[1])
    fx0, fx1, fy0, fy1, fz0, fz1 = FINGER
    finger = box(fx0, LV_TOOTH_X[0] + 0.01, fy0, fy1, fz0, fz1)
    return union([tplate, hplate, finger])


def _rot_pt(y, z, theta_deg):
    t = math.radians(-theta_deg)
    py, pz = LV_PIV
    dy, dz = y - py, z - pz
    return (py + dy * math.cos(t) - dz * math.sin(t), pz + dy * math.sin(t) + dz * math.cos(t))


def lever_theta_finger(edge_y):
    """lever angle (deg) when the disk leading edge at edge_y touches the finger"""
    fx0, fx1, fy0, fy1, fz0, fz1 = FINGER
    lo, hi = 0.0, 60.0
    for _ in range(60):
        mid = (lo + hi) / 2
        ymin = min(_rot_pt(fy0, fz0, mid)[0], _rot_pt(fy0, fz1, mid)[0])
        if ymin < edge_y:
            lo = mid
        else:
            hi = mid
    return hi


def lever_theta_ride():
    """lever angle (deg) with the tooth riding on the catch-tab top"""
    y0, y1, tz0, tz1 = TOOTH
    lo, hi = 0.0, 40.0
    for _ in range(60):
        mid = (lo + hi) / 2
        zmin = min(_rot_pt(y0, tz0, mid)[1], _rot_pt(y1, tz0, mid)[1])
        if zmin < TAB_TOP:
            lo = mid
        else:
            hi = mid
    return hi


def tooth_bottom(theta_deg):
    y0, y1, tz0, tz1 = TOOTH
    return min(_rot_pt(y0, tz0, theta_deg)[1], _rot_pt(y1, tz0, theta_deg)[1])


def lever_rotated(theta_deg, tooth_angle=0.0):
    """positive theta = finger pushed back (+Y), tooth lifts"""
    return rot_x(lever(tooth_angle), -theta_deg, LV_PIV[0], LV_PIV[1])


# ================================================================= chassis
def chassis():
    x0, x1 = CH_X
    y0, y1 = CH_Y
    parts = [box(x0, x1, y0, y1, 0, BASE_T)]
    # dovetail ridge (narrow at the base, wide at the top)
    rid = [(RIDGE_X - RIDGE_W0 / 2, BASE_T - 0.01), (RIDGE_X + RIDGE_W0 / 2, BASE_T - 0.01),
           (RIDGE_X + RIDGE_W1 / 2, BASE_T + RIDGE_H), (RIDGE_X - RIDGE_W1 / 2, BASE_T + RIDGE_H)]
    parts.append(prism_xz(rid, 4.0, SF_Y1 + STROKE + 0.8))
    # slider rear stop (limits the eject stroke to 7.8)
    parts.append(box(RIDGE_X - 8, RIDGE_X + 8, SF_Y1 + STROKE + 0.8, SF_Y1 + STROKE + 4.8, BASE_T - 0.01, 8.0))
    # bezel posts
    parts.append(box(-17.0, -10.0, 3.0, 12.0, BASE_T - 0.01, 22.0))
    parts.append(box(104.0, 112.0, 3.0, 12.0, BASE_T - 0.01, 22.0))
    # spring anchor boss
    parts.append(box(-20.0, -13.0, 35.0, 59.0, BASE_T - 0.01, ANCHOR_TOP))
    # holder rear guide posts
    for gx in GUIDE_PIN_X:
        parts.append(box(gx - 4, gx + 4, H_RW1 + 1.0, H_RW1 + 7.5, BASE_T - 0.01, 22.0))
    # latch pivot bracket
    parts.append(box(LV_HUB_X[1] + 0.4, LV_HUB_X[1] + 7.4, LV_PIV[0] - 4.0, LV_PIV[0] + 4.0, BASE_T - 0.01, 12.0))
    # latch spring post
    parts.append(box(104.2, 109.4, 115.0, 128.5, BASE_T - 0.01, 20.0))
    c = union(parts)

    cuts = []
    # bezel pin holes (along Y, press)
    for bx, bz in BEZEL_PIN:
        cuts.append(hole_y(bx, bz, D_PRESS / 2, 2.9, 12.1))
    # spring anchor holes (blind, press)
    for ax, ys in ANCHOR_ROWS:
        for ay in ys:
            cuts.append(cyl_z(ax, ay, D_PRESS / 2, 0.6, ANCHOR_TOP + 1))
    # groove under the slider spring pin path
    cuts.append(box(SPRING_TAB_PIN[0] - 2.2, SPRING_TAB_PIN[0] + 2.2, 98.0, 116.0, BASE_T - 1.0, BASE_T + 1))
    # holder guide slots (vertical, through in Y)
    zl = HZ_LO + GUIDE_PIN_ZL
    zh = HZ_HI + GUIDE_PIN_ZL
    for gx in GUIDE_PIN_X:
        slot = slot2([(gx, zl), (gx, zh)], SLOT_W / 2)
        cuts.append(prism_xz(slot, H_RW1 + 0.9, H_RW1 + 7.6))
    # latch pivot pin (along X, press)
    cuts.append(hole_x(LV_PIV[0], LV_PIV[1], D_PRESS / 2, LV_HUB_X[1] + 0.3, LV_HUB_X[1] + 7.5))
    # latch spring pocket (along Y)
    cuts.append(hole_y(106.7, LATCH_SPRING_Z, 2.6, 114.9, LATCH_POCKET_END))
    return c - union(cuts)


def latch_spacer():
    """3 mm disc for the bottom of the latch-spring pocket (use with the 4.57 x 19 spring)"""
    return cyl_z(0, 0, 2.3, 0, 3.0)


def hook_sleeve():
    """lifts the front spring hook from the anchor boss to the slider-tab height"""
    h = SPRING_HOOK_Z - ANCHOR_TOP
    return cyl_z(0, 0, 2.75, 0, h) - cyl_z(0, 0, D_RUN / 2, -1, h + 1)


# ================================================================= bezel
def bezel():
    x0, x1 = CH_X
    b = box(x0, x1, 0.0, 3.0, BASE_T, 24.0)
    cuts = [box(HXI0 - 0.2, HXI1 + 0.2, -1, 4, SLOT_Z0, SLOT_Z1),
            box(93.6, 99.8, -1, 4, BASE_T - 1, 12.4)]
    # lead-in chamfers on the slot front edges
    w0, w1 = HXI0 - 0.2, HXI1 + 0.2
    cuts.append(prism_yz([(-0.1, SLOT_Z1 - 0.01), (-0.1, SLOT_Z1 + 1.0), (1.0, SLOT_Z1 - 0.01)], w0, w1))
    cuts.append(prism_yz([(-0.1, SLOT_Z0 + 0.01), (1.0, SLOT_Z0 + 0.01), (-0.1, SLOT_Z0 - 1.0)], w0, w1))
    for bx, bz in BEZEL_PIN:
        cuts.append(hole_y(bx, bz, D_PRESS / 2, -1, 4, tear=False))
    return b - union(cuts)


# ================================================================= fit-test coupon
def coupon():
    """plate with vertical holes + wall with horizontal holes and slots.
    Hole order (small -> large) runs from the chamfered corner."""
    sizes = [2.8, 2.9, 3.0, 3.1, 3.2, 3.3]
    plate = box(0, 66, 0, 16, 0, 4)
    wall = box(0, 66, 16, 22, 0, 16)
    c = plate + wall
    # arm-boss test pegs (5.1 / 5.4 / 5.7) with running bores
    pegs = []
    for i, d in enumerate([5.1, 5.4, 5.7]):
        pegs.append(cyl_z(48 + i * 7, 8, d / 2, 4, 12))
    c = union([c] + pegs)
    cuts = []
    for i, d in enumerate(sizes):
        cuts.append(cyl_z(5 + i * 7, 8, d / 2, -1, 5))                  # vertical holes
        cuts.append(hole_y(5 + i * 7, 5.0, d / 2, 15, 23))                # horizontal holes
    for i, w in enumerate([3.1, 3.2, 3.3, 3.4, 3.5]):
        s = slot2([(4 + i * 12.5, 11.5), (11 + i * 12.5, 11.5)], w / 2)  # horizontal slots
        cuts.append(prism_xz(s, 15, 23))
    for i in range(3):
        cuts.append(cyl_z(48 + i * 7, 8, D_RUN / 2, 3, 13))
    # orientation chamfer at the small-hole corner
    cuts.append(prism_xy([(-1, -1), (4, -1), (-1, 4)], -1, 30))
    return c - union(cuts)
