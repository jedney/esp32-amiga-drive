"""Assembly interference checks in the key mechanism states."""
import math, itertools
from module import *
from module import _rot_pt

PIN_R = 1.5


def pins_static():
    """chassis-fixed pins"""
    p = []
    for fx, fz in FASCIA_PIN:
        p.append(('fascia_pin', hole_y(fx, fz, PIN_R, CASE_FRONT_Y, CASE_FRONT_Y + 12.0, tear=False)))
    p.append(('lever_pin', hole_x(LV_PIV[0], LV_PIV[1], PIN_R, LV_PIN_X[0], LV_PIN_X[1], tear=False)))
    p.append(('tray', rc522_tray()))
    for fx, fy in FRAME_PINS:
        p.append(('frame_pin', cyl_z(fx, fy, PIN_R, 0.0, 12.0)))
    p.append(('rc522', rc522_dummy()))
    p.append(('rc522_leads', rc522_leads()))
    p.append(('led', led_dummy()))
    ax, ys = ANCHOR_ROWS[0]
    p.append(('anchor_pin', cyl_z(ax, ys[1], PIN_R, 0.6, 12.6)))
    p.append(('sleeve', hook_sleeve().translate([ax, ys[1], ANCHOR_TOP])))
    # spring body (OD 6.35) between the anchors, loaded position
    p.append(('spring', hole_y(SPRING_TAB_PIN[0], SPRING_HOOK_Z + 0.4, 3.18, ys[1] + 3, SPRING_TAB_PIN[1] - 3, tear=False)))
    return p


def pins_holder(hz):
    p = []
    for y in CAM_PIN_Y:
        p.append(('cam_pin', hole_x(y, CAM_PIN_ZL, PIN_R, -12.4, -0.4, tear=False).translate([0, 0, hz])))
        p.append(('cam_pin', hole_x(y, CAM_PIN_ZL, PIN_R, 90.4, 102.4, tear=False).translate([0, 0, hz])))
    for x in GUIDE_PIN_X:
        p.append(('guide_pin', hole_y(x, GUIDE_PIN_ZL, PIN_R, 113.5, 125.5, tear=False).translate([0, 0, hz])))
    p.append(('arm_pin', cyl_z(PIV[0], PIV[1], PIN_R, ARM_PIN_Z0, ARM_PIN_Z0 + ARM_PIN_L).translate([0, 0, hz])))
    return p


def disk(edge_y, hz, shrink=0.05):
    z0 = hz + H_FLOOR
    return box(0 + shrink, DISK_W - shrink, edge_y - DISK_L + shrink, edge_y - shrink, z0 + shrink, z0 + DISK_T - shrink)


def lever_theta_for_finger(d):
    return math.degrees(d / 5.0)


def state(name, s, hz, edge, phi, theta):
    parts = [('chassis', chassis()), ('fascia', fascia()), ('frame', front_frame()),
             ('slider', slider().translate([0, s, 0])),
             ('cap', eject_cap().translate([0, s, 0])),
             ('cap_screw', cyl_z(CAP_SCREW[0], CAP_SCREW[1] + s, 2.25, 1.4, 3.1) + cyl_z(CAP_SCREW[0], CAP_SCREW[1] + s, 1.25, 3.1, 7.8)),
             ('holder', holder().translate([0, 0, hz])),
             ('bridge', pivot_bridge().translate([0, 0, hz])),
             ('arm', arm_in_holder(phi).translate([0, 0, hz])),
             ('lever', lever_rotated(theta))]
    if edge is not None:
        parts.append(('disk', disk(edge, hz)))
    parts += pins_static() + pins_holder(hz)
    # slider spring pin moves with the slider
    parts.append(('slider_pin', cyl_z(SPRING_TAB_PIN[0], SPRING_TAB_PIN[1] + s, PIN_R, 2.2, 15.0)))
    expected = {('arm', 'arm_pin'), ('holder', 'arm_pin'), ('holder', 'cam_pin'), ('holder', 'guide_pin'),
                ('chassis', 'fascia_pin'), ('fascia', 'fascia_pin'), ('rc522', 'rc522_leads'), ('cap', 'cap_screw'), ('cap_screw', 'slider'), ('chassis', 'fascia'), ('chassis', 'frame'), ('fascia', 'frame'), ('fascia_pin', 'frame'), ('frame', 'frame_pin'), ('chassis', 'frame_pin'), ('chassis', 'lever_pin'), ('lever', 'lever_pin'),
                ('chassis', 'anchor_pin'), ('anchor_pin', 'sleeve'), ('anchor_pin', 'spring'), ('slider_pin', 'spring'), ('sleeve', 'spring'), ('slider', 'spring'), ('arm_pin', 'bridge'), ('bridge', 'holder'), ('slider', 'slider_pin'), ('bezel', 'chassis')}
    bad = []
    for (na, a), (nb, b) in itertools.combinations(parts, 2):
        key = tuple(sorted((na, nb)))
        if key in expected or (na == nb):
            continue
        v = (a ^ b).volume()
        if v > 0.02:
            bad.append((na, nb, round(v, 3)))
    print(f"{name:28s}", 'OK' if not bad else bad)
    return bad


