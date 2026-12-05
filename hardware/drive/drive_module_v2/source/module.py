"""
Retro Amiga Drive - load/eject mechanism MODULE v2 (bench-testable, drops into the A1011 case).
Assembly coordinates (mm):
  X across the drive (disk x 0..90, model coords)
  Y into the drive (0 = bezel front face, disk trailing edge rests at Y 3 when loaded)
  Z up (0 = underside of chassis base)
Holder parts are modelled in holder-local Z (0 = holder underside) and placed at HZ.
Slider parts are modelled at the loaded position (offset S = 0); ejected S = 7.

Case datum (A1011_reference_1to1.stl: origin case centre, -Y front, Z = desk):
  case_x = x - CASE_DX      case_y = y + CASE_DY      case_z = z + CASE_DZ
"""
import math
from cadlib import *

# ---------------------------------------------------------------- fits (tune from the coupon)
# Fine coupon results, 2 Dec 2026 (PETG). Holes are sized by how they lie on the print bed:
D_PRESS_V = 3.30    # pressed 3 mm pin, hole vertical when printed (coupon: good grip; 3.25 too tight, 3.35 wobbly)
D_PRESS_H = 3.10    # pressed 3 mm pin, hole horizontal when printed, teardrop (coupon: good grip; 3.05 / 3.15 no)
D_PRESS_H_SHORT = 3.03   # the same in a short hole (holder: 3 mm side walls, 4 mm rear wall): 3.10 was loose there;
                         # 3.03 chosen from the holder hole coupon (6 Dec 2026)
                         # (5 Dec 2026). The coupon's 6 mm wall gripped at 3.10; too tight can be reamed with a 3 mm drill
D_RUN = 3.35        # a 3 mm pin turns in it (all running holes print vertical): one step over the press size
SLOT_W = 3.10       # cam slot / guide slot width for 3 mm pins (coupon: runs freely)

# ---------------------------------------------------------------- module -> case datum
# measured from the reference: slot x -48.25..49.30, z 29.10..37.35 (desk); button x 30.95..49.60,
# z 19.00..26.25, front at y -107.69; case front face y -103.2
CASE_DX = 44.5                     # disk centre (x 45) sits on the slot centre (case x 0.5)
CASE_DY = -100.3                   # module y 0 (lip front face) is 0.2 behind a 2.7 mm front wall
CASE_DZ = 17.95                    # raised disk centred in the slot
CASE_FRONT_Y = -103.2 - CASE_DY    # case front face in module coords (-2.9)
CASE_WALL = 2.7
CASE_SLOT = (-48.25 + CASE_DX, 49.30 + CASE_DX, 29.10 - CASE_DZ, 37.35 - CASE_DZ)   # x0 x1 z0 z1
BTN = (30.95 + CASE_DX, 49.60 + CASE_DX, 19.00 - CASE_DZ, 26.25 - CASE_DZ)          # x0 x1 z0 z1
BTN_PROUD_EJECTED = 1.3            # cap stands 1.3 mm proud with no disk, 8.3 mm with a disk in (as the FZ-354)
# Eject button as the Chinon FZ-354's (measured from chinon-fz-354-v2.stl, 30 Nov 2026): sharp corners;
# 17.56 x 5.56 at 6.3 from the tip, sides tapering 4.9 deg to 16.71 x 4.71 at 1.3 from the tip; tip edges R1.4
# (flat front 13.7 x 1.7); 8.3 from its flange to the tip. Here: the same tip, 17.56 x 5.56 behind the taper,
# 8.3 proud of the case front with a disk in. Centred in the A1011 case opening BTN (18.65 x 7.25), which stays.
CAP_W0, CAP_H0 = 17.56, 5.56
CAP_TAPER = 0.085                  # per side, per mm
CAP_TAPER_L = 6.3                  # taper length, from the tip
CAP_TIP_R = 1.4
CAP_VISIBLE = 8.3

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
H_RW_TOP = 9.0                     # rear wall: covers the guide-pin teardrops (tip 7.1) with 1.9 to spare
CAM_PIN_Y = (18.0, 84.0)
CAM_PIN_ZL = 4.0                   # holder-local
GUIDE_PIN_X = (20.0, 60.0)
GUIDE_PIN_ZL = 5.0
PIV = (80.0, 104.5)                # arm pivot
POST_R, POST_RAD = 7.5, 1.2
POST_ANGLES = (79, 94, 109, 124, 139, 154)
PEG_POSTS = (94, 139)
SHELF = (70.0, 90.4, 102.0, 113.5, 12.8, 15.3)   # x0 x1 y0 y1 z0 z1 (local): the tall walls under it start at x0
# Bridge outline (4 Dec 2026): v2's 70-90.4 x 102-113.5 left 0.12 behind a peg hole and 0.85 in front of the pin.
# Now it covers both tall walls (rear 113.7-117.3, right 90.1-93.2) and leaves >= 3.3 round every hole.
BRIDGE_XY = (67.5, 93.2, 99.5, 117.3)
ARM_PIN_L = 20.0                   # arm pivot: a full 3 x 20 (4 Dec 2026). Flush with the floor, its top came within 1.3 of
ARM_PIN_Z0 = -2.0                  # the case skin, so it sits 2 lower: 2.0 out under the holder floor (into a groove in
                                   # the slider floor) and 2.7 above the bridge, 3.3 from the case skin
ARM_PIN_GROOVE = 1.8               # groove depth in the slider floor's top (pin bottom 1.4 below it at HZ_LO, + 0.4)
BRIDGE_CAPTURE = 1.0               # every spring post runs 1.0 up into a groove under the bridge (held at both ends)
BRIDGE_LIP = 3.0                   # L-shaped lip down inside the corner of the tall walls (locks the bridge square)
NOTCH_Y = (96.5, 104.5)            # finger notch in right holder wall
OVERTRAVEL_Y = 100.0              # disk leading-edge hard stop

# arm (pivot-local, holder-local z)
ARM_R = 30.0
ARM_W = 5.0
ARM_Z = (2.3, 5.3)
BOSS_R = 2.875                     # Ø5.75 (coupon, 2 Dec 2026): the torsion spring (6.0 ID) drops on with a little play
BOSS_TOP = 12.3
TAIL_R = (3.0, 7.8)
TAIL_W = 3.0
LEGPOST_R = 7.5
LEGPOST_RAD = 1.75                 # the moving leg's post (Ø3), buttressed on the side away from the leg

