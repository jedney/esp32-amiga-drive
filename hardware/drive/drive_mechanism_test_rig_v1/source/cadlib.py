"""Small CSG helpers on top of manifold3d (all units mm)."""
import math
import numpy as np
import manifold3d as m3
import trimesh

SEG = 48
M = m3.Manifold
CS = m3.CrossSection


def box(x0, x1, y0, y1, z0, z1):
    return M.cube([x1 - x0, y1 - y0, z1 - z0]).translate([x0, y0, z0])


def cyl_z(cx, cy, r, z0, z1, seg=SEG):
    return M.cylinder(z1 - z0, r, r, seg).translate([cx, cy, z0])


def _xform(man, mat):
    return man.transform(np.array(mat, dtype=float))


def ccw(poly):
    a = 0.0
    for (x0, y0), (x1, y1) in zip(poly, poly[1:] + poly[:1]):
        a += x0 * y1 - x1 * y0
    return list(poly) if a > 0 else list(reversed(poly))


def prism_xy(poly, z0, z1):
    """polygon in (x,y), extruded z0..z1"""
    return CS([ccw(poly)]).extrude(z1 - z0).translate([0, 0, z0])


def prism_yz(cs_or_poly, x0, x1):
    """profile in (y,z) plane, extruded along x from x0 to x1"""
    cs = cs_or_poly if isinstance(cs_or_poly, CS) else CS([ccw(cs_or_poly)])
    e = cs.extrude(x1 - x0)
    # (u,v,w) -> (x=w+x0, y=u, z=v)
    return _xform(e, [[0, 0, 1, x0], [1, 0, 0, 0], [0, 1, 0, 0]])


def prism_xz(cs_or_poly, y0, y1):
    """profile in (x,z) plane, extruded along y from y0 to y1"""
    cs = cs_or_poly if isinstance(cs_or_poly, CS) else CS([ccw(cs_or_poly)])
    e = cs.extrude(y1 - y0)
    # (u,v,w) -> (x=u, y=w+y0, z=v)
    return _xform(e, [[1, 0, 0, 0], [0, 0, 1, y0], [0, 1, 0, 0]])


def circle2(cx, cy, r, seg=SEG):
    return CS.circle(r, seg).translate([cx, cy])


def rect2(a0, a1, b0, b1):
    return CS([ccw([(a0, b0), (a1, b0), (a1, b1), (a0, b1)])])


def teardrop2(cu, cv, r, seg=SEG):
    """circle with a 45-degree point upward (+v): prints as a horizontal hole"""
    c = circle2(cu, cv, r, seg)
    k = r / math.sqrt(2)
    tri = CS([ccw([(cu - k, cv + k), (cu + k, cv + k), (cu, cv + r * math.sqrt(2))])])
    return c + tri


def slot2(points, r, seg=SEG):
    """stadium-chain along a polyline in 2D"""
    out = None
    for (a, b) in zip(points[:-1], points[1:]):
        h = CS.batch_hull([circle2(a[0], a[1], r, seg), circle2(b[0], b[1], r, seg)])
        out = h if out is None else out + h
    return out


def hole_x(y, z, r, x0, x1, tear=True):
    cs = teardrop2(y, z, r) if tear else circle2(y, z, r)
    return prism_yz(cs, x0, x1)


def hole_y(x, z, r, y0, y1, tear=True):
    cs = teardrop2(x, z, r) if tear else circle2(x, z, r)
    return prism_xz(cs, y0, y1)


def rot_z(man, deg, cx=0.0, cy=0.0):
    return man.translate([-cx, -cy, 0]).rotate([0, 0, deg]).translate([cx, cy, 0])


def rot_x(man, deg, cy=0.0, cz=0.0):
    return man.translate([0, -cy, -cz]).rotate([deg, 0, 0]).translate([0, cy, cz])


def union(parts):
    parts = [p for p in parts if p is not None]
    return M.batch_boolean(parts, m3.OpType.Add)


def to_trimesh(man):
    mesh = man.to_mesh()
    v = np.asarray(mesh.vert_properties)[:, :3]
    f = np.asarray(mesh.tri_verts)
    return trimesh.Trimesh(vertices=v, faces=f, process=True)


def on_bed(man):
    """translate so the lowest point is at z=0, min x/y at 2 mm"""
    b = man.bounding_box()
    return man.translate([2 - b[0], 2 - b[1], -b[2]])


def export(man, path):
    tm = to_trimesh(man)
    tm.export(path)
    return tm
