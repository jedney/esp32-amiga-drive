"""Axis clearances from module parts to the A1011 outer skin (case coords). Needs >= wall + 0.5."""
import numpy as np, trimesh
from module import *
import os
REF_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'A1011_reference_1to1.stl')
REF = trimesh.load(REF_PATH)


def to_case(man):
    return man.translate([-CASE_DX, CASE_DY, CASE_DZ])


def ray_first(origins, direction):
    d = np.tile(direction, (len(origins), 1))
    loc, idx, _ = REF.ray.intersects_location(origins, d, multiple_hits=False)
    out = np.full(len(origins), np.nan)
    out[idx] = loc[:, 2] if direction[2] != 0 else loc[:, 1]
    return out


def clearances(man, n=4000):
    tm = to_trimesh(to_case(man))
    p = np.vstack([tm.vertices, tm.sample(n)])
    side = 70.065 - np.abs(p[:, 0])
    top_z = ray_first(np.c_[p[:, 0], p[:, 1], np.full(len(p), 80.0)], np.array([0, 0, -1.0]))
    bot_z = ray_first(np.c_[p[:, 0], p[:, 1], np.full(len(p), -5.0)], np.array([0, 0, 1.0]))
    top = top_z - p[:, 2]
    bot = p[:, 2] - bot_z
    front = p[:, 1] - (-103.2)
    rear = 107.688 - p[:, 1]
    return {k: np.nanmin(v) for k, v in dict(side=side, top=top, bottom=bot, front=front, rear=rear).items()}


def hz(s):
    if s <= RAMP_S0: return HZ_LO
    if s >= RAMP_S1: return HZ_HI
    return HZ_LO + (s - RAMP_S0) / (RAMP_S1 - RAMP_S0) * (HZ_HI - HZ_LO)


if __name__ == '__main__':
    rows = [('chassis', chassis()), ('rc522 tray', rc522_tray()), ('rc522 board', rc522_dummy()), ('rc522 leads', rc522_leads()),
            ('lever', lever_rotated(lever_theta_finger(OVERTRAVEL_Y)))]
    for s in (0.0, STROKE + 0.8):
        rows += [(f'slider s={s}', slider().translate([0, s, 0])),
                 (f'holder+bridge s={s}', (holder() + pivot_bridge()).translate([0, 0, hz(s)])),
                 (f'arm pin top s={s}', cyl_z(PIV[0], PIV[1], 1.5, ARM_PIN_Z0, ARM_PIN_Z0 + ARM_PIN_L).translate([0, 0, hz(s)]))]
    print(f"{'part':22s} {'side':>6s} {'top':>6s} {'bottom':>7s} {'front':>6s} {'rear':>6s}")
    for name, m in rows:
        c = clearances(m)
        print(f"{name:22s} {c['side']:6.1f} {c['top']:6.1f} {c['bottom']:7.1f} {c['front']:6.1f} {c['rear']:6.1f}")