# slider
SW_L = (-7.9, -3.9)
SW_R = (93.9, 97.9)
S_Y0, S_Y1 = 3.0, 110.0            # walls (front face touches bezel when loaded)
SF_Y0, SF_Y1 = 3.0, 104.0          # floor (front edge stops on the lip wall)
S_FLOOR_Z = (3.0, 8.0)
S_WALL_TOP = 22.0                  # 4.75 of wall over the cam slots (v2: 20.0, 2.75)
S_WIN_TOP = 19.2                   # latch-finger window top in the right wall
RIDGE_X = 45.0
RIDGE_W0, RIDGE_W1, RIDGE_H = 8.0, 14.0, 3.0
DOVE_CLR = 0.25                    # gap all round, flanks parallel to the ridge (4 Dec 2026). v2's groove added its
                                   # 0.3 to the height as well, so its flanks were shallower than the ridge's: only
                                   # ~0.03 at the ridge's top corners, which is why it dragged
DOVE_RELIEF = (0.2, 0.4)           # opening widened 0.2 per side over its first 0.4: counters first-layer squish

# latch lever
CATCH_X = (97.9, 101.4)             # catch tab on the slider's right wall
LV_TOOTH_X = (98.4, 101.6)          # tooth/finger plate
LV_HUB_X = (101.8, 105.8)           # hub plate (outboard of the catch tab)
LV_MARK_R, LV_MARK_D = 0.6, 0.6    # variant-mark dimples (radius, depth)
LV_PIV = (104.0, 8.0)              # (y, z) pivot axis along X; pin clears the catch tab
LV_BRACKET_X = (106.2, 111.0)
# Finger: a 3 x 20 steel pin pressed through both plates (printed plastic fingers snapped between layers).
FINGER_PIN = (85.8, 105.8, 98.8, 15.8, 1.5)        # x0 x1 y z r (front face at y 97.3, as the v2 printed finger)
FINGER = (FINGER_PIN[0], LV_TOOTH_X[0], FINGER_PIN[2] - FINGER_PIN[4], FINGER_PIN[2] + FINGER_PIN[4],
          FINGER_PIN[3] - FINGER_PIN[4], FINGER_PIN[3] + FINGER_PIN[4])   # bounding box: x0 x1 y0 y1 z0 z1
LV_TOP = 18.8                      # plate tops (pin hole roof 1.5)
LV_HUB_R = 4.0
TOOTH = (92.5, 95.5, 4.5, 8.0)     # y0 y1 z0 z1 (at rest, latched)
TAB_TOP = 6.0
LATCH_SPRING_Z = 15.5
LATCH_POCKET_END = 126.0           # 4.19 x 24.1 spring installs at 20 mm (web back face at y 106)
NOTCH_D = 1.5

# chassis
CH_X = (-20.0, 111.0)
CH_Y = (0.0, 129.0)
LIP_TOP = SLOT_Z0                  # module lip wall: the disk drops behind it
UPRIGHT_X = ((-20.0, -13.0), (104.0, 111.0))
UPRIGHT_TOP = 22.0
FASCIA_PIN = ((-16.5, 18.0), (107.5, 18.0))  # (x, z), pins along Y into the uprights
BASE_NOTCH = (75.0, 95.3, -1.0, 17.6)        # x0 x1 y0 y1: eject cap + its screw head run here
MOUNT_HOLES = ((-16.5, 14.0), (107.5, 14.0), (-16.5, 120.0), (108.5, 125.0))
TRAY_INSERTS = ((45.0, 62.0), (45.0, 100.0))  # M2.5 heat-set inserts from below, in the ridge
# Drive activity LED: Jaycar ZD0230, red 5 x 2 mm rectangular (lens 4.97 x 1.98, body 7.2 long with a
# 1.0 deep 5.02 x 2.8 flange at the lead end, leads 0.5 sq at 2.54). It sits in a pocket in the base's
# front edge, under the reference A1011 LED slot (case x -40.5). Its flange must stay under the slider
# (which slides on the base top), so the lens is 0.6 lower than the reference slot.
LED_CX = -40.535 + CASE_DX           # reference slot centre x
LED_CZ = 1.45                        # flange top 2.85: 0.15 under the slider's underside
LED_W, LED_T, LED_BODY = 4.97, 1.98, 6.2
LED_FW, LED_FT, LED_FL = 5.02, 2.8, 1.0
LED_FACE_Y = CASE_FRONT_Y + 0.2      # lens 0.2 behind the case front face
LED_CLR = 0.15
# RC522 MINI (MH-ET LIVE, 37.5 x 25.0) under the base, antenna side up against the base underside,
# header end to the rear (towards the ESP32). Board frame: u along the 37.5 side from the end away from
# the header, v across. Its antenna coil is centred ~18.3 from that end; the coil centre sits under the
# tag (disk (26.5, 74.5) = module (26.5, 77.5) when loaded).
RC_L, RC_W = 37.5, 25.0
RC_COIL_U = 18.3
TAG_XY = (26.5, 77.5)
RC_X0 = TAG_XY[0] - RC_W / 2         # board edge x (v = 0)
RC_Y0 = TAG_XY[1] - RC_COIL_U        # board end away from the header (u = 0)
RC_YH = RC_Y0 + RC_L                 # header end
RC_PEGS = ((2.25, 2.0), (2.25, 23.0), (8.8, 5.8), (8.8, 19.2))   # (u, v): 2 corner + 2 inner M2 holes
RC_PAD_B = (29.1, 12.5)              # flat pad under the inner hole near the header (no peg: v 12.1 or 12.9)
RC_HDR_U = 36.1                      # header pin row (8 pins at 2.54, v ~2.1 ... 22.9)
RC_LEADS = 22.0                      # right-angle header + Dupont jumpers beyond the header end (>= 20)
RC_LEAD_DEPTH = 2.9                  # header body / Dupont housings below the component side
RC_TAIL_H = 2.0                      # header solder tails above the antenna side (relief in the base)
SPRING_TAB_PIN = (-16.5, 103.0)               # slider-local (x, y)
ANCHOR_ROWS = ((-17.8, (37, 41, 45, 49, 53, 57)), (-14.2, (39, 43, 47, 51, 55)))   # 0.82 between the rows' holes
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
    # bosses round the cam-pin holes: 4.0 of wall over each hole (was 1.7)
    for y in CAM_PIN_Y:
        for x0, x1 in ((HX0 - 0.05, HXI0), (HXI1, HX1 + 0.05)):   # 0.05 proud: no shared faces (0.45 to the slider)
            parts.append(box(x0, x1, y - 4.0, y + 4.0, CAM_PIN_ZL + 2.0, CAM_PIN_ZL + 1.5 + 4.0))
    # rear wall
    parts.append(box(HX0 + 0.3, HX1 - 0.3, H_RW0, H_RW1, 0, H_RW_TOP))   # closes over the guide-pin teardrops
    # tall rear-right walls that carry the separate pivot bridge (shelf)
    sx0, sx1, sy0, sy1, sz0, sz1 = SHELF
    parts.append(box(sx0, HX1 - 0.2, H_RW0 + 0.2, H_RW1 - 0.2, 0.3, sz0))   # rear wall, tall part
    parts.append(box(HXI1 - 0.3, HX1 - 0.2, NOTCH_Y[1] + 0.5, H_RW0 + 0.3, 0.3, sz0))  # right wall, tall part
    # spring-leg posts; two of them run on up as locating pegs for the bridge
    for a in POST_ANGLES:
        px = PIV[0] + POST_R * math.cos(math.radians(a))
        py = PIV[1] + POST_R * math.sin(math.radians(a))
        top = sz1 - 0.2 if a in PEG_POSTS else sz0 + BRIDGE_CAPTURE
        parts.append(cyl_z(px, py, POST_RAD, H_FLOOR, top))
        # root fillet (Ø3.6 -> Ø2.4 over 1.2) on the middle posts: the end posts are the arm's rest stop (79)
        # and clear the arm bar by 0.03 at trip (154), so they stay plain (both are fused into the post arc)
        if a in POST_ANGLES[1:-1]:
            parts.append(M.batch_hull([cyl_z(px, py, 1.8, H_FLOOR - 0.01, H_FLOOR + 0.01), cyl_z(px, py, POST_RAD, H_FLOOR + 1.2, H_FLOOR + 1.21)]))
    # washer the arm hub sits on
    parts.append(cyl_z(PIV[0], PIV[1], 3.0, H_FLOOR, ARM_Z[0]))
    # overtravel stop (left, clear of arm and latch finger)
    parts.append(box(4.0, 18.0, OVERTRAVEL_Y, OVERTRAVEL_Y + 3.5, H_FLOOR, 5.0))
    parts.append(prism_yz([(OVERTRAVEL_Y + 3.4, H_FLOOR - 0.3), (OVERTRAVEL_Y + 7.0, H_FLOOR - 0.3),
                           (OVERTRAVEL_Y + 3.4, 5.0)], 4.0, 18.0))   # gusset behind (the disk hits this stop)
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
            cuts.append(hole_x(y, CAM_PIN_ZL, D_PRESS_H_SHORT / 2, x0, x1))   # teardrop, as on the coupon
    # guide pin holes (press) through the rear wall, along Y
    for x in GUIDE_PIN_X:
        cuts.append(hole_y(x, GUIDE_PIN_ZL, D_PRESS_H_SHORT / 2, H_RW0 - 0.1, H_RW1 + 0.1))
    # arm pivot pin: press in the floor
    cuts.append(cyl_z(PIV[0], PIV[1], D_PRESS_V / 2, -1, H_FLOOR + 0.5))
    return h - union(cuts)