if __name__ == '__main__':
    import sys
    lift_ride = lever_theta_ride()
    print('lever ride', round(lift_ride, 2), 'trip', round(lever_theta_finger(TRIP_CHECK_EDGE - 0.3), 2), 'over', round(lever_theta_finger(OVERTRAVEL_Y), 2))
    lo, hi = 97.0, 99.5
    for _ in range(50):
        mid = (lo + hi) / 2
        if tooth_bottom(lever_theta_finger(mid)) < TAB_TOP:
            lo = mid
        else:
            hi = mid
    print('latch releases at disk edge', round(hi, 2), '; arm phi there', round(arm_phi_for_edge(hi), 1))
    print('tooth bottom at trip', round(tooth_bottom(lever_theta_finger(TRIP_CHECK_EDGE)), 2), '(tab top', TAB_TOP, ')')
    state('ejected, latched, empty', STROKE, HZ_HI, None, PHI_REST, 0.0)
    state('ejected, disk at arm', STROKE, HZ_HI, 77.0, PHI_REST, 0.0)
    state('insert, disk at 90', STROKE, HZ_HI, 90.0, arm_phi_for_edge(90.0), 0.0)
    state(f'insert, trip (edge {TRIP_CHECK_EDGE})', STROKE, HZ_HI, TRIP_CHECK_EDGE, PHI_TRIP, lever_theta_finger(TRIP_CHECK_EDGE))
    state(f'overtravel (edge {OVERTRAVEL_Y})', STROKE, HZ_HI, OVERTRAVEL_Y, PHI_OVER, lever_theta_finger(OVERTRAVEL_Y))
    state(f'loaded (edge {DISK_REST_EDGE:.1f})', 0.0, HZ_LO, DISK_REST_EDGE, arm_phi_for_edge(DISK_REST_EDGE), lift_ride)
    def hz_at(s):
        if s <= RAMP_S0: return HZ_LO
        if s >= RAMP_S1: return HZ_HI
        return HZ_LO + (s - RAMP_S0) / (RAMP_S1 - RAMP_S0) * (HZ_HI - HZ_LO)
    for s in (6.0, 4.0, 2.5):
        state(f'drop in progress s={s}', s, hz_at(s), OVERTRAVEL_Y - 0.9, arm_phi_for_edge(OVERTRAVEL_Y - 0.9), max(lever_theta_finger(OVERTRAVEL_Y - 0.9), lift_ride))
    for s in (3.0, 5.0, 6.5):
        state(f'eject lift s={s}', s, hz_at(s), DISK_REST_EDGE, arm_phi_for_edge(DISK_REST_EDGE), lift_ride)
    fy = finger_front(lift_ride)
    print('finger front face while tooth rides:', round(fy, 2), f'(disk edge when loaded {DISK_REST_EDGE:.1f})')
    state('eject end, s=7.8 overtravel', 7.8, HZ_HI, DISK_REST_EDGE, arm_phi_for_edge(DISK_REST_EDGE), 0.0)
