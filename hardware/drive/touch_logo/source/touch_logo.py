"""Capacitive touch on the A1011 logo: the case-wall geometry behind the logo, and a bench coupon.

Case coordinates (A1011_reference_1to1.stl: origin case centre, -Y front, Z = desk).
The module sits behind the wall: module y 0 = case y -100.3 (see ../drive_module_v2).
"""
import os, sys
import numpy as np
import trimesh
import manifold3d as m3

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.environ.get('MODULE_SRC', os.path.join(HERE, '..', '..', 'drive_module_v2', 'source')))
from cadlib import box, union, export

REF_PATH = os.environ.get('REF_PATH', os.path.join(HERE, '..', '..', 'A1011_reference_1to1.stl'))

# ---------------------------------------------------------------- reference front (measured)
FRONT = -103.19            # case front face
WALL = 2.7                 # case wall (as the module datum assumes)
INNER = FRONT + WALL       # -100.49: wall inner face; module front face at -100.3
SIDE_OUT = -70.07          # left side outer face
SIDE_IN = SIDE_OUT + WALL  # -67.37
LOGO = (-66.38, -52.89, 28.65, 41.10)   # recess x0 x1 z0 z1 (13.5 x 12.45)
REF_RECESS = 1.87          # reference recess depth; the artwork stands 1.10 proud of its floor

# ---------------------------------------------------------------- touch design values
RECESS = 1.40              # recess depth in the case (0.47 shallower than the reference)
POCKET = 0.30              # copper-tape pocket in the wall's inner face
POCKET_X = (SIDE_IN - 0.03, LOGO[1] + 0.3)          # open to the side-wall gap on the left
POCKET_Z = (LOGO[2] - 1.05, LOGO[3] + 1.05)         # 27.6 .. 42.15
ELECTRODE = (-66.9, LOGO[1], LOGO[2] - 0.75, LOGO[3] + 0.75)   # copper square 14.0 x 13.95
TAIL_Z = (32.4, 37.4)      # 5 mm tail: out to the left, round the corner, back along the side wall
TAPE_T = 0.09              # copper foil + conductive adhesive

SHIFT = REF_RECESS - RECESS


def load_ref():
    t = trimesh.load(REF_PATH)
    mesh = m3.Mesh(vert_properties=np.asarray(t.vertices, np.float32), tri_verts=np.asarray(t.faces, np.uint32))
    return m3.Manifold(mesh)


def logo_wall(x0, x1, z0, z1, ref=None):
    """front wall from x0..x1, z0..z1 with the (shallower) logo recess and the tape pocket"""
    ref = ref or load_ref()
    wall = box(x0, x1, FRONT, INNER, z0, z1)
    lb = (LOGO[0] - 0.25, LOGO[1] + 0.25, LOGO[2] - 0.25, LOGO[3] + 0.25)
    cut = box(lb[0], lb[1], FRONT - 1, INNER + 1, lb[2], lb[3])
    src = ref ^ box(lb[0], lb[1], FRONT - 1, INNER + 1, lb[2], lb[3])
    logo = src.translate([0, -SHIFT, 0]) ^ box(lb[0], lb[1], FRONT, INNER, lb[2], lb[3])
    wall = (wall - cut) + logo
    return wall - box(POCKET_X[0], POCKET_X[1], INNER - POCKET, INNER + 1, POCKET_Z[0], POCKET_Z[1])


def tape():
    ex0, ex1, ez0, ez1 = ELECTRODE
    y0 = INNER - POCKET
    sq = box(ex0, ex1, y0, y0 + TAPE_T, ez0, ez1)
    tail_front = box(SIDE_IN, ex0 + 0.01, y0, y0 + TAPE_T, TAIL_Z[0], TAIL_Z[1])
    tail_side = box(SIDE_IN, SIDE_IN + TAPE_T, y0, -88.0, TAIL_Z[0], TAIL_Z[1])
    return union([sq, tail_front, tail_side])


def coupon(ref=None):
    """bench coupon: the case's front-left corner around the logo, printed standing up (as the case wall)"""
    z0, z1 = 24.0, 46.0
    front = logo_wall(SIDE_OUT, -48.6, z0, z1, ref)
    side = box(SIDE_OUT, SIDE_IN, FRONT, -86.0, z0, z1)
    return front + side


if __name__ == '__main__':
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, '..', 'stl')
    os.makedirs(out, exist_ok=True)
    c = coupon()
    export(c.translate([0, 0, -24.0]), os.path.join(out, 'touch_logo_coupon.stl'))
    print('coupon volume %.2f cm3' % (c.volume() / 1000))