def pivot_bridge():
    """separate shelf that holds the top of the arm pin (holder-local coords)"""
    sx0, sx1, sy0, sy1, sz0, sz1 = SHELF
    bx0, bx1, by0, by1 = BRIDGE_XY
    b = box(bx0, bx1, by0, by1, sz0, sz1)
    # corner lip, 0.1 clear of the tall walls' inner faces (right wall from x 90.1, rear wall from y 113.7),
    # stopping 0.75 short of the rearmost spring post
    lz = sz0 - BRIDGE_LIP
    b = b + box(HXI1 - 1.8, HXI1 - 0.4, NOTCH_Y[1] + 0.5, H_RW0 + 0.1, lz, sz0 + 0.01)
    b = b + box(83.4, HXI1 - 0.4, H_RW0 - 1.3, H_RW0 + 0.1, lz, sz0 + 0.01)
    cuts = [cyl_z(PIV[0], PIV[1], D_PRESS_V / 2, sz0 - 1, sz1 + 1)]
    for a in POST_ANGLES:                     # groove for the post tops: 0.2 clear, blind (roof 1.5)
        px = PIV[0] + POST_R * math.cos(math.radians(a))
        py = PIV[1] + POST_R * math.sin(math.radians(a))
        cuts.append(cyl_z(px, py, POST_RAD + 0.2, sz0 - 1, sz0 + BRIDGE_CAPTURE + 0.2))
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
    lx, ly = LEGPOST_R * ux, LEGPOST_R * uy
    parts.append(cyl_z(lx, ly, LEGPOST_RAD, z1, BOSS_TOP))
    # buttress: the leg pushes the post CCW (returning the arm to rest), so a wedge on the CCW side,
    # inside the bar's width, takes the bending; 2.3 deep at the root, tapering to the post at z 11
    tx, ty = -uy, ux                     # CCW tangent
    bw = 0.8                             # half-thickness (radial)
    root = [(lx - ux * bw, ly - uy * bw), (lx + ux * bw, ly + uy * bw),
            (lx + ux * bw + tx * 2.3, ly + uy * bw + ty * 2.3), (lx - ux * bw + tx * 2.3, ly - uy * bw + ty * 2.3)]
    zb = 11.0
    wedge = m3.Manifold.batch_hull([prism_xy(root, z1 - 0.01, z1 + 0.2),
                                    cyl_z(lx, ly, 0.6, zb - 0.2, zb)])
    parts.append(wedge)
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
    # groove for the bottom of the arm pin (it stands 2.0 below the holder floor), open at the floor's rear end,
    # long enough for the whole stroke
    parts_cut_arm = box(PIV[0] - 2.2, PIV[0] + 2.2, PIV[1] - 1.5 - 0.5 - (STROKE + 0.8), SF_Y1 + 0.1,
                        S_FLOOR_Z[1] - ARM_PIN_GROOVE, S_FLOOR_Z[1] + 0.1)
    # the right wall over the finger window was a 0.8 mm bridge: 2.0 mm now
    parts.append(box(SW_R[0], SW_R[1], 86.0, 108.0, z0, S_WIN_TOP + 2.0))
    # left spring anchor tab
    parts.append(box(-19.0, SW_L[0] + 0.01, 98.0, 108.0, z0, SPRING_HOOK_Z))
    # right latch catch tab
    parts.append(box(SW_R[1] - 0.01, CATCH_X[1], 80.0, 96.5, z0, TAB_TOP))
    s = union(parts)

    cuts = []
    # floor windows
    cuts.append(box(0.0, 36.0, 14.0, 96.0, z0 - 1, 9))
    cuts.append(box(54.0, 90.0, 14.0, 96.0, z0 - 1, 9))
    # dovetail groove (wide inside, narrow at the opening)
    k = (RIDGE_W1 - RIDGE_W0) / 2 / RIDGE_H      # flank run per mm of height
    w0 = RIDGE_W0 + 2 * DOVE_CLR
    hgt = RIDGE_H + DOVE_CLR
    w1 = w0 + 2 * k * hgt                         # same slope as the ridge: parallel flanks
    groove = [(RIDGE_X - w0 / 2, z0 - 0.5), (RIDGE_X + w0 / 2, z0 - 0.5),
              (RIDGE_X + w0 / 2, z0), (RIDGE_X + w1 / 2, z0 + hgt),
              (RIDGE_X - w1 / 2, z0 + hgt), (RIDGE_X - w0 / 2, z0)]
    cuts.append(prism_xz(groove, SF_Y0 - 1, SF_Y1 + 1))
    rw, rh = DOVE_RELIEF
    cuts.append(box(RIDGE_X - w0 / 2 - rw, RIDGE_X + w0 / 2 + rw, SF_Y0 - 1, SF_Y1 + 1, z0 - 0.5, z0 + rh))
    # cam slots through both walls
    prof = cam_slot_profile()
    for x0, x1 in (SW_L, SW_R):
        cuts.append(prism_yz(prof, x0 - 0.1, x1 + 0.1))
    # latch finger window in the right wall
    cuts.append(box(SW_R[0] - 0.1, SW_R[1] + 0.1, 89.0, 105.0, 12.6, S_WIN_TOP))
    # spring pin hole in the left tab (through; pin bottom runs in a groove in the base)
    cuts.append(cyl_z(SPRING_TAB_PIN[0], SPRING_TAB_PIN[1], D_PRESS_V / 2, z0 - 1, SPRING_HOOK_Z + 1))
    # latch notch in the right tab
    ny0, ny1 = TOOTH[0] - STROKE, TOOTH[1] - STROKE
    cuts.append(box(SW_R[1] - 0.1, CATCH_X[1] + 0.1, ny0 - 1.5, ny1 + 0.3, TAB_TOP - NOTCH_D, TAB_TOP + 1))
    # socket for the eject-cap tongue (open below and at the front) + M2.5 pilot for the screw from below
    cuts.append(box(CAP_TONGUE[0] - 0.15, CAP_TONGUE[1] + 0.15, SF_Y0 - 0.5, CAP_TONGUE[3] + 0.2, z0 - 1, CAP_TONGUE[5] + 0.2))
    cuts.append(parts_cut_arm)
    cuts.append(cyl_z(CAP_SCREW[0], CAP_SCREW[1], 1.1, z0 - 1, S_FLOOR_Z[1] - 0.6))
    return s - union(cuts)


# ================================================================= eject cap (slider-local, loaded position)
CAP_TONGUE = (80.0, 90.0, 0.0, 11.0, 3.1, 5.5)       # x0 x1 y0 y1 z0 z1 (slides into the slider floor)
CAP_SCREW = (85.0, 7.0)                              # M2.5 x 5 from below, head runs in the base notch
CAP_FRONT_Y = CASE_FRONT_Y - BTN_PROUD_EJECTED - STROKE   # front face when loaded (most proud)


CAP_POCKET_D = 5.0                 # tongue length glued into the button
CAP_GLUE = 0.15                    # per side round the tongue in the pocket (0.3 total), 0.2 at the bottom


def _cap_frame():
    cx, cz = (BTN[0] + BTN[1]) / 2, (BTN[2] + BTN[3]) / 2
    return cx, cz


def eject_cap_button():
    """Chinon FZ-354-shaped eject button (tapered, rounded tip), centred in the A1011 case opening.
    Its back face (y -0.3) is flat, with a blind pocket the tongue is glued into: print it back face down."""
    cx, cz = _cap_frame()
    y_tip = CAP_FRONT_Y
    y_root = y_tip + CAP_TAPER_L                  # taper starts here (2 mm in front of the case face, disk in)
    R = CAP_TIP_R
    d = CAP_TAPER_L - R                           # taper start -> tip-rounding centres
    w, h = CAP_W0 - 2 * CAP_TAPER * d, CAP_H0 - 2 * CAP_TAPER * d
    ex, ez = w / 2 - R, h / 2 - R
    yt = y_tip + R
    tip = [cyl_z(cx + sx * ex, yt, R, cz - ez, cz + ez) for sx in (-1, 1)]
    tip += [hole_x(yt, cz + sz * ez, R, cx - ex, cx + ex, tear=False) for sz in (-1, 1)]
    tip += [M.sphere(R, 64).translate([cx + sx * ex, yt, cz + sz * ez]) for sx in (-1, 1) for sz in (-1, 1)]   # round corners
    root = box(cx - CAP_W0 / 2, cx + CAP_W0 / 2, y_root - 0.01, y_root, cz - CAP_H0 / 2, cz + CAP_H0 / 2)
    front = M.batch_hull([root] + tip)
    rear = box(cx - CAP_W0 / 2, cx + CAP_W0 / 2, y_root - 0.01, -0.3, cz - CAP_H0 / 2, cz + CAP_H0 / 2)
    tx0, tx1, ty0, ty1, tz0, tz1 = CAP_TONGUE
    g = CAP_GLUE
    pocket = box(tx0 - g, tx1 + g, -0.3 - CAP_POCKET_D - 0.2, 0.0, tz0 - g, tz1 + g)
    return (front + rear) - pocket


def eject_cap_tongue():
    """Flat bar: glued into the button's pocket, screwed into the slider's socket from below. Print it flat."""
    tx0, tx1, ty0, ty1, tz0, tz1 = CAP_TONGUE
    t = box(tx0, tx1, -0.3 - CAP_POCKET_D, ty1, tz0, tz1)
    return t - cyl_z(CAP_SCREW[0], CAP_SCREW[1], 1.45, tz0 - 1, tz1 + 1)


def eject_cap():
    """button + tongue, assembled (for the checks and pictures)"""
    return eject_cap_button() + eject_cap_tongue()


# ================================================================= latch lever (assembly coords, at rest)
def lever(tooth_angle=0.0):
    """tooth_angle > 0: rear (latch) face leans back at the top -> easier release;
    < 0: undercut -> holds harder"""
    y0, y1, tz0, tz1 = TOOTH
    py, pz = LV_PIV
    ta = math.tan(math.radians(tooth_angle))
    tooth = CS([ccw([(y0, tz0), (y1, tz0), (y1 + ta * (tz1 - tz0), tz1), (y0, tz1)])])
    # 1.2 mm fillet where the tooth's latch face meets the plate
    yr = y1 + ta * (tz1 - tz0)
    fil = CS([ccw([(y1 + ta * (tz1 - 1.2 - tz0) - 0.1, tz1 - 1.2), (yr + 1.2, tz1 + 0.01), (yr - 0.3, tz1 + 0.01)])])
    fy, fz = FINGER_PIN[2], FINGER_PIN[3]
    tp = tooth + fil + rect2(y0, 100.5, tz1 - 0.01, LV_TOP) + rect2(96.0, 102.3, tz1 - 0.01, LV_TOP)
    tplate = prism_yz(tp, LV_TOOTH_X[0], LV_HUB_X[0] + 0.01)   # runs on into the hub plate: one solid part
    hp = (circle2(py, pz, LV_HUB_R) + rect2(py - LV_HUB_R, py + 2.0, pz, LV_TOP) + rect2(96.0, py + 2.0, 9.0, LV_TOP))
    hp = (hp + tp) - circle2(py, pz, D_RUN / 2)   # hub plate also carries the tooth outline: no overhangs when printed hub-face down
    hplate = prism_yz(hp, LV_HUB_X[0], LV_HUB_X[1])
    # the finger is a 3 x 20 steel pin, pressed through both plates (vertical hole when printed hub-face down)
    finger_hole = hole_x(fy, fz, D_PRESS_V / 2, LV_TOOTH_X[0] - 1, LV_HUB_X[1] + 1, tear=False)   # vertical when printed
    lv = union([tplate, hplate]) - finger_hole
    # variant marks: 1 / 2 / 3 dimples (A hold / B neutral / C easy), Ø1.2 x 0.6 deep, in the plain part
    # of the tooth plate's inboard face (the top face when printed), clear of the tooth, pivot and finger
    n = 1 if tooth_angle < 0 else (2 if tooth_angle == 0 else 3)
    marks = [hole_x(94.5, 10.5 + 2.2 * i, LV_MARK_R, LV_TOOTH_X[0] - 1, LV_TOOTH_X[0] + LV_MARK_D, tear=False) for i in range(n)]
    return lv - union(marks)


def _rot_pt(y, z, theta_deg):
    t = math.radians(-theta_deg)
    py, pz = LV_PIV
    dy, dz = y - py, z - pz
    return (py + dy * math.cos(t) - dz * math.sin(t), pz + dy * math.sin(t) + dz * math.cos(t))


def finger_front(theta_deg):
    """front (disk-side) face of the finger pin at lever angle theta"""
    return _rot_pt(FINGER_PIN[2], FINGER_PIN[3], theta_deg)[0] - FINGER_PIN[4]


def lever_theta_finger(edge_y):
    """lever angle (deg) when the disk leading edge at edge_y touches the finger"""
    lo, hi = 0.0, 60.0
    for _ in range(60):
        mid = (lo + hi) / 2
        ymin = finger_front(mid)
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


def finger_pin():
    x0, x1, fy, fz, r = FINGER_PIN
    return hole_x(fy, fz, r, x0, x1, tear=False)


def lever_rotated(theta_deg, tooth_angle=0.0, pin=True):
    """positive theta = finger pushed back (+Y), tooth lifts; with its steel finger pin"""
    lv = lever(tooth_angle) + finger_pin() if pin else lever(tooth_angle)
    return rot_x(lv, -theta_deg, LV_PIV[0], LV_PIV[1])


# ================================================================= chassis
def led_pocket():
    """cuts in the base for the activity LED: body slot with a floor, flange slot and lead slot through"""
    cx, cz = LED_CX, LED_CZ
    fy0 = LED_FACE_Y + LED_BODY           # flange front face
    body = box(cx - LED_W / 2 - LED_CLR, cx + LED_W / 2 + LED_CLR, -1.0, fy0 + 0.05,
               cz - LED_T / 2 - 0.05, BASE_T + 1)
    flange = box(cx - LED_FW / 2 - 0.2, cx + LED_FW / 2 + 0.2, fy0 - 0.05, fy0 + LED_FL + 0.25, -1, BASE_T + 1)
    leads = box(cx - 1.27 - 0.6, cx + 1.27 + 0.6, fy0, fy0 + LED_FL + 4.0, -1, BASE_T + 1)
    return [body, flange, leads]


def led_dummy():
    """the ZD0230 in place (lens, body, flange, 4 mm of leads)"""
    cx, cz = LED_CX, LED_CZ
    fy0 = LED_FACE_Y + LED_BODY
    b = box(cx - LED_W / 2, cx + LED_W / 2, LED_FACE_Y, fy0, cz - LED_T / 2, cz + LED_T / 2)
    f = box(cx - LED_FW / 2, cx + LED_FW / 2, fy0, fy0 + LED_FL, cz - LED_FT / 2, cz + LED_FT / 2)
    leads = [box(cx + dx - 0.25, cx + dx + 0.25, fy0 + LED_FL, fy0 + LED_FL + 2.5, cz - 0.25, cz + 0.25) for dx in (-1.27, 1.27)]
    leads += [box(cx + dx - 0.25, cx + dx + 0.25, fy0 + LED_FL + 2.0, fy0 + LED_FL + 2.5, -6.0, cz + 0.25) for dx in (-1.27, 1.27)]
    return union([b, f] + leads)


def chassis():
    x0, x1 = CH_X
    y0, y1 = CH_Y
    parts = [box(x0, x1, y0, y1, 0, BASE_T)]
    # dovetail ridge (narrow at the base, wide at the top)
    rid = [(RIDGE_X - RIDGE_W0 / 2, BASE_T - 0.01), (RIDGE_X + RIDGE_W0 / 2, BASE_T - 0.01),
           (RIDGE_X + RIDGE_W1 / 2, BASE_T + RIDGE_H), (RIDGE_X - RIDGE_W1 / 2, BASE_T + RIDGE_H)]
    parts.append(prism_xz(rid, 4.0, SF_Y1 + STROKE + 0.8))
    b0 = BASE_T - 0.01
    g0 = BASE_T - 0.5                  # gusset feet sit well into the base (no near-coincident slivers)
    # slider rear stop (limits the eject stroke to 7.8), with a gusset behind it
    sy = SF_Y1 + STROKE + 0.8
    parts.append(box(RIDGE_X - 8, RIDGE_X + 8, sy, sy + 4.0, b0, 8.0))
    parts.append(prism_yz([(sy + 3.9, g0), (sy + 6.5, g0), (sy + 3.9, 7.0)], RIDGE_X - 8, RIDGE_X + 8))
    # spring anchor boss (2 mm wider inboard than v2)
    parts.append(box(-20.0, -11.0, 35.0, 59.0, b0, ANCHOR_TOP))
    # holder rear guide posts: 10 wide (cheeks 3.35 beside the slot), gussets on both sides and behind.
    # A z-layered post fails at its root, so the gussets spread the root over 4x the area.
    py0, py1 = H_RW1 + 1.0, H_RW1 + 7.5
    for gx in GUIDE_PIN_X:
        parts.append(box(gx - 5, gx + 5, py0, py1, b0, 22.0))
        for sx in (-1, 1):
            parts.append(prism_xz([(gx + sx * 4.9, g0), (gx + sx * 10.0, g0), (gx + sx * 4.9, 14.0)], py0, py1))
        parts.append(prism_yz([(py1 - 0.1, g0), (CH_Y[1] - 0.5, g0), (py1 - 0.1, 15.0)], gx - 5, gx + 5))
    # portal: a tie wall low down and a beam across the tops join the two posts into one frame
    gx0, gx1 = GUIDE_PIN_X
    parts.append(box(gx0 + 4.9, gx1 - 4.9, py0 + 0.4, py1 - 0.4, b0, 9.0))
    parts.append(box(gx0 + 4.9, gx1 - 4.9, py0 + 0.4, py1 - 0.4, 18.8, 22.0))
    # latch pivot bracket, with a gusset in front
    bx0, bx1 = LV_BRACKET_X
    parts.append(box(bx0, bx1, LV_PIV[0] - 4.0, LV_PIV[0] + 4.0, b0, 13.0))
    parts.append(prism_yz([(LV_PIV[0] - 3.9, g0), (LV_PIV[0] - 9.0, g0), (LV_PIV[0] - 3.9, 11.0)], bx0, bx1))
    # rib along the outboard edge from the bracket to the spring post: one braced wall instead of two
    # free-standing posts (stops 3.25 short of the rear mounting screw's head)
    rib_y1 = MOUNT_HOLES[3][1] - 3.5
    parts.append(box(bx0, bx1, LV_PIV[0], rib_y1, b0, 9.0))
    # latch spring post: the pocket (Ø5.2) is wider than the v2 post (4), so the spring pushed on a 2.5 mm
    # end plate. Now 2.0 more inboard, 2.9 more outboard (up to the rib), 1.5 taller, gusset in front.
    sp_x0 = LV_HUB_X[0] - 2.0
    parts.append(box(sp_x0, LV_HUB_X[1], 115.0, 128.5, b0, 21.5))
    parts.append(box(LV_HUB_X[1] - 0.01, bx0 + 2.5, 115.0, rib_y1, b0, 21.5))
    parts.append(prism_yz([(115.1, g0), (110.0, g0), (115.1, 9.0)], sp_x0, bx1))
    c = union(parts)

    cuts = []
    # eject-cap way: notch in the base
    nx0, nx1, ny0, ny1 = BASE_NOTCH
    cuts.append(box(nx0, nx1, ny0, ny1, -1, BASE_T + 0.01))
    # front-frame pins (pressed up from below through the base into the uprights)
    for fx, fy in FRAME_PINS:
        cuts.append(cyl_z(fx, fy, D_PRESS_V / 2, -1, BASE_T + 0.01))
    # module mounting holes (M2.5 clearance) for the case bosses / bench feet
    for mx, my in MOUNT_HOLES:
        cuts.append(cyl_z(mx, my, 1.45, -1, BASE_T + 1))
    # RC522 tray inserts (from below, into the dovetail ridge)
    for tx, ty in TRAY_INSERTS:
        cuts.append(cyl_z(tx, ty, 1.7, -1, 5.0))
    # spring anchor holes (blind, press)
    for ax, ys in ANCHOR_ROWS:
        for ay in ys:
            cuts.append(cyl_z(ax, ay, D_PRESS_V / 2, 0.6, ANCHOR_TOP + 1))
    # groove under the slider spring pin path
    cuts.append(box(SPRING_TAB_PIN[0] - 2.2, SPRING_TAB_PIN[0] + 2.2, 98.0, 116.0, BASE_T - 1.0, BASE_T + 1))
    # holder guide slots (vertical, through in Y)
    zl = HZ_LO + GUIDE_PIN_ZL
    zh = HZ_HI + GUIDE_PIN_ZL
    for gx in GUIDE_PIN_X:
        slot = slot2([(gx, zl), (gx, zh)], SLOT_W / 2)
        cuts.append(prism_xz(slot, H_RW1 + 0.9, H_RW1 + 9.5))   # runs on into the rear gusset (pin ends)
    # latch pivot pin (along X, press in the bracket)
    cuts.append(hole_x(LV_PIV[0], LV_PIV[1], D_PRESS_H / 2, LV_BRACKET_X[0] - 0.1, LV_BRACKET_X[1] + 0.1))
    # RC522 header solder tails: relief groove in the base underside
    cuts.append(box(RC_X0 + 1.0, RC_X0 + RC_W - 1.0, RC_Y0 + RC_HDR_U - 1.5, RC_Y0 + RC_HDR_U + 1.5, -1, RC_TAIL_H + 0.2))
    # activity LED pocket: body on a floor, flange and leads through (dropped in before the slider)
    cuts.extend(led_pocket())
    # latch spring pocket (along Y)
    cuts.append(hole_y((LV_HUB_X[0] + LV_HUB_X[1]) / 2, LATCH_SPRING_Z, 2.6, 114.9, LATCH_POCKET_END))
    return c - union(cuts)


def latch_spacer():
    """3 mm disc for the bottom of the latch-spring pocket (use with the 4.57 x 19 spring)"""
    return cyl_z(0, 0, 2.3, 0, 3.0)


def hook_sleeve():
    """lifts the front spring hook from the anchor boss to the slider-tab height"""
    h = SPRING_HOOK_Z - ANCHOR_TOP
    return cyl_z(0, 0, 2.75, 0, h) - cyl_z(0, 0, D_RUN / 2, -1, h + 1)


# ================================================================= front frame (lip + uprights), pinned on after the slider
FRAME_PINS = ((-16.5, 4.0), (107.5, 4.0))


def front_frame():
    """lip wall (the lowered disk's trailing edge rests on its back face) + uprights; part of the module"""
    x0, x1 = CH_X
    parts = [box(x0, x1, 0.0, 3.0, BASE_T, LIP_TOP)]
    for ux0, ux1 in UPRIGHT_X:
        parts.append(box(ux0, ux1, 0.0, 8.0, BASE_T, UPRIGHT_TOP))
        # gusset behind each upright (ends 0.5 clear of the front mounting screw heads)
        parts.append(prism_yz([(7.9, BASE_T), (11.0, BASE_T), (7.9, 15.0)], ux0, ux1))
    f = union(parts)
    cuts = [box(BTN[0] - 0.3, BTN[1] + 0.3, -1, 3.1, BASE_T - 1, BTN[3] + 0.3)]   # eject-cap window
    for fx, fz in FASCIA_PIN:
        cuts.append(hole_y(fx, fz, D_PRESS_V / 2, -0.1, 8.1, tear=False))   # vertical when printed face down
    for fx, fy in FRAME_PINS:
        # horizontal when printed face down (+y is up on the bed): teardrop pointing +y
        cuts.append(prism_xy(teardrop2(fx, fy, D_PRESS_H / 2).to_polygons()[0].tolist(), BASE_T - 1, BASE_T + 9.0))
    return f - union(cuts)


# ================================================================= bench fascia (disposable stand-in for the case front)
def fascia():
    """2.7 mm plate with the A1011 slot and button openings, pinned to the module uprights"""
    x0, x1 = CH_X
    f = box(x0, x1, CASE_FRONT_Y, CASE_FRONT_Y + CASE_WALL, 0.0, UPRIGHT_TOP)
    sx0, sx1, sz0, sz1 = CASE_SLOT
    bx0, bx1, bz0, bz1 = BTN
    cuts = [box(sx0, sx1, CASE_FRONT_Y - 1, 1, sz0, sz1),
            box(bx0 - 0.3, bx1 + 0.3, CASE_FRONT_Y - 1, 1, bz0 - 0.3, bz1 + 0.3)]
    for fx, fz in FASCIA_PIN:
        cuts.append(hole_y(fx, fz, D_PRESS_V / 2, CASE_FRONT_Y - 1, 1, tear=False))   # vertical when printed face down
    cuts.append(box(LED_CX - LED_W / 2 - 0.1, LED_CX + LED_W / 2 + 0.1, CASE_FRONT_Y - 1, 1,
                    LED_CZ - LED_T / 2 - 0.1, LED_CZ + LED_T / 2 + 0.1))   # activity LED window
    return f - union(cuts)


# ================================================================= RC522 tray (under the base)
RC_BOARD_T, RC_PARTS_H = 1.6, 1.8     # PCB (a thinner board just sits on the pads), SMD parts below it
TRAY_TOP = -(RC_BOARD_T + RC_PARTS_H) - 0.2
TRAY_T = 1.6


def rc_xy(u, v):
    return RC_X0 + v, RC_Y0 + u


def rc522_tray():
    """holds the RC522 MINI antenna side up against the base underside; screws into the ridge inserts.
    Pads under the two corner and two inner M2 holes at the far end (pegs locate the board) and one under
    the inner hole near the header. The plate stops short of the header, so the right-angle header and
    its jumper leads run out to the rear over nothing."""
    x0, y0 = RC_X0 - 2.5, RC_Y0 - 2.5
    y1 = RC_Y0 + 33.5                                   # header body starts at u ~34.6
    parts = [box(x0, 48.5, y0, y1, TRAY_TOP - TRAY_T, TRAY_TOP)]
    tx, ty = TRAY_INSERTS[1]
    parts.append(box(tx - 3.5, 48.5, y1 - 1, ty + 3.0, TRAY_TOP - TRAY_T, TRAY_TOP))   # arm to the rear insert
    for u, v in RC_PEGS:
        x, y = rc_xy(u, v)
        parts.append(cyl_z(x, y, 1.8, TRAY_TOP - 0.01, -RC_BOARD_T))
        parts.append(cyl_z(x, y, 0.85, -RC_BOARD_T - 0.01, -0.4))
    x, y = rc_xy(*RC_PAD_B)
    parts.append(cyl_z(x, y, 1.5, TRAY_TOP - 0.01, -RC_BOARD_T))
    for ix, iy in TRAY_INSERTS:
        parts.append(cyl_z(ix, iy, 3.0, TRAY_TOP - 0.01, -0.2))
    tr = union(parts)
    cuts = [box(RC_X0 + 6, RC_X0 + 19, RC_Y0 + 12, RC_Y0 + 26, TRAY_TOP - 3, TRAY_TOP + 0.01)]   # lighten
    for ix, iy in TRAY_INSERTS:
        cuts.append(cyl_z(ix, iy, 1.45, TRAY_TOP - 3, 1))
    return tr - union(cuts)


def rc522_dummy():
    """the PCB (with the peg holes)"""
    pcb = box(RC_X0, RC_X0 + RC_W, RC_Y0, RC_YH, -RC_BOARD_T, 0.0)
    holes = [cyl_z(*rc_xy(u, v), 1.1, -3, 1) for u, v in RC_PEGS]
    return pcb - union(holes)


def rc522_leads():
    """keep-out for the right-angle header, Dupont jumper housings (>= 20 mm beyond the board) and the
    header's solder tails on the antenna side"""
    vx0, vx1 = RC_X0 + 1.5, RC_X0 + RC_W - 1.5
    body = box(vx0, vx1, RC_Y0 + 34.6, RC_YH + RC_LEADS, -RC_BOARD_T - RC_LEAD_DEPTH, -RC_BOARD_T + 0.01)
    beyond = box(vx0, vx1, RC_YH, RC_YH + RC_LEADS, -RC_BOARD_T - RC_LEAD_DEPTH, -RC_BOARD_T + 0.2)
    tails = box(vx0, vx1, RC_Y0 + RC_HDR_U - 0.5, RC_Y0 + RC_HDR_U + 0.5, -0.01, RC_TAIL_H)
    return union([body, beyond, tails])


# ================================================================= bench feet (stand-ins for the case bosses)
BENCH_FOOT_H = 10.0


def bench_foot():
    f = cyl_z(0, 0, 4.5, 0, BENCH_FOOT_H) + cyl_z(0, 0, 6.5, 0, 1.5)
    return f - cyl_z(0, 0, 1.7, 3.0, BENCH_FOOT_H + 1)   # M2.5 heat-set insert, same as the case bosses


# ================================================================= fit-test coupon
# Fine coupon (1 Dec 2026), sizes chosen after the first coupon. Each group runs small -> large from the left,
# marked 1, 2, 3 dots (Ø1.2 × 0.6 deep). The horizontal holes and slots are 16 above the plate, so a pin can
# go straight in from the front.
CPN_VERT = [3.25, 3.30, 3.35]      # vertical holes in the 4 mm plate
CPN_HORIZ = [3.05, 3.10, 3.15]     # horizontal holes (teardrop, as in the parts) through the 6 mm wall
CPN_SLOT = [3.05, 3.10, 3.15]      # horizontal slots (7 long) through the wall
CPN_BOSS = [5.65, 5.70, 5.75]      # arm-boss pegs (torsion spring 6.0 ID) with a D_RUN bore


def coupon():
    W, PY, WY, WH, PT = 120.0, 34.0, 6.0, 30.0, 4.0     # width, plate depth, wall thickness, wall height, plate
    plate = box(0, W, 0, PY, 0, PT)
    wall = box(0, W, PY, PY + WY, 0, WH)
    xs_l = [14.0, 30.0, 46.0]                           # left group: vertical holes (plate), horizontal holes (wall)
    xs_r = [72.0, 90.0, 108.0]                          # right group: bosses (plate), slots (wall)
    zw = PT + 16.0                                      # wall features: 16 above the plate
    pegs = [cyl_z(x, 14.0, d / 2, PT - 0.01, PT + 8.0) for x, d in zip(xs_r, CPN_BOSS)]
    c = union([plate, wall] + pegs)
    cuts = []
    for x, d in zip(xs_l, CPN_VERT):
        cuts.append(cyl_z(x, 14.0, d / 2, -1, PT + 1))
    for x, d in zip(xs_l, CPN_HORIZ):
        cuts.append(hole_y(x, zw, d / 2, PY - 0.1, PY + WY + 0.1))
    for x, w in zip(xs_r, CPN_SLOT):
        s = slot2([(x - 3.5, zw), (x + 3.5, zw)], w / 2)
        cuts.append(prism_xz(s, PY - 0.1, PY + WY + 0.1))
    for x in xs_r:
        cuts.append(cyl_z(x, 14.0, 3.30 / 2, 1.0, PT + 9.0))    # bore as printed on 1 Dec 2026, 1 mm floor
    # size marks: 1, 2, 3 dots behind each plate feature and above each wall feature
    for xs in (xs_l, xs_r):
        for n, x in enumerate(xs, start=1):
            for k in range(n):
                dx = (k - (n - 1) / 2) * 2.4
                cuts.append(cyl_z(x + dx, 25.0, 0.6, PT - 0.6, PT + 1))
                cuts.append(hole_y(x + dx, zw + 6.0, 0.6, PY - 1, PY + 0.6, tear=False))
    # orientation chamfer at the front-left corner
    cuts.append(prism_xy([(-1, -1), (5, -1), (-1, 5)], -1, WH + 1))
    return c - union(cuts)

# Holder hole coupon (5 Dec 2026): the holder's two horizontal press holes, as printed (floor down, teardrops up).
# Wall A = a cam-pin wall (3 thick, holes 4.0 up, 9.5 tall), wall B = the rear wall (4 thick, holes 5.0 up, 9.0 tall),
# on the holder's 2 mm floor. Five sizes in each, small -> large from the chamfered corner, marked 1-5 dots on top.
CPN_H_SIZES = [3.03, 3.04, 3.05, 3.06, 3.07]


def coupon_holder():
    pitch, x0 = 6.5, 5.0
    L = x0 * 2 + pitch * (len(CPN_H_SIZES) - 1)
    ya0, ya1 = 0.0, 3.0                        # wall A (cam wall)
    yb0, yb1 = 16.0, 20.0                      # wall B (rear wall): 13 apart, room for a 12 mm pin either side
    c = union([box(0, L, ya0, yb1, 0, H_FLOOR),
               box(0, L, ya0, ya1, 0, CAM_PIN_ZL + 1.5 + 4.0),
               box(0, L, yb0, yb1, 0, H_RW_TOP)])
    cuts = []
    for i, d in enumerate(CPN_H_SIZES):
        x = x0 + i * pitch
        cuts.append(hole_y(x, CAM_PIN_ZL, d / 2, ya0 - 0.1, ya1 + 0.1))
        cuts.append(hole_y(x, GUIDE_PIN_ZL, d / 2, yb0 - 0.1, yb1 + 0.1))
        for k in range(i + 1):                 # dots on both wall tops
            dx = (k - i / 2) * 1.1
            for yc, top in (((ya0 + ya1) / 2, CAM_PIN_ZL + 5.5), ((yb0 + yb1) / 2, H_RW_TOP)):
                cuts.append(cyl_z(x + dx, yc, 0.4, top - 0.4, top + 1))
    cuts.append(prism_xy([(-1, -1), (3, -1), (-1, 3)], -1, 20))   # orientation chamfer: smallest hole this end
    return c - union(cuts)
