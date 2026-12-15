#!/usr/bin/env python3
"""Bake a walkable, real-scale (1:1 m) CU Boulder main campus from an OpenStreetMap extract.

Input : campus/cuboulder/cuboulder_osm.json  (ODbL, (c) OpenStreetMap contributors)
Output: scenes/cuboulder.obj          (triangulated OBJ with _rgb_ material tags)
        scenes/cuboulder.scene           (spawn, warp landmarks, skyline backdrop)

World frame: origin at the Norlin Quad centroid, +X east, +Y up, +Z north, metres.

What is derived from OSM vs authored here:
- Building footprints, courtyards, paths, roads, lawns, water, trees, benches: OSM.
- Heights: OSM height / building:levels when tagged, otherwise the documented default rule
  in geometry.parse_height (e.g. university 14.8 m, dormitory 16 m, house 7.2 m).
- CU "Tuscan Vernacular" look (Lyons sandstone walls, red clay tile hip roofs, limestone
  trim) is an authored style rule applied to campus buildings, not per-building survey data.
- Old Main tower, Macky towers, Fiske/Sommers-Bausch domes, Folsom Field bowl, and the
  Monarch of the Plains bison are authored low-poly overrides placed on their OSM footprints.
- The Flatirons / foothills skyline is an approximate, hand-placed backdrop (summit positions
  and elevations rounded from public maps); it is drawn in the sky, not walkable geometry.
"""

from __future__ import annotations

import json
import math
import sys
from pathlib import Path

from geometry import (
    MeshBuilder,
    add_bench,
    add_ribbon,
    add_streetlamp,
    build_detailed_building,
    build_fountain,
    latlon_to_xz,
    parse_height,
    poly_signed_area,
    simplify_ring,
    stable_hash,
)

ROOT = Path(__file__).resolve().parent.parent
LIDAR_PATH = ROOT / "campus/cuboulder/lidar_1m.npz"  # from tools/lidar_derive.py (USGS 3DEP, public domain)
OSM_PATH = ROOT / "campus/cuboulder/cuboulder_osm.json"
OUT_OBJ = ROOT / "scenes/cuboulder.obj"
OUT_SCENE = ROOT / "scenes/cuboulder.scene"

MAX_OBJ_ITEMS = 1_500_000  # src/mesh.h OBJ_ITEMS
MAX_OBJ_BYTES = 64 * 1024 * 1024  # src/mesh.h OBJ_BYTES
CAMPUS_GROUND_ELEV_M = 1650.0  # Norlin Quad, approx. 5,410 ft; skyline heights are relative to this.
# The ~90 degree view makes distant mountains look smaller than they feel on campus, so skyline
# heights (not positions) are exaggerated to read the way the Flatirons do in person.
SKYLINE_VERTICAL_EXAGGERATION = 1.6

# CU palette
# Lyons sandstone ashlar: warm tan to pink, with the odd darker red-brown building (from campus photos).
SANDSTONE = ["stone_rgb_c9a07e", "stone_rgb_bf9272", "stone_rgb_d2ad8c", "stone_rgb_c49a7a", "stone_rgb_b8896b",
             "stone_rgb_cfa585", "stone_rgb_a8735a"]
LIMESTONE = "stone_rgb_ddd3c0"
# "clay_"/"flat_" names map to the renderer's smooth default material (no brick micro-texture).
TILE_ROOFS = ["clay_rgb_c4562f", "clay_rgb_b84e2c", "clay_rgb_cc5f36", "clay_rgb_ad4a2b"]
FLAT_ROOF = "flat_rgb_bdb8ae"  # light membrane / gravel on flat sections
CU_GOLD = "stone_rgb_cfb87c"
CU_BLACK = "stone_rgb_1e1e20"
OLD_MAIN_BRICK = "stone_rgb_8e3b2a"
CONCRETE = "stone_rgb_aaa69e"
CONCRETE_ROOF = "stone_rgb_9c988f"

# Engineering Center (Muchow/Belluschi, 1965): a brutalist cluster of board-formed concrete with
# Lyons sandstone panels, steep single-slope red tile roofs on the wings, and taller concrete towers.
# OSM maps it as separate parts with few height tags; heights here are estimates from photos.
EC_PARTS = {  # name: (height_m, kind)
    "office tower": (34.0, "tower_flat"),
    "north tower": (27.0, "tower_shed"),
    "south tower": (24.0, "tower_shed"),
    "administration wing": (11.0, "wing"),
    "aerospace wing": (11.0, "wing"),
    "mechanical wing": (10.0, "wing"),
    "electrical wing": (12.0, "wing"),
    "civil & environmental wing": (12.0, "wing"),
    "chemical wing": (11.0, "wing"),
    "classroom wing": (9.0, "wing"),
    "computer science department wing": (8.0, "wing"),
    "stores & labs": (9.0, "wing"),
}


# ----------------------------------------------------------------------------- geometry utils

def ring_area(r: list[tuple[float, float]]) -> float:
    return poly_signed_area(r)


def point_in_ring(px: float, pz: float, ring: list[tuple[float, float]]) -> bool:
    inside = False
    n = len(ring)
    j = n - 1
    for i in range(n):
        xi, zi = ring[i]
        xj, zj = ring[j]
        if (zi > pz) != (zj > pz) and px < (xj - xi) * (pz - zi) / (zj - zi + 1e-12) + xi:
            inside = not inside
        j = i
    return inside


def _seg_cross(a, b, c, d) -> bool:
    def orient(p, q, r):
        return (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0])
    o1, o2, o3, o4 = orient(a, b, c), orient(a, b, d), orient(c, d, a), orient(c, d, b)
    return (o1 * o2 < 0) and (o3 * o4 < 0)


def ring_self_intersects(r: list[tuple[float, float]]) -> bool:
    n = len(r)
    for i in range(n):
        a, b = r[i], r[(i + 1) % n]
        for j in range(i + 2, n):
            if i == 0 and j == n - 1:
                continue
            if _seg_cross(a, b, r[j], r[(j + 1) % n]):
                return True
    return False


def offset_ring(r: list[tuple[float, float]], d: float) -> list[tuple[float, float]] | None:
    """Miter-offset every edge by d to its LEFT (interior of a CCW ring, exterior of a CW hole)."""
    n = len(r)
    out = []
    for i in range(n):
        p0, p1, p2 = r[i - 1], r[i], r[(i + 1) % n]
        e1x, e1z = p1[0] - p0[0], p1[1] - p0[1]
        e2x, e2z = p2[0] - p1[0], p2[1] - p1[1]
        l1, l2 = math.hypot(e1x, e1z), math.hypot(e2x, e2z)
        if l1 < 1e-6 or l2 < 1e-6:
            return None
        n1 = (-e1z / l1, e1x / l1)
        n2 = (-e2z / l2, e2x / l2)
        denom = 1.0 + n1[0] * n2[0] + n1[1] * n2[1]
        if denom < 0.25:  # spike sharper than ~100 degrees: miter would explode
            return None
        out.append((p1[0] + (n1[0] + n2[0]) / denom * d, p1[1] + (n1[1] + n2[1]) / denom * d))
    # Every offset edge must keep its direction, and the ring must stay simple.
    for i in range(n):
        j = (i + 1) % n
        ox, oz = r[j][0] - r[i][0], r[j][1] - r[i][1]
        nx, nz = out[j][0] - out[i][0], out[j][1] - out[i][1]
        if ox * nx + oz * nz <= 0.0:
            return None
    if (ring_area(out) > 0) != (ring_area(r) > 0):
        return None
    if n <= 64 and ring_self_intersects(out):
        return None
    return out


def triangulate_with_holes(outer: list[tuple[float, float]],
                           holes: list[list[tuple[float, float]]]) -> tuple[list[tuple[float, float]], list[tuple[int, int, int]]]:
    """Ear-clip a polygon with holes by bridging each hole to the outer ring.
    Returns (points, triangles) where triangles index into points."""
    pts: list[tuple[float, float]] = list(outer)
    if ring_area(pts) < 0:
        pts.reverse()
    poly = list(range(len(pts)))
    hole_list = []
    for h in holes:
        hh = list(h)
        if ring_area(hh) > 0:
            hh.reverse()  # holes CW
        hole_list.append(hh)
    hole_list.sort(key=lambda h: -max(p[0] for p in h))
    all_edges: list[tuple[tuple[float, float], tuple[float, float]]] = []
    for ring in [pts] + hole_list:
        for i in range(len(ring)):
            all_edges.append((ring[i], ring[(i + 1) % len(ring)]))
    for hh in hole_list:
        base = len(pts)
        pts.extend(hh)
        hi = max(range(len(hh)), key=lambda k: hh[k][0])
        hp = hh[hi]
        best, best_d = None, 1e30
        for pi_pos, vi in enumerate(poly):
            v = pts[vi]
            d = (v[0] - hp[0]) ** 2 + (v[1] - hp[1]) ** 2
            if d >= best_d:
                continue
            if any(_seg_cross(hp, v, a, b) for a, b in all_edges):
                continue
            best, best_d = pi_pos, d
        if best is None:
            continue  # cannot bridge: drop hole from the cap (walls still built)
        hole_idx = [base + (hi + k) % len(hh) for k in range(len(hh))] + [base + hi]
        poly = poly[:best + 1] + hole_idx + [poly[best]] + poly[best + 1:]
    tris = _ear_clip_indices(pts, poly)
    return pts, tris


def _ear_clip_indices(pts: list[tuple[float, float]], poly: list[int]) -> list[tuple[int, int, int]]:
    idx = list(poly)
    tris: list[tuple[int, int, int]] = []

    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])

    guard = len(idx) * len(idx) + 10
    while len(idx) > 3 and guard > 0:
        guard -= 1
        m = len(idx)
        clipped = False
        for i in range(m):
            ia, ib, ic = idx[i - 1], idx[i], idx[(i + 1) % m]
            a, b, c = pts[ia], pts[ib], pts[ic]
            if cross(a, b, c) <= 1e-9:
                continue
            ok = True
            for j in idx:
                p = pts[j]
                if p == a or p == b or p == c:
                    continue
                if cross(a, b, p) >= 0 and cross(b, c, p) >= 0 and cross(c, a, p) >= 0:
                    ok = False
                    break
            if ok:
                tris.append((ia, ib, ic))
                idx.pop(i)
                clipped = True
                break
        if not clipped:
            break
    if len(idx) == 3:
        tris.append((idx[0], idx[1], idx[2]))
    return tris


def assemble_rings(ways: list[list[int]]) -> list[list[int]]:
    """Join OSM way node lists sharing endpoints into closed rings."""
    rings: list[list[int]] = []
    pool = [list(w) for w in ways if len(w) >= 2]
    while pool:
        cur = pool.pop(0)
        changed = True
        while cur[0] != cur[-1] and changed:
            changed = False
            for k, w in enumerate(pool):
                if w[0] == cur[-1]:
                    cur += w[1:]
                elif w[-1] == cur[-1]:
                    cur += list(reversed(w))[1:]
                elif w[-1] == cur[0]:
                    cur = w[:-1] + cur
                elif w[0] == cur[0]:
                    cur = list(reversed(w))[:-1] + cur
                else:
                    continue
                pool.pop(k)
                changed = True
                break
        if len(cur) >= 4 and cur[0] == cur[-1]:
            rings.append(cur)
    return rings


# ----------------------------------------------------------------------------- CU builders

def build_tile_roof(mb: MeshBuilder, outer: list[tuple[float, float]], holes: list[list[tuple[float, float]]],
                    h: float, mat: str, trim: str, rise: float | None = None) -> None:
    """Red clay tile hip roof: eave overhang, sloped planes to an inset ring, low flat cap.
    rise (m) is the measured eave-to-ridge height when LiDAR is available."""
    if ring_area(outer) < 0:
        outer = list(reversed(outer))
    holes = [list(reversed(x)) if ring_area(x) > 0 else list(x) for x in holes]
    area = abs(ring_area(outer)) - sum(abs(ring_area(x)) for x in holes)
    rings = [outer] + holes
    d = min(5.0, max(1.2, 0.2 * math.sqrt(max(area, 1.0))))
    slope = 0.62
    if rise is not None:
        slope = 0.8  # CU tile roofs are steep, ~38 degrees
        d = min(10.0, max(1.0, rise / slope))
    insets = None
    if all(len(r) <= 120 for r in rings):
        for _ in range(5):
            cand = [offset_ring(r, d) for r in rings]
            if all(c is not None for c in cand):
                insets = cand
                break
            d *= 0.6
    if insets is None:  # flat tile-coloured roof fallback
        pts, tris = triangulate_with_holes(outer, holes)
        vs = [mb.add_v(x, h, z) for x, z in pts]
        for a, b, c in tris:
            mb.add_tri(mat, vs[a], vs[b], vs[c])
        return
    rise = d * slope
    eave_rings = [offset_ring(r, -0.55) or r for r in rings]
    for r, eave, ins in zip(rings, eave_rings, insets):
        n = len(r)
        ve = [mb.add_v(x, h - 0.2, z) for x, z in eave]
        vw = [mb.add_v(x, h - 0.2, z) for x, z in r]
        vi = [mb.add_v(x, h + rise, z) for x, z in ins]
        for i in range(n):
            j = (i + 1) % n
            mb.add_quad(mat, ve[i], ve[j], vi[j], vi[i])
            mb.add_quad(trim + "_lod_", vw[i], vw[j], ve[j], ve[i])  # soffit
    pts, tris = triangulate_with_holes(insets[0], insets[1:])
    vs = [mb.add_v(x, h + rise, z) for x, z in pts]
    for a, b, c in tris:
        mb.add_tri(mat, vs[a], vs[b], vs[c])


def _min_rect_axes(ring):
    """(ux, uz, lu, lv): unit axis of the minimum-area bounding rectangle and its extents."""
    best = None
    for i in range(len(ring)):
        (x0, z0), (x1, z1) = ring[i], ring[(i + 1) % len(ring)]
        L = math.hypot(x1 - x0, z1 - z0)
        if L < 1.0:
            continue
        ux, uz = (x1 - x0) / L, (z1 - z0) / L
        us = [q[0] * ux + q[1] * uz for q in ring]
        vs = [-q[0] * uz + q[1] * ux for q in ring]
        lu, lv = max(us) - min(us), max(vs) - min(vs)
        if best is None or lu * lv < best[0]:
            best = (lu * lv, ux, uz, lu, lv)
    return best[1:] if best else None


def _clip_half(poly, nx, nz, c):
    """Keep the part of poly with nx*x + nz*z >= c (Sutherland-Hodgman)."""
    out = []
    n = len(poly)
    for i in range(n):
        a, b = poly[i], poly[(i + 1) % n]
        da, db = a[0] * nx + a[1] * nz - c, b[0] * nx + b[1] * nz - c
        if da >= 0:
            out.append(a)
        if (da >= 0) != (db >= 0):
            t = da / (da - db)
            out.append((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t))
    return out


def build_sawtooth_roof(mb: MeshBuilder, ring: list[tuple[float, float]], h: float, mat: str, wall: str,
                        pitch: float, max_rise: float, seed: int, bay: float = 16.0) -> None:
    """Split a long footprint into bays across its long axis, each with its own shed roof.
    Alternating slopes and heights give the fragmented roofscape of the Engineering Center."""
    ax = _min_rect_axes(ring)
    if ax is None:
        return
    ux, uz, lu, lv = ax
    lx, lz = (ux, uz) if lu >= lv else (-uz, ux)  # long axis
    proj = [q[0] * lx + q[1] * lz for q in ring]
    p0, p1 = min(proj), max(proj)
    nb = max(1, round((p1 - p0) / bay))
    for k in range(nb):
        a = p0 + (p1 - p0) * k / nb
        b = p0 + (p1 - p0) * (k + 1) / nb
        part = _clip_half(_clip_half(ring, lx, lz, a), -lx, -lz, -b)
        part = simplify_ring(part, min_edge=0.3)
        if len(part) < 3 or abs(ring_area(part)) < 4.0:
            continue
        if ring_area(part) < 0:
            part = list(reversed(part))
        hk = h + (1.6 if (seed + k) % 3 == 0 else 0.0)
        if hk > h:  # raise the wall under a taller bay
            vb = [mb.add_v(x, h, z) for x, z in part]
            vt = [mb.add_v(x, hk, z) for x, z in part]
            for i in range(len(part)):
                j = (i + 1) % len(part)
                mb.add_quad(wall, vb[i], vb[j], vt[j], vt[i])
        build_shed_roof(mb, part, hk, mat, wall, pitch, max_rise, flip=(seed + k) % 2 == 1)


def build_shed_roof(mb: MeshBuilder, ring: list[tuple[float, float]], h: float, mat: str, wall: str,
                    pitch: float, max_rise: float, flip: bool) -> None:
    """Single-slope (shed) roof rising across the footprint's short axis, with gable infill walls."""
    ax = _min_rect_axes(ring)
    if ax is None:
        return
    ux, uz, lu, lv = ax
    dx, dz = (ux, uz) if lu < lv else (-uz, ux)
    if flip:
        dx, dz = -dx, -dz
    t = [q[0] * dx + q[1] * dz for q in ring]
    t0, t1 = min(t), max(t)
    span = max(t1 - t0, 1e-3)
    rise = min(max_rise, pitch * span)
    hs = [h + rise * (ti - t0) / span for ti in t]
    top = [mb.add_v(x, hh, z) for (x, z), hh in zip(ring, hs)]
    _, tris = triangulate_with_holes(ring, [])
    for a, b, c in tris:
        mb.add_tri(mat, top[a], top[b], top[c])
    n = len(ring)
    for i in range(n):
        j = (i + 1) % n
        if hs[i] > h + 0.05 or hs[j] > h + 0.05:
            b0 = mb.add_v(ring[i][0], h, ring[i][1])
            b1 = mb.add_v(ring[j][0], h, ring[j][1])
            mb.add_quad(wall, b0, b1, top[j], top[i])


def build_courtyard_walls(mb: MeshBuilder, hole: list[tuple[float, float]], h: float, wall: str, trim: str,
                          glass: str) -> None:
    n = len(hole)
    vb = [mb.add_v(x, 0.0, z) for x, z in hole]
    vp = [mb.add_v(x, 0.9, z) for x, z in hole]
    vt = [mb.add_v(x, h, z) for x, z in hole]
    for i in range(n):
        j = (i + 1) % n
        mb.add_quad(trim, vb[i], vb[j], vp[j], vp[i])
        mb.add_quad(wall, vp[i], vp[j], vt[j], vt[i])
    c = (sum(p[0] for p in hole) / n, sum(p[1] for p in hole) / n)
    floors = max(1, int(h / 3.7))
    for i in range(n):
        j = (i + 1) % n
        (x0, z0), (x1, z1) = hole[i], hole[j]
        el = math.hypot(x1 - x0, z1 - z0)
        if el < 5.0:
            continue
        ux, uz = (x1 - x0) / el, (z1 - z0) / el
        nx, nz = -uz, ux
        mx, mz = (x0 + x1) / 2, (z0 + z1) / 2
        if (c[0] - mx) * nx + (c[1] - mz) * nz < 0:  # face toward the courtyard
            nx, nz = -nx, -nz
        for fl in range(floors):
            y0, y1 = 1.4 + fl * 3.7, 1.4 + fl * 3.7 + 1.9
            if y1 > h - 0.6:
                break
            w0 = mb.add_v(x0 + ux * 0.8 + nx * 0.08, y0, z0 + uz * 0.8 + nz * 0.08)
            w1 = mb.add_v(x1 - ux * 0.8 + nx * 0.08, y0, z1 - uz * 0.8 + nz * 0.08)
            w2 = mb.add_v(x1 - ux * 0.8 + nx * 0.08, y1, z1 - uz * 0.8 + nz * 0.08)
            w3 = mb.add_v(x0 + ux * 0.8 + nx * 0.08, y1, z0 + uz * 0.8 + nz * 0.08)
            mb.add_quad(glass + "_lod_", w0, w1, w2, w3)


def add_pyramid_cap(mb: MeshBuilder, cx: float, cz: float, half: float, y0: float, rise: float, mat: str) -> None:
    c = [mb.add_v(cx - half, y0, cz - half), mb.add_v(cx + half, y0, cz - half),
         mb.add_v(cx + half, y0, cz + half), mb.add_v(cx - half, y0, cz + half)]
    top = mb.add_v(cx, y0 + rise, cz)
    for i in range(4):
        mb.add_tri(mat, c[i], c[(i + 1) % 4], top)


def build_tower(mb: MeshBuilder, cx: float, cz: float, half: float, h: float, wall: str, roof: str,
                trim: str = LIMESTONE) -> None:
    mb.add_box(wall, cx - half, 0.0, cz - half, cx + half, h, cz + half)
    mb.add_box(trim + "_lod_", cx - half - 0.25, h - 1.0, cz - half - 0.25, cx + half + 0.25, h - 0.6, cz + half + 0.25)
    # Open belfry: dark recesses on each face
    for sx, sz in ((1, 0), (-1, 0), (0, 1), (0, -1)):
        px, pz = cx + sx * (half + 0.06), cz + sz * (half + 0.06)
        w = half * 0.55
        if sx:
            a = mb.add_v(px, h - 5.0, pz - w); b = mb.add_v(px, h - 5.0, pz + w)
            c = mb.add_v(px, h - 1.6, pz + w); d = mb.add_v(px, h - 1.6, pz - w)
        else:
            a = mb.add_v(px - w, h - 5.0, pz); b = mb.add_v(px + w, h - 5.0, pz)
            c = mb.add_v(px + w, h - 1.6, pz); d = mb.add_v(px - w, h - 1.6, pz)
        mb.add_quad("stone_rgb_2a2422_lod_", a, b, c, d)
    add_pyramid_cap(mb, cx, cz, half + 0.6, h, half * 1.5, roof)


def build_dome(mb: MeshBuilder, cx: float, cz: float, r: float, y0: float, mat: str) -> None:
    rings = 6
    segs = 20
    prev = None
    for k in range(rings + 1):
        phi = (math.pi / 2) * k / rings
        rr, yy = r * math.cos(phi), y0 + r * math.sin(phi)
        cur = [mb.add_v(cx + rr * math.cos(math.tau * s / segs), yy, cz + rr * math.sin(math.tau * s / segs))
               for s in range(segs)]
        if prev is not None:
            for s in range(segs):
                t = (s + 1) % segs
                mb.add_quad(mat, prev[s], prev[t], cur[t], cur[s])
        prev = cur


def build_bison(mb: MeshBuilder, x: float, z: float, yaw: float) -> None:
    """Low-poly bronze bison on a sandstone plinth (Monarch of the Plains)."""
    bronze = "stone_rgb_5a4030"
    mb.add_box(SANDSTONE[2], x - 2.2, 0.0, z - 2.2, x + 2.2, 1.1, z + 2.2)
    ca, sa = math.cos(yaw), math.sin(yaw)

    def box(lx0, ly0, lz0, lx1, ly1, lz1, mat=bronze):
        # oriented box: local x along the body axis
        corners = []
        for (lx, ly, lz) in ((lx0, ly0, lz0), (lx1, ly0, lz0), (lx1, ly0, lz1), (lx0, ly0, lz1),
                             (lx0, ly1, lz0), (lx1, ly1, lz0), (lx1, ly1, lz1), (lx0, ly1, lz1)):
            corners.append(mb.add_v(x + lx * ca - lz * sa, ly, z + lx * sa + lz * ca))
        v = corners
        for q in ((0, 1, 5, 4), (1, 2, 6, 5), (2, 3, 7, 6), (3, 0, 4, 7), (4, 5, 6, 7)):
            mb.add_quad(mat, *(v[i] for i in q))

    base = 1.1
    box(-1.3, base + 0.9, -0.55, 0.6, base + 2.0, 0.55)       # hindquarters
    box(0.4, base + 0.8, -0.75, 1.5, base + 2.6, 0.75)        # hump / shoulders
    box(1.4, base + 0.9, -0.4, 2.2, base + 1.8, 0.4)          # head
    box(2.0, base + 1.5, -0.65, 2.25, base + 1.75, 0.65, CU_BLACK)  # horns
    for lx in (-1.1, 0.2, 1.0):
        for lz in (-0.38, 0.28):
            box(lx, base, lz, lx + 0.25, base + 0.95, lz + 0.18)  # legs


def build_stadium(mb: MeshBuilder, outer: list[tuple[float, float]], field: list[tuple[float, float]] | None) -> None:
    """Folsom Field from its real OSM stands outline (a horseshoe open to the north).
    Seat height rises with distance from the pitch, so any outline shape becomes raked seating."""
    ring = simplify_ring(outer, min_edge=1.5)
    if ring_area(ring) < 0:
        ring = list(reversed(ring))
    top_h, low_h = 24.0, 1.2

    def dist_to_field(px, pz):
        if not field:
            cx = sum(q[0] for q in ring) / len(ring)
            cz = sum(q[1] for q in ring) / len(ring)
            return math.hypot(px - cx, pz - cz)
        best = 1e30
        for i in range(len(field)):
            (x0, z0), (x1, z1) = field[i], field[(i + 1) % len(field)]
            ex, ez = x1 - x0, z1 - z0
            L2 = ex * ex + ez * ez
            t = 0.0 if L2 < 1e-9 else max(0.0, min(1.0, ((px - x0) * ex + (pz - z0) * ez) / L2))
            best = min(best, math.hypot(px - (x0 + ex * t), pz - (z0 + ez * t)))
        return best

    ds = [dist_to_field(x, z) for x, z in ring]
    dmin, dmax = min(ds), max(ds)
    span = max(dmax - dmin, 1.0)
    hs = [low_h + (top_h - low_h) * max(0.0, min(1.0, (d - dmin) / span)) for d in ds]
    vb = [mb.add_v(x, 0.0, z) for x, z in ring]
    vt = [mb.add_v(x, h, z) for (x, z), h in zip(ring, hs)]
    n = len(ring)
    for i in range(n):
        j = (i + 1) % n
        high = min(hs[i], hs[j]) > top_h * 0.6
        mb.add_quad(SANDSTONE[0] if high else LIMESTONE, vb[i], vb[j], vt[j], vt[i])
        if min(hs[i], hs[j]) > top_h * 0.9:  # gold rim along the top of the stands
            g0 = mb.add_v(ring[i][0], hs[i] + 0.7, ring[i][1])
            g1 = mb.add_v(ring[j][0], hs[j] + 0.7, ring[j][1])
            mb.add_quad(CU_GOLD + "_lod_", vt[i], vt[j], g1, g0)
    pts, tris = triangulate_with_holes(ring, [])
    for k, (a, b, c) in enumerate(tris):
        mb.add_tri("stone_rgb_8c8f94" if k % 2 == 0 else "stone_rgb_7c7f86", vt[a], vt[b], vt[c])
    # Turf with yard-line stripes
    if field and len(field) >= 3:
        pts, tris = triangulate_with_holes(field, [])
        vs = [mb.add_v(x, 0.12, z) for x, z in pts]
        for a, b, c in tris:
            mb.add_tri("stone_rgb_2f7d32", vs[a], vs[b], vs[c])


def build_stadium_lidar(mb: MeshBuilder, outer: list[tuple[float, float]], field: list[tuple[float, float]] | None,
                        lidar: "Lidar", terrain: "Terrain") -> None:
    """Folsom Field as stepped 3 m tiers at their surveyed elevations, in alternating gold and
    silver sections, with a red-brown outer wall; plus the field with end zones.

    Folsom is a bowl: the lower seating is dug into the hillside, so the LiDAR classifies it as
    ground and only the upper decks show up as structure. The tier tops therefore come from the
    full surface (bare earth + structure), not from the height above ground."""
    np = lidar.np
    step = 3.0
    xs, zs = [q[0] for q in outer], [q[1] for q in outer]
    if field:
        fcx = (min(q[0] for q in field) + max(q[0] for q in field)) / 2
        fcz = (min(q[1] for q in field) + max(q[1] for q in field)) / 2
        r, c = lidar._rc(fcx, fcz)
        field_y = float(np.median(lidar.dtm[r - 10:r + 11, c - 10:c + 11])) - terrain.e0
    else:
        fcx, fcz = sum(xs) / len(xs), sum(zs) / len(zs)
        field_y = terrain.g(fcx, fcz)
    surface = lidar.dtm + lidar.h  # absolute top surface
    nx, nz = int((max(xs) - min(xs)) / step) + 1, int((max(zs) - min(zs)) / step) + 1
    ox, oz = min(xs), min(zs)
    hgt = np.full((nz, nx), np.nan, dtype=np.float64)
    for j in range(nz):
        for i in range(nx):
            cx, cz = ox + (i + 0.5) * step, oz + (j + 0.5) * step
            if not point_in_ring(cx, cz, outer) or (field and point_in_ring(cx, cz, field)):
                continue
            r, c = lidar._rc(cx, cz)
            blk = surface[max(0, r - 1):r + 2, max(0, c - 1):c + 2]
            if blk.size:
                top = float(np.percentile(blk, 80)) - terrain.e0
                if top - field_y > 0.6:
                    hgt[j, i] = round(top * 2) / 2
    gold, silver, riser, wall = "seat_rgb_c8b273", "seat_rgb_b9bab5", "seat_rgb_8f8f8a", "stone_rgb_8f5e48"
    for j in range(nz):
        for i in range(nx):
            h = float(hgt[j, i])
            if h != h:  # nan: not a stand cell
                continue
            x0, z0 = ox + i * step, oz + j * step
            x1, z1 = x0 + step, z0 + step
            wedge = int((math.atan2(z0 + step / 2 - fcz, x0 + step / 2 - fcx) + math.pi) / math.tau * 26)
            top = [mb.add_v(x0, h, z0), mb.add_v(x1, h, z0), mb.add_v(x1, h, z1), mb.add_v(x0, h, z1)]
            mb.add_quad(gold if wedge % 2 == 0 else silver, *top)
            for (di, dj), (a, b) in (((1, 0), ((x1, z0), (x1, z1))), ((-1, 0), ((x0, z1), (x0, z0))),
                                      ((0, 1), ((x1, z1), (x0, z1))), ((0, -1), ((x0, z0), (x1, z0)))):
                ii, jj = i + di, j + dj
                nh = float(hgt[jj, ii]) if 0 <= ii < nx and 0 <= jj < nz else float("nan")
                if nh != nh:  # edge of the stands: wall down to the ground (or the field)
                    ga, gb = min(terrain.g(*a) - 0.3, h), min(terrain.g(*b) - 0.3, h)
                    if h - max(ga, gb) < 0.3:
                        continue
                    outside = math.hypot(a[0] - fcx, a[1] - fcz) > 60.0
                    q = [mb.add_v(a[0], ga, a[1]), mb.add_v(b[0], gb, b[1]), mb.add_v(b[0], h, b[1]), mb.add_v(a[0], h, a[1])]
                    mb.add_quad(wall if outside else riser, *q)
                    continue
                if h - nh < 0.3:
                    continue
                q = [mb.add_v(a[0], nh, a[1]), mb.add_v(b[0], nh, b[1]), mb.add_v(b[0], h, b[1]), mb.add_v(a[0], h, a[1])]
                mb.add_quad(riser, *q)
    if field and len(field) >= 4:
        ax = _min_rect_axes(field)
        if ax:
            ux, uz, lu, lv = ax
            if lu < lv:
                ux, uz, lu, lv = -uz, ux, lv, lu
            vx, vz = -uz, ux
            us = [q[0] * ux + q[1] * uz for q in field]
            vs = [q[0] * vx + q[1] * vz for q in field]
            u0, u1, v0, v1 = min(us), max(us), min(vs), max(vs)

            def rect(a0, a1, b0, b1, y, mat):
                pts = [(a0, b0), (a1, b0), (a1, b1), (a0, b1)]
                vv = [mb.add_v(a * ux + b * vx, field_y + y, a * uz + b * vz) for a, b in pts]
                mb.add_quad(mat, *vv)
            rect(u0, u1, v0, v1, 0.12, "turf_rgb_2f8a34")
            ez = 9.14  # 10-yard end zones
            rect(u0, u0 + ez, v0, v1, 0.14, "paint_rgb_1c1c1e")
            rect(u1 - ez, u1, v0, v1, 0.14, "paint_rgb_1c1c1e")
            k = 0
            u = u0 + ez
            while u <= u1 - ez + 0.01:
                rect(u - 0.15, u + 0.15, v0 + 1.0, v1 - 1.0, 0.15, "paint_rgb_f2f2ee")
                u += 4.572  # every 5 yards
                k += 1
            rect(u0, u1, v0, v0 + 0.3, 0.15, "paint_rgb_f2f2ee")
            rect(u0, u1, v1 - 0.3, v1, 0.15, "paint_rgb_f2f2ee")


# ----------------------------------------------------------------------------- skyline

def ll(lat, lon, lat0, lon0):
    return latlon_to_xz(lat, lon, lat0, lon0)


# (lat, lon, elevation_m) rounded from public topographic maps. Approximate by design.
FOOTHILLS = [
    (39.915, -105.272, 1850), (39.930, -105.282, 2050), (39.942, -105.292, 2300),
    (39.9539, -105.2994, 2560), (39.9575, -105.298, 2470), (39.9606, -105.2958, 2552),
    (39.966, -105.297, 2380), (39.974, -105.300, 2440), (39.9822, -105.3014, 2484),
    (39.989, -105.303, 2330), (39.994, -105.302, 2140), (39.9985, -105.297, 1890),
    (40.0003, -105.3053, 2093), (40.006, -105.304, 2010), (40.013, -105.300, 1900),
    (40.020, -105.297, 1760), (40.026, -105.301, 1880), (40.0339, -105.3053, 2095),
    (40.042, -105.302, 1990), (40.052, -105.298, 1930), (40.066, -105.293, 1880),
    (40.082, -105.287, 1820), (40.100, -105.280, 1760),
]
FAR_RANGE = [
    (39.900, -105.36, 2450), (39.935, -105.39, 2620), (39.965, -105.405, 2700),
    (39.995, -105.415, 2640), (40.024, -105.424, 2660), (40.050, -105.42, 2560),
    (40.080, -105.41, 2480), (40.115, -105.395, 2380),
]
# The Flatirons: tilted sandstone slabs on the east face of Green Mountain.
FLATIRONS = [  # (summit lat, lon, summit elev, half-width m)
    (39.9888, -105.2935, 2300, 230),  # First
    (39.9862, -105.2926, 2200, 190),  # Second
    (39.9832, -105.2914, 2150, 210),  # Third
    (39.9800, -105.2902, 2040, 150),  # Fourth (approx.)
    (39.9772, -105.2896, 2000, 130),  # Fifth (approx.)
]


def densify(points_xzh, step=70.0, jitter=0.035, seed=1):
    out = []
    for (x0, z0, h0), (x1, z1, h1) in zip(points_xzh, points_xzh[1:]):
        L = math.hypot(x1 - x0, z1 - z0)
        k = max(1, int(L / step))
        for i in range(k):
            t = i / k
            hh = h0 + (h1 - h0) * t
            if 0 < i:
                n = ((stable_hash(f"{seed}:{x0 + (x1 - x0) * t:.0f}:{z0 + (z1 - z0) * t:.0f}") % 2001) / 1000.0) - 1.0
                hh += n * jitter * max(hh, 50.0)
            out.append((x0 + (x1 - x0) * t, z0 + (z1 - z0) * t, hh))
    out.append(points_xzh[-1])
    return out


def build_skyline(lat0, lon0):
    layers = []  # (rgb, [polylines])
    flat_lines = []
    for lat, lon, elev, half in FLATIRONS:
        sx, sz = ll(lat, lon, lat0, lon0)
        base_h = (1860.0 - CAMPUS_GROUND_ELEV_M) * SKYLINE_VERTICAL_EXAGGERATION
        top_h = (elev - CAMPUS_GROUND_ELEV_M) * SKYLINE_VERTICAL_EXAGGERATION
        # Slab dips east: base edge ~260 m east of the summit, spanning +-half north/south.
        bx = sx + 260.0
        line = [
            (bx, sz + half, base_h),
            (bx - 90.0, sz + half * 0.62, base_h + (top_h - base_h) * 0.42),
            (bx - 190.0, sz + half * 0.28, base_h + (top_h - base_h) * 0.80),
            (sx, sz, top_h),
            (bx - 190.0, sz - half * 0.30, base_h + (top_h - base_h) * 0.78),
            (bx - 80.0, sz - half * 0.70, base_h + (top_h - base_h) * 0.36),
            (bx, sz - half, base_h),
        ]
        flat_lines.append(line)
    layers.append(((204, 122, 84), flat_lines))
    ex = SKYLINE_VERTICAL_EXAGGERATION
    foot = [(*ll(a, b, lat0, lon0), (e - CAMPUS_GROUND_ELEV_M) * ex) for a, b, e in FOOTHILLS]
    layers.append(((54, 84, 50), [densify(foot, 60.0, 0.05, 11)]))
    far = [(*ll(a, b, lat0, lon0), (e - CAMPUS_GROUND_ELEV_M) * ex) for a, b, e in FAR_RANGE]
    layers.append(((104, 118, 142), [densify(far, 150.0, 0.06, 23)]))
    return layers


# ----------------------------------------------------------------------------- main

class Lidar:
    """1 m grid of structure height above ground (see tools/lidar_derive.py)."""

    def __init__(self, path: Path, lat0: float, lon0: float):
        import numpy as np  # only needed when the LiDAR grid is present
        self.np = np
        d = np.load(path)
        if abs(float(d["lat0"]) - lat0) > 1e-9 or abs(float(d["lon0"]) - lon0) > 1e-9:
            raise SystemExit("lidar_1m.npz was derived for a different origin; rerun tools/lidar_derive.py")
        self.h = d["ndsm_cm"].astype(np.float32) / 100.0
        self.dtm = d["dtm_cm"].astype(np.float64) / 100.0 + float(d["dtm_base_m"])  # absolute, m NAVD88
        self.x0, self.z0, self.cell = float(d["x0"]), float(d["z0"]), float(d["cell"])

    def _rc(self, x, z):
        c = min(max(int((x - self.x0) / self.cell), 0), self.h.shape[1] - 1)
        r = min(max(int((z - self.z0) / self.cell), 0), self.h.shape[0] - 1)
        return r, c

    def dtm_at(self, x, z):
        r, c = self._rc(x, z)
        return float(self.np.median(self.dtm[max(0, r - 2):r + 3, max(0, c - 2):c + 3]))

    def cells_in(self, ring):
        """Heights and centres of grid cells inside a footprint ring, plus each cell's distance to the edge."""
        np = self.np
        xs, zs = [q[0] for q in ring], [q[1] for q in ring]
        c0 = max(0, int((min(xs) - self.x0) / self.cell))
        c1 = min(self.h.shape[1] - 1, int((max(xs) - self.x0) / self.cell) + 1)
        r0 = max(0, int((min(zs) - self.z0) / self.cell))
        r1 = min(self.h.shape[0] - 1, int((max(zs) - self.z0) / self.cell) + 1)
        if c1 <= c0 or r1 <= r0:
            return None
        cx = self.x0 + (np.arange(c0, c1 + 1) + 0.5) * self.cell
        cz = self.z0 + (np.arange(r0, r1 + 1) + 0.5) * self.cell
        X, Z = np.meshgrid(cx, cz)
        inside = np.zeros(X.shape, dtype=bool)
        dist = np.full(X.shape, 1e9, dtype=np.float32)
        n = len(ring)
        for i in range(n):
            (ax, az), (bx, bz) = ring[i], ring[(i + 1) % n]
            cross = ((az > Z) != (bz > Z)) & (X < (bx - ax) * (Z - az) / (bz - az + 1e-12) + ax)
            inside ^= cross
            ex, ez = bx - ax, bz - az
            L2 = ex * ex + ez * ez + 1e-12
            t = np.clip(((X - ax) * ex + (Z - az) * ez) / L2, 0.0, 1.0)
            dist = np.minimum(dist, np.hypot(X - (ax + ex * t), Z - (az + ez * t)))
        H = self.h[r0:r1 + 1, c0:c1 + 1]
        return H[inside], X[inside], Z[inside], dist[inside]

    def roof(self, ring):
        """Measured roof: eave height, ridge rise, flat or pitched, and raised sections (towers)."""
        np = self.np
        got = self.cells_in(ring)
        if got is None:
            return None
        H, X, Z, dist = got
        core = dist > 1.0  # skip edge cells that straddle the wall
        Hc, Xc, Zc, Dc = H[core], X[core], Z[core], dist[core]
        solid = Hc > 2.0
        if solid.sum() < 12 or solid.mean() < 0.35:
            return None  # mostly trees / missing returns: keep the default height rule
        Hs = Hc[solid]
        edge = solid & (Dc < 3.5)
        eave = float(np.percentile(Hc[edge], 15)) if edge.sum() >= 6 else float(np.percentile(Hs, 10))
        p75, peak = float(np.percentile(Hs, 75)), float(np.percentile(Hs, 96))
        main_top = min(peak, p75 + 3.0)
        flat = (main_top - eave) < 1.6
        towers = []
        hi = solid & (Hc > max(p75, eave) + 4.5)
        if hi.sum() >= 9:
            # group high cells into 4-connected components on the grid
            ci = np.round((Xc[hi] - self.x0) / self.cell).astype(int)
            ri = np.round((Zc[hi] - self.z0) / self.cell).astype(int)
            hv = Hc[hi]
            idx = {(r, c): k for k, (r, c) in enumerate(zip(ri.tolist(), ci.tolist()))}
            seen = set()
            for start in idx:
                if start in seen:
                    continue
                comp, stack = [], [start]
                seen.add(start)
                while stack:
                    cur = stack.pop()
                    comp.append(idx[cur])
                    r, c = cur
                    for nb in ((r + 1, c), (r - 1, c), (r, c + 1), (r, c - 1)):
                        if nb in idx and nb not in seen:
                            seen.add(nb)
                            stack.append(nb)
                if len(comp) < 9:
                    continue
                comp = np.array(comp)
                towers.append((Xc[hi][comp], Zc[hi][comp], hv[comp]))
            towers.sort(key=lambda t: -len(t[0]))
            towers = towers[:6]
        return {"eave": max(eave, 3.0), "rise": max(0.0, main_top - eave), "flat": flat, "towers": towers}


def build_raised_section(mb: MeshBuilder, xs, zs, hs, axes, style: dict[str, str], pitched: bool, np) -> None:
    """A tower or taller block measured by LiDAR: oriented box over its cells with a hip tile cap."""
    ux, uz = axes
    vx, vz = -uz, ux
    u = xs * ux + zs * uz
    v = xs * vx + zs * vz
    u0, u1 = float(u.min()) - 0.5, float(u.max()) + 0.5
    v0, v1 = float(v.min()) - 0.5, float(v.max()) + 0.5
    rect = [(u0 * ux + v0 * vx, u0 * uz + v0 * vz), (u1 * ux + v0 * vx, u1 * uz + v0 * vz),
            (u1 * ux + v1 * vx, u1 * uz + v1 * vz), (u0 * ux + v1 * vx, u0 * uz + v1 * vz)]
    if ring_area(rect) < 0:
        rect.reverse()
    top = float(np.percentile(hs, 90))
    span = min(u1 - u0, v1 - v0)
    rise = min(span * 0.4, 5.0) if pitched else 0.0
    eave = top - rise
    st = dict(style, pitched="0", modern="0")
    build_detailed_building(mb, rect, eave, max(2, int(eave / 3.8)), st, is_core=True, roof=not pitched)
    if pitched:
        build_tile_roof(mb, rect, [], eave, style["roof"], style["trim"], rise=rise)


def cu_style(tags: dict[str, str], name: str, on_campus: bool, h: float) -> dict[str, str]:
    nl = name.lower()
    btype = tags.get("building", "yes").lower()
    seed = stable_hash(name or tags.get("_id", "x"))
    if "garage" in nl or "parking" in nl or "autopark" in nl or btype == "parking":
        return {"wall": "stone_rgb_b6b2aa", "trim": "stone_rgb_cac6be", "roof": "stone_rgb_8a8c90",
                "glass": "glass_rgb_384654", "pitched": "0", "modern": "0", "tile": "0"}
    tiled = tags.get("roof:material") == "roof_tiles"
    if on_campus or tiled or btype in ("university", "college", "dormitory"):
        return {"wall": SANDSTONE[seed % len(SANDSTONE)], "trim": LIMESTONE, "roof": TILE_ROOFS[seed % len(TILE_ROOFS)],
                "glass": "glass_rgb_3e5a72", "pitched": "0", "modern": "0", "tile": "1"}
    if btype in ("house", "detached", "semidetached_house", "residential", "apartments") and h < 13.0:
        wall = ["stone_rgb_d2c8b8", "stone_rgb_9aa89c", "stone_rgb_92a0ae", "stone_rgb_dcd6ca", "stone_rgb_985644",
                "stone_rgb_c9b48e"][seed % 6]
        roof = ["stone_rgb_4c5058", "stone_rgb_624e42", "stone_rgb_465058"][seed % 3]
        return {"wall": wall, "trim": "stone_rgb_e4ded2", "roof": roof,
                "glass": "glass_rgb_3e5e7c", "pitched": "1", "modern": "0", "tile": "0"}
    wall = ["stone_rgb_b27858", "stone_rgb_cab898", "stone_rgb_8e4e3e", "stone_rgb_bfb4a2"][seed % 4]
    awning = ["stone_rgb_9a2e28", "stone_rgb_2e623e", "stone_rgb_2e4c7c", "stone_rgb_b6882c"][seed % 4]
    return {"wall": wall, "trim": "stone_rgb_ddd2be", "roof": "stone_rgb_52565e", "glass": "glass_rgb_42688a",
            "awning": awning if btype in ("commercial", "retail") else None, "pitched": "0", "modern": "0", "tile": "0"}


# ----------------------------------------------------------------------------- terrain

TERRAIN_CELL = 8.0  # metres between terrain mesh nodes
GROUND_MAT = "stone_rgb_5a8a42"


class Terrain:
    """Walkable ground surface from the LiDAR bare-earth grid, in world metres (y = 0 at Norlin Quad).

    The mesh is a regular grid of TERRAIN_CELL squares, each split along the (i, j)-(i+1, j+1)
    diagonal. g(x, z) evaluates exactly that surface, so anything placed with it sits on the mesh,
    and the server reads the same node grid from the scene sidecar to keep players on the ground.
    """

    def __init__(self, x0: float, z0: float, cols: int, rows: int, nodes, e0: float):
        self.x0, self.z0, self.cell = x0, z0, TERRAIN_CELL
        self.cols, self.rows = cols, rows  # node counts along x and z
        self.H = nodes  # list of rows (z ascending) of node heights (world y)
        self.e0 = e0  # absolute elevation (m NAVD88) of world y = 0

    @classmethod
    def flat(cls, x0, z0, x1, z1):
        cols = int(math.ceil((x1 - x0) / TERRAIN_CELL)) + 1
        rows = int(math.ceil((z1 - z0) / TERRAIN_CELL)) + 1
        return cls(x0, z0, cols, rows, [[0.0] * cols for _ in range(rows)], CAMPUS_GROUND_ELEV_M)

    @classmethod
    def from_lidar(cls, lidar: "Lidar", x0, z0, x1, z1, lowered_rings=()):
        """Box-filter the 1 m DTM onto the node grid. Inside lowered_rings (Folsom's bowl) take the
        local minimum instead, so the smoothed ground never pokes up through the field or stands."""
        np = lidar.np
        dtm = lidar.dtm
        cols = int(math.ceil((x1 - x0) / TERRAIN_CELL)) + 1
        rows = int(math.ceil((z1 - z0) / TERRAIN_CELL)) + 1
        nx = x0 + np.arange(cols) * TERRAIN_CELL
        nz = z0 + np.arange(rows) * TERRAIN_CELL
        ci = np.clip(np.round((nx - lidar.x0) / lidar.cell).astype(int), 0, dtm.shape[1] - 1)
        ri = np.clip(np.round((nz - lidar.z0) / lidar.cell).astype(int), 0, dtm.shape[0] - 1)
        k = int(TERRAIN_CELL // 2)
        pad = np.pad(dtm, k, mode="edge")
        # integral image for fast box means
        S = np.pad(pad.cumsum(0).cumsum(1), ((1, 0), (1, 0)))
        R, C = np.meshgrid(ri + k, ci + k, indexing="ij")
        w = 2 * k + 1
        box = (S[R + k + 1, C + k + 1] - S[R - k, C + k + 1] - S[R + k + 1, C - k] + S[R - k, C - k]) / (w * w)
        H = box.astype(np.float64)
        for ring in lowered_rings:
            xs, zs = [p[0] for p in ring], [p[1] for p in ring]
            for j in range(rows):
                if not (min(zs) - TERRAIN_CELL <= nz[j] <= max(zs) + TERRAIN_CELL):
                    continue
                for i in range(cols):
                    if not (min(xs) - TERRAIN_CELL <= nx[i] <= max(xs) + TERRAIN_CELL):
                        continue
                    if point_in_ring(nx[i], nz[j], ring) or any(
                            point_in_ring(nx[i] + dx, nz[j] + dz, ring) for dx, dz in ((8, 0), (-8, 0), (0, 8), (0, -8))):
                        r, c = ri[j], ci[i]
                        H[j, i] = float(dtm[max(0, r - 6):r + 7, max(0, c - 6):c + 7].min())
        e0 = float(lidar.dtm_at(0.0, 0.0))
        return cls(x0, z0, cols, rows, (H - e0).tolist(), e0)

    def _cell(self, x, z):
        fx = (x - self.x0) / self.cell
        fz = (z - self.z0) / self.cell
        i = min(max(int(math.floor(fx)), 0), self.cols - 2)
        j = min(max(int(math.floor(fz)), 0), self.rows - 2)
        return i, j, min(max(fx - i, 0.0), 1.0), min(max(fz - j, 0.0), 1.0)

    def g(self, x: float, z: float) -> float:
        i, j, u, v = self._cell(x, z)
        H = self.H
        h00, h10, h01, h11 = H[j][i], H[j][i + 1], H[j + 1][i], H[j + 1][i + 1]
        if u >= v:  # triangle (00, 10, 11)
            return h00 + (h10 - h00) * u + (h11 - h10) * v
        return h00 + (h11 - h01) * u + (h01 - h00) * v  # triangle (00, 11, 01)

    def build_mesh(self, mb: MeshBuilder) -> None:
        idx = [[mb.add_v(self.x0 + i * self.cell, self.H[j][i], self.z0 + j * self.cell)
                for i in range(self.cols)] for j in range(self.rows)]
        for j in range(self.rows - 1):
            for i in range(self.cols - 1):
                mb.add_quad(GROUND_MAT, idx[j][i], idx[j][i + 1], idx[j + 1][i + 1], idx[j + 1][i])

    def place(self, mb: MeshBuilder, vstart: int, base: float, sink: float = 0.3) -> None:
        """Lift geometry built at y = 0 (vertices from index vstart on) onto the terrain: everything
        moves up by `base`, except vertices at y = 0, which drop to the ground under them so walls
        and trunks reach the surface on slopes."""
        V = mb.verts
        for k in range(vstart, len(V)):
            x, y, z = V[k]
            V[k] = (x, (self.g(x, z) - sink) if abs(y) < 1e-6 else (y + base), z)

    def base_under(self, ring) -> float:
        """Mean ground height under a footprint (its outline plus centre)."""
        pts = list(ring) + [(sum(p[0] for p in ring) / len(ring), sum(p[1] for p in ring) / len(ring))]
        return sum(self.g(x, z) for x, z in pts) / len(pts)

    def drape(self, src: MeshBuilder, dst: MeshBuilder) -> None:
        """Copy flat ground-level geometry (lawns, paths, markings) from src onto the terrain in dst.
        Each triangle is clipped to the terrain triangles under it, so every piece lies exactly on
        the ground plus its original height offset."""
        c = self.cell
        for mat, tris in src.tris_by_mat.items():
            for a, b, cc in tris:
                pa, pb, pc = src.verts[a - 1], src.verts[b - 1], src.verts[cc - 1]
                lift = (pa[1] + pb[1] + pc[1]) / 3.0
                poly = [(pa[0], pa[2]), (pb[0], pb[2]), (pc[0], pc[2])]
                xs, zs = [p[0] for p in poly], [p[1] for p in poly]
                i0 = int(math.floor((min(xs) - self.x0) / c))
                i1 = int(math.floor((max(xs) - self.x0) / c))
                j0 = int(math.floor((min(zs) - self.z0) / c))
                j1 = int(math.floor((max(zs) - self.z0) / c))
                if i0 == i1 and j0 == j1:
                    u = [(p[0] - self.x0) / c - i0 - ((p[1] - self.z0) / c - j0) for p in poly]
                    if min(u) >= -1e-9 or max(u) <= 1e-9:  # inside one terrain triangle
                        self._emit(dst, mat, poly, lift)
                        continue
                for j in range(j0, j1 + 1):
                    cz0 = self.z0 + j * c
                    for i in range(i0, i1 + 1):
                        cx0 = self.x0 + i * c
                        p = _clip_half(poly, 1.0, 0.0, cx0)
                        p = _clip_half(p, -1.0, 0.0, -(cx0 + c)) if len(p) >= 3 else p
                        p = _clip_half(p, 0.0, 1.0, cz0) if len(p) >= 3 else p
                        p = _clip_half(p, 0.0, -1.0, -(cz0 + c)) if len(p) >= 3 else p
                        if len(p) < 3:
                            continue
                        # split along the cell diagonal: (x - cx0) - (z - cz0) >= 0 is the (00,10,11) half
                        for sgn in (1.0, -1.0):
                            q = _clip_half(p, sgn, -sgn, sgn * (cx0 - cz0))
                            if len(q) >= 3:
                                self._emit(dst, mat, q, lift)

    def _emit(self, dst: MeshBuilder, mat: str, poly, lift: float) -> None:
        if len(poly) < 3 or abs(poly_signed_area(poly)) < 1e-4:
            return
        vs = [dst.add_v(x, self.g(x, z) + lift, z) for x, z in poly]
        for k in range(1, len(vs) - 1):
            dst.add_tri(mat, vs[0], vs[k], vs[k + 1])

    def sidecar_lines(self) -> list[str]:
        out = [f"terrain {self.x0:.2f} {self.z0:.2f} {self.cell:.2f} {self.cols} {self.rows}"]
        flat = [h for row in self.H for h in row]
        for k in range(0, len(flat), 24):
            out.append("t " + " ".join(f"{h:.2f}" for h in flat[k:k + 24]))
        return out


def main() -> int:
    global CAMPUS_GROUND_ELEV_M
    data = json.load(open(OSM_PATH))
    els = data["elements"]
    nodes: dict[int, tuple[float, float]] = {e["id"]: (e["lat"], e["lon"]) for e in els if e["type"] == "node"}
    ways: dict[int, dict] = {e["id"]: e for e in els if e["type"] == "way"}

    # Origin: Norlin Quad centroid.
    quad = next(e for e in els if e["type"] == "way" and e.get("tags", {}).get("name") in ("Norlin Quadrangle", "Norlin Quad"))
    qll = [nodes[n] for n in quad["nodes"][:-1] if n in nodes]
    lat0 = sum(p[0] for p in qll) / len(qll)
    lon0 = sum(p[1] for p in qll) / len(qll)
    print(f"Origin (Norlin Quad): lat={lat0:.6f}, lon={lon0:.6f}")
    lidar = Lidar(LIDAR_PATH, lat0, lon0) if LIDAR_PATH.exists() else None
    print("LiDAR heights:", "yes" if lidar else "no (using default height rule)")
    lidar_used = 0

    def xz(nid):
        return latlon_to_xz(*nodes[nid], lat0, lon0)

    # The OSM API returns whole ways that touch the bbox (some run for kilometres), so clip
    # every way to the bbox plus a margin; the ground plane covers exactly that area.
    w_, s_, e_, n_ = data["bbox"]
    bx0, bz0 = latlon_to_xz(s_, w_, lat0, lon0)
    bx1, bz1 = latlon_to_xz(n_, e_, lat0, lon0)
    clip = 150.0

    def in_box(x, z):
        return bx0 - clip <= x <= bx1 + clip and bz0 - clip <= z <= bz1 + clip

    def way_pts(w):
        return [p for p in (xz(n) for n in w.get("nodes", []) if n in nodes) if in_box(*p)]

    # Campus boundary for the CU style rule.
    campus_rings = []
    for e in els:
        if e.get("tags", {}).get("amenity") == "university":
            if e["type"] == "way":
                campus_rings.append(way_pts(e))
            elif e["type"] == "relation":
                outer = [ways[m["ref"]]["nodes"] for m in e["members"] if m["type"] == "way" and m["role"] == "outer" and m["ref"] in ways]
                for r in assemble_rings(outer):
                    campus_rings.append([xz(n) for n in r if n in nodes])

    def on_campus(x, z):
        return any(len(r) > 2 and point_in_ring(x, z, r) for r in campus_rings)

    mb = MeshBuilder()
    # 1. Ground: the terrain mesh covers the extract (built below, once Folsom's bowl is known).
    #    Ground-level layers (lawns, water, paths) are collected flat in `flat` and draped onto it.
    gx0, gx1, gz0, gz1 = bx0 - clip - 10, bx1 + clip + 10, bz0 - clip - 10, bz1 + clip + 10
    flat = MeshBuilder()

    # 2. Lawns, pitches, water.
    for e in els:
        if e["type"] != "way":
            continue
        tags = e.get("tags", {})
        if "building" in tags or "highway" in tags:
            continue
        nids = e.get("nodes", [])
        if len(nids) < 4 or nids[0] != nids[-1]:
            continue
        if tags.get("natural") == "water":
            mat, y = "water_rgb_3a7fb0", 0.03
        elif tags.get("leisure") in ("pitch", "track"):
            mat, y = ("stone_rgb_a0523c" if tags.get("leisure") == "track" else "stone_rgb_3d8c36"), 0.025
        elif tags.get("leisure") in ("park", "garden") or tags.get("landuse") in ("grass", "meadow", "recreation_ground", "village_green"):
            mat, y = "stone_rgb_4e8e3a", 0.02
        elif tags.get("landuse") == "plaza" or tags.get("place") == "square":
            mat, y = "stone_rgb_b8957a", 0.03
        elif tags.get("amenity") == "parking":
            mat, y = "stone_rgb_55595f", 0.015
        else:
            continue
        ring = simplify_ring(way_pts(e), min_edge=1.5)
        if len(ring) < 3 or len(ring) > 160:
            continue
        pts, tris = triangulate_with_holes(ring, [])
        vs = [flat.add_v(x, y, z) for x, z in pts]
        for a, b, c in tris:
            flat.add_tri(mat, vs[a], vs[b], vs[c])

    # 3. Roads and walkways. CU walks are largely sandstone flagstone.
    hwy = {
        "primary": (6.2, "stone_rgb_3a3e46", 0.060), "secondary": (5.2, "stone_rgb_3e424a", 0.060),
        "tertiary": (4.4, "stone_rgb_444850", 0.058), "residential": (3.8, "stone_rgb_4c5058", 0.056),
        "unclassified": (3.8, "stone_rgb_4c5058", 0.056), "living_street": (3.6, "stone_rgb_8a6a58", 0.085),
        "service": (2.8, "stone_rgb_585c64", 0.054), "pedestrian": (3.4, "stone_rgb_b8957a", 0.105),
        "footway": (1.6, "stone_rgb_c9b49e", 0.088), "path": (1.5, "stone_rgb_c2b8a6", 0.088),
        "cycleway": (1.9, "stone_rgb_8a8680", 0.092), "steps": (1.8, "stone_rgb_d6c8b4", 0.095),
    }
    for e in ways.values():
        tags = e.get("tags", {})
        hw = tags.get("highway")
        if hw not in hwy or tags.get("tunnel") in ("yes", "building_passage") or tags.get("layer", "0").startswith("-"):
            continue
        pts = way_pts(e)
        if len(pts) < 2:
            continue
        half_w, mat, y = hwy[hw]
        nids = e["nodes"]
        if hw in ("pedestrian", "footway") and tags.get("area") == "yes" and nids[0] == nids[-1]:
            ring = simplify_ring(pts, min_edge=1.0)
            if 3 <= len(ring) <= 160:
                p2, tris = triangulate_with_holes(ring, [])
                vs = [flat.add_v(x, 0.10, z) for x, z in p2]
                for a, b, c in tris:
                    flat.add_tri("stone_rgb_b8957a", vs[a], vs[b], vs[c])
            continue
        min_step = 1.1 if hw in ("footway", "path", "pedestrian", "cycleway") else 2.0
        sp = [pts[0]]
        for p in pts[1:-1]:
            if math.hypot(p[0] - sp[-1][0], p[1] - sp[-1][1]) >= min_step:
                sp.append(p)
        if math.hypot(pts[-1][0] - sp[-1][0], pts[-1][1] - sp[-1][1]) >= 0.2:
            sp.append(pts[-1])
        if len(sp) < 2:
            continue
        if any(k in tags.get("surface", "") for k in ("paving", "sett", "stone", "brick")):
            mat, y = "stone_rgb_b8957a", 0.105
        add_ribbon(flat, sp, half_w, y, mat)
        if hw in ("primary", "secondary"):
            add_ribbon(flat, sp, 0.14, y + 0.012, "stone_rgb_d4aa3c_lod_")

    # 4. Buildings (ways and multipolygon relations).
    footprints: list[tuple] = []  # name, ring, cx, cz, height
    building_defs = []  # (tags, id, outer ring pts, hole ring pts list)
    for e in ways.values():
        tags = e.get("tags", {})
        if "building" in tags and tags.get("building") not in ("roof", "no") and tags.get("layer", "0")[:1] != "-":
            building_defs.append((tags, f"w{e['id']}", way_pts(e), []))
    folsom_outer = None
    for e in els:
        if e["type"] != "relation":
            continue
        tags = e.get("tags", {})
        if "building" not in tags:
            continue
        outer = [ways[m["ref"]]["nodes"] for m in e["members"] if m["type"] == "way" and m["role"] in ("outer", "") and m["ref"] in ways]
        inner = [ways[m["ref"]]["nodes"] for m in e["members"] if m["type"] == "way" and m["role"] == "inner" and m["ref"] in ways]
        orings = [[xz(n) for n in r if n in nodes] for r in assemble_rings(outer)]
        irings = [[xz(n) for n in r if n in nodes] for r in assemble_rings(inner)]
        if "folsom field" in tags.get("name", "").lower():
            folsom_outer = max(orings, key=lambda r: abs(ring_area(r))) if orings else None
            continue
        for o in orings:
            hs = [h for h in irings if h and point_in_ring(h[0][0], h[0][1], o)]
            building_defs.append((tags, f"r{e['id']}", o, hs))

    if lidar:
        terrain = Terrain.from_lidar(lidar, gx0, gz0, gx1, gz1, lowered_rings=[folsom_outer] if folsom_outer else ())
        CAMPUS_GROUND_ELEV_M = terrain.e0
    else:
        terrain = Terrain.flat(gx0, gz0, gx1, gz1)
    hs_all = [h for row in terrain.H for h in row]
    print(f"Terrain: {terrain.cols} x {terrain.rows} nodes at {TERRAIN_CELL:.0f} m, "
          f"y {min(hs_all):.1f}..{max(hs_all):.1f} m relative to Norlin Quad ({terrain.e0:.1f} m)")
    terrain.build_mesh(mb)
    terrain.drape(flat, mb)
    del flat

    b_count = 0
    named_centroids: dict[str, tuple[float, float, list]] = {}
    for tags, bid, opts, holes in building_defs:
      v0 = len(mb.verts)
      ring = None
      try:
            ring = simplify_ring(opts, min_edge=0.9)
            if len(ring) < 3 or abs(ring_area(ring)) < 6.0:
                continue
            holes = [simplify_ring(h, min_edge=0.9) for h in holes]
            holes = [h for h in holes if len(h) >= 3]
            cx = sum(p[0] for p in ring) / len(ring)
            cz = sum(p[1] for p in ring) / len(ring)
            name = tags.get("name", "")
            nl = name.lower()
            tags = dict(tags, _id=bid)
            h, levels = parse_height(tags, tags.get("building", "yes"), name)
            if ring_area(ring) < 0:
                ring = list(reversed(ring))
            meas = lidar.roof(ring) if lidar else None
            if meas:
                lidar_used += 1
            ec = EC_PARTS.get(nl)
            if ec:
                h, kind = ec
                if meas:  # measured: eave for the wings, top for the towers
                    h = meas["eave"] if kind == "wing" else meas["eave"] + meas["rise"]
                seed = stable_hash(nl)
                ec_style = {"wall": CONCRETE, "trim": SANDSTONE[seed % len(SANDSTONE)], "roof": CONCRETE_ROOF,
                            "glass": "glass_rgb_2e3a46", "pitched": "0", "modern": "0"}
                lv = 4 if kind.startswith("tower") else max(2, int(h / 3.8))
                build_detailed_building(mb, ring, h, lv, ec_style, is_core=False, roof=(kind == "tower_flat"))
                if kind == "tower_shed":
                    build_shed_roof(mb, ring, h, CONCRETE_ROOF, CONCRETE, pitch=1.1, max_rise=12.0, flip=seed % 2 == 1)
                elif kind == "wing":
                    build_sawtooth_roof(mb, ring, h, TILE_ROOFS[seed % len(TILE_ROOFS)], CONCRETE, pitch=0.55,
                                        max_rise=4.5, seed=seed)
                footprints.append((name, ring, cx, cz, h))
                named_centroids.setdefault(nl, (cx, cz, ring))
                b_count += 1
                continue
            style = cu_style(tags, name, on_campus(cx, cz), h)
            if "old main" == nl:
                style = dict(style, wall=OLD_MAIN_BRICK, roof="stone_rgb_4a4648")
            tile = style.pop("tile") == "1"
            rise = None
            if meas:
                h = meas["eave"]
                levels = max(1, int(round(h / 3.8)))
                if meas["flat"]:
                    h = meas["eave"] + meas["rise"]
                    if tile:  # flat sections on campus read as light membrane behind a sandstone parapet
                        style = dict(style, roof=FLAT_ROOF)
                    tile = False
                else:
                    rise = meas["rise"]
            own_roof = tile or rise is not None  # we build the roof ourselves (measured or tile hip)
            build_detailed_building(mb, ring, h, levels, style, is_core=on_campus(cx, cz), roof=not own_roof)
            for hole in holes:
                build_courtyard_walls(mb, hole, h, style["wall"], style["trim"], style["glass"])
            if tile:
                build_tile_roof(mb, ring, holes, h, style["roof"], style["trim"], rise=rise)
            elif rise is not None and not meas["flat"]:
                # pitched but not a campus tile building (e.g. houses on the Hill): measured hip roof
                build_tile_roof(mb, ring, holes, h, style["roof"], style["trim"], rise=rise)
            if meas and meas["towers"]:
                ax = _min_rect_axes(ring)
                axes = (ax[0], ax[1]) if ax else (1.0, 0.0)
                sec_style = dict(style, roof=style["roof"] if style["roof"] != FLAT_ROOF else TILE_ROOFS[0])
                for txs, tzs, ths in meas["towers"]:
                    build_raised_section(mb, txs, tzs, ths, axes, sec_style, pitched=tile or not meas["flat"],
                                         np=lidar.np)
                h = max(h, max(float(lidar.np.percentile(t[2], 90)) for t in meas["towers"]))
            footprints.append((name, ring, cx, cz, h))
            if name:
                named_centroids.setdefault(nl, (cx, cz, ring))
            b_count += 1

            # Authored landmark details on top of their OSM footprints.
            if nl == "old main":
                build_tower(mb, cx, cz, 3.2, h + 12.0, OLD_MAIN_BRICK, "stone_rgb_3e3a3c")
            elif nl == "macky auditorium":
                # Twin towers on the footprint corners nearest Norlin Quad (origin).
                corners = sorted(ring, key=lambda p: math.hypot(p[0], p[1]))
                t1 = corners[0]
                t2 = next((p for p in corners[1:] if math.hypot(p[0] - t1[0], p[1] - t1[1]) > 18.0), corners[1])
                for (tx, tz), th in ((t1, h + 16.0), (t2, h + 9.0)):
                    ix, iz = tx + (cx - tx) * 0.12, tz + (cz - tz) * 0.12
                    build_tower(mb, ix, iz, 3.6, th, style["wall"], TILE_ROOFS[0])
            elif nl == "fiske planetarium":
                r = min(14.0, 0.33 * math.sqrt(abs(ring_area(ring))))
                build_dome(mb, cx, cz, r, h, "stone_rgb_c8ccd2")
            elif nl == "sommers-bausch observatory":
                build_dome(mb, cx, cz, 3.2, h + 0.5, "stone_rgb_d2d6dc")
      finally:
        if ring and len(mb.verts) > v0:
            terrain.place(mb, v0, terrain.base_under(ring))

    # 5. Folsom Field bowl.
    folsom_c = None
    if folsom_outer:
        pitch = None
        for e in ways.values():
            t = e.get("tags", {})
            if t.get("leisure") == "pitch" and "folsom" in t.get("name", "").lower():
                pitch = way_pts(e)
        if lidar:
            build_stadium_lidar(mb, folsom_outer, pitch, lidar, terrain)
        else:
            v0 = len(mb.verts)
            build_stadium(mb, folsom_outer, pitch)
            terrain.place(mb, v0, terrain.base_under(folsom_outer))
        src = pitch or folsom_outer
        folsom_c = ((min(p[0] for p in src) + max(p[0] for p in src)) / 2,
                    (min(p[1] for p in src) + max(p[1] for p in src)) / 2)
        footprints.append(("folsom field", folsom_outer, *folsom_c, 25.0))
        print(f"Landmark Folsom Field: ({folsom_c[0]:.1f}, {folsom_c[1]:.1f})")
        b_count += 1

    # 6. Fountains, the bison, benches, lamps, trees.
    f_count = 0
    for e in els:
        tags = e.get("tags", {})
        if tags.get("amenity") != "fountain":
            continue
        if e["type"] == "node":
            fx, fz = xz(e["id"])
        else:
            p = way_pts(e)
            if not p:
                continue
            fx, fz = sum(q[0] for q in p) / len(p), sum(q[1] for q in p) / len(p)
        v0 = len(mb.verts)
        build_fountain(mb, fx, fz, major=False)
        terrain.place(mb, v0, terrain.g(fx, fz))
        f_count += 1
    bison = None
    for e in els:
        if e["type"] == "node" and e.get("tags", {}).get("name") == "Monarch of the Plains":
            bison = xz(e["id"])
            v0 = len(mb.verts)
            build_bison(mb, bison[0], bison[1], yaw=0.6)
            terrain.place(mb, v0, terrain.g(*bison))
            print(f"Landmark Monarch of the Plains: ({bison[0]:.1f}, {bison[1]:.1f})")
    bench_count = 0
    for e in els:
        if e["type"] == "node" and e.get("tags", {}).get("amenity") == "bench":
            bx, bz = xz(e["id"])
            v0 = len(mb.verts)
            add_bench(mb, bx, bz, rot_z=(e["id"] % 2 == 0))
            terrain.place(mb, v0, terrain.g(bx, bz), sink=0.05)
            bench_count += 1
    lamp_cells: set[tuple[int, int]] = set()
    lamp_count = 0
    for e in ways.values():
        if e.get("tags", {}).get("highway") not in ("footway", "pedestrian", "path"):
            continue
        for nid in e.get("nodes", [])[::4]:
            if nid not in nodes:
                continue
            lx, lz = xz(nid)
            if not on_campus(lx, lz):
                continue
            cell = (int(lx // 48.0), int(lz // 48.0))
            if cell in lamp_cells:
                continue
            lamp_cells.add(cell)
            v0 = len(mb.verts)
            add_streetlamp(mb, lx + 1.6, lz + 1.6)
            terrain.place(mb, v0, terrain.g(lx + 1.6, lz + 1.6))
            lamp_count += 1
    tree_cells: set[tuple[int, int]] = set()
    tree_pts: list[tuple[float, float]] = []
    t_count = 0
    for e in els:
        if e["type"] == "node" and e.get("tags", {}).get("natural") == "tree":
            tx, tz = xz(e["id"])
            cell = (int(tx // 3.5), int(tz // 3.5))
            if cell in tree_cells:
                continue
            tree_cells.add(cell)
            v0 = len(mb.verts)
            add_cu_tree(mb, tx, tz, e["id"])
            terrain.place(mb, v0, terrain.g(tx, tz))
            tree_pts.append((tx, tz))
            t_count += 1

    # Header + write.
    nv, nt = write_obj(mb, OUT_OBJ, data)
    size_mb = OUT_OBJ.stat().st_size / (1024 * 1024)
    print(f"Built {OUT_OBJ.relative_to(ROOT)}: {b_count} buildings, {f_count} fountains, {bench_count} benches, "
          f"{lamp_count} lamps, {t_count} trees")
    print(f"Geometry: {nv:,} vertices, {nt:,} triangles ({size_mb:.2f} MiB); LiDAR roofs for {lidar_used} buildings")
    if nv > MAX_OBJ_ITEMS or nt > MAX_OBJ_ITEMS or OUT_OBJ.stat().st_size > MAX_OBJ_BYTES:
        print("ERROR: exceeds mesh.h OBJ_ITEMS/OBJ_BYTES loader limits", file=sys.stderr)
        return 1

    # 7. Scene sidecar: spawn, warps, skyline.
    def open_spot(tx, tz, prefer_r=(28.0, 40.0, 55.0, 75.0, 100.0), prefer_ang=None):
        """Nearest open-air point around (tx, tz), clear of footprints and trees; faces the target.
        prefer_ang (radians, 0 = east, pi/2 = north) orders the search toward that side."""
        near = [f for f in footprints if abs(f[2] - tx) < 260 and abs(f[3] - tz) < 260]
        trees_near = [t for t in tree_pts if abs(t[0] - tx) < 260 and abs(t[1] - tz) < 260]
        angs = [math.tau * k / 24 + 0.3 for k in range(24)]
        if prefer_ang is not None:
            angs.sort(key=lambda a: abs(math.remainder(a - prefer_ang, math.tau)))
        for r in prefer_r:
            for a in angs:
                px, pz = tx + r * math.cos(a), tz + r * math.sin(a)
                if any(point_in_ring(px, pz, f[1]) for f in near):
                    continue
                # keep a 3 m clearance
                if any(point_in_ring(px + dx, pz + dz, f[1]) for f in near
                       for dx, dz in ((3, 0), (-3, 0), (0, 3), (0, -3))):
                    continue
                if any(math.hypot(px - t[0], pz - t[1]) < 4.5 for t in trees_near):
                    continue
                # no tree blocking the first 40 m of the view toward the target
                vx, vz = tx - px, tz - pz
                vl = math.hypot(vx, vz) or 1.0
                vx, vz = vx / vl, vz / vl
                if any(0.0 < (t[0] - px) * vx + (t[1] - pz) * vz < 40.0 and
                       abs(-(t[0] - px) * vz + (t[1] - pz) * vx) < 4.0 for t in trees_near):
                    continue
                yaw = math.atan2(-(tx - px), (tz - pz))
                return px, pz, yaw
        return tx, tz, 0.0

    def centroid(key):
        v = named_centroids.get(key)
        return (v[0], v[1]) if v else None

    flat1 = latlon_to_xz(FLATIRONS[0][0], FLATIRONS[0][1], lat0, lon0)

    def obstruction(px, pz):
        """Steepest building elevation angle (tan) on the sightline from (px, pz) to the First Flatiron."""
        dx, dz = flat1[0] - px, flat1[1] - pz
        L = math.hypot(dx, dz)
        ux, uz = dx / L, dz / L
        near = [(f, fbase[k]) for k, f in enumerate(footprints) if math.hypot(f[2] - px, f[3] - pz) < 900]
        eye = terrain.g(px, pz) + 1.75
        worst = 0.0
        for k in range(1, 200):
            t = k * 4.0
            qx, qz = px + ux * t, pz + uz * t
            for f, fb in near:
                if abs(f[2] - qx) < 120 and abs(f[3] - qz) < 120 and point_in_ring(qx, qz, f[1]):
                    worst = max(worst, (fb + f[4] - eye) / t)
        return worst

    fbase = [terrain.base_under(f[1]) for f in footprints]
    quad_ring = [xz(n) for n in quad["nodes"][:-1] if n in nodes]
    qx0, qx1 = min(p[0] for p in quad_ring), max(p[0] for p in quad_ring)
    qz0, qz1 = min(p[1] for p in quad_ring), max(p[1] for p in quad_ring)
    best = (obstruction(0.0, 0.0), 0.0, 0.0)
    x = qx0
    while x <= qx1:
        z = qz0
        while z <= qz1:
            if point_in_ring(x, z, quad_ring) and not any(point_in_ring(x, z, f[1]) for f in footprints if abs(f[2] - x) < 150 and abs(f[3] - z) < 150):
                o = obstruction(x, z)
                if o < best[0] - 1e-3:
                    best = (o, x, z)
            z += 8.0
        x += 8.0
    sx0, sz0 = best[1], best[2]
    spawn_yaw = math.atan2(-(flat1[0] - sx0), (flat1[1] - sz0))
    print(f"Spawn: ({sx0:.0f}, {sz0:.0f}) sightline obstruction tan={best[0]:.3f}")
    landmarks = [("5", "Norlin Quad", (0.0, 0.0), (sx0, sz0, spawn_yaw))]
    for key, label, target in (
        ("6", "Old Main", centroid("old main")),
        ("7", "Folsom Field", folsom_c),
        ("8", "UMC", centroid("university memorial center")),
        ("9", "Engineering Ctr", centroid("office tower") or centroid("mechanical wing")),
        ("0", "Farrand Field", None),
    ):
        if key == "0":
            ff = next((way_pts(e) for e in ways.values() if e.get("tags", {}).get("name") == "Farrand Field"), None)
            if ff:
                fx, fz = sum(p[0] for p in ff) / len(ff), sum(p[1] for p in ff) / len(ff)
                landmarks.append((key, label, (fx, fz), (fx, fz, spawn_yaw)))
            continue
        if target is None:
            continue
        if key == "7":  # stand on the turf at midfield, looking down the field toward the Flatirons
            landmarks.append((key, label, target, (target[0], target[1], spawn_yaw)))
            continue
        if key == "9":  # the classic view: from the north side, looking south at the towers
            px, pz, yaw = open_spot(*target, prefer_r=(140.0, 155.0, 170.0, 185.0), prefer_ang=math.pi / 2)
        else:
            px, pz, yaw = open_spot(*target)
        landmarks.append((key, label, target, (px, pz, yaw)))

    with open(OUT_SCENE, "w") as f:
        f.write("# ttybuffs scene sidecar (generated by tools/build_cuboulder.py)\n")
        f.write("# Map data (c) OpenStreetMap contributors, ODbL. Skyline is approximate and hand-placed.\n")
        f.write("name CU Boulder\n")
        f.write(f"spawn {sx0:.2f} {terrain.g(sx0, sz0) + 1.75:.2f} {sz0:.2f} {spawn_yaw:.4f} 0.10\n")
        # Walkable ground for the server: the terrain mesh's node grid (world y, metres).
        for tl in terrain.sidecar_lines():
            f.write(tl + "\n")
        for key, label, (lx, lz), (tx, tz, yaw) in landmarks:
            f.write(f"landmark {key} {lx:.1f} {lz:.1f} {tx:.1f} {tz:.1f} {yaw:.4f} 0.08 {label}\n")
            print(f"Warp [{key}] {label}: pin ({lx:.0f}, {lz:.0f}) -> stand ({tx:.0f}, {tz:.0f})")
        for (r, gcol, b), lines in build_skyline(lat0, lon0):
            f.write(f"layer {r} {gcol} {b}\n")
            for line in lines:
                f.write("line\n")
                for x, z, hh in line:
                    f.write(f"p {x:.0f} {z:.0f} {hh:.0f}\n")
    print(f"Wrote {OUT_SCENE.relative_to(ROOT)}")
    return 0


def add_cu_tree(mb: MeshBuilder, x: float, z: float, seed: int) -> None:
    """Boulder street trees: green canopies with the odd golden cottonwood/ash."""
    trunk = "stone_rgb_6c4d36_lod_"
    pal = ["foliage_rgb_3c7a32", "foliage_rgb_4a8a3c", "foliage_rgb_2f6a2e", "foliage_rgb_5a9440", "foliage_rgb_c9a032"]
    fmat = pal[4] if seed % 11 == 0 else pal[seed % 4]
    h = 6.0 + (seed % 50) * 0.09
    r = 2.0 + (seed % 30) * 0.05
    mb.add_cylinder(trunk, x, 0.0, z, 0.22, 0.14, h * 0.45, segs=4, cap_top=False)
    mb.add_cylinder(fmat, x, h * 0.36, z, r, r * 0.72, h * 0.74, segs=5, cap_top=False)
    mb.add_cylinder(fmat, x, h * 0.74, z, r * 0.72, 0.15, h, segs=5, cap_top=False)


def write_obj(mb: MeshBuilder, path: Path, data: dict) -> tuple[int, int]:
    path.parent.mkdir(parents=True, exist_ok=True)
    n_tris = sum(len(t) for t in mb.tris_by_mat.values())
    # Weld vertices that round to the same centimetre (walls, roofs and ribbons share corners).
    remap: list[int] = [0] * (len(mb.verts) + 1)
    index: dict[tuple[str, str, str], int] = {}
    out_verts: list[tuple[str, str, str]] = []
    for i, (x, y, z) in enumerate(mb.verts, start=1):
        key = (f"{x:.2f}", f"{y:.2f}", f"{z:.2f}")
        j = index.get(key)
        if j is None:
            out_verts.append(key)
            j = index[key] = len(out_verts)
        remap[i] = j
    with open(path, "w") as f:
        f.write("# CU Boulder main campus (1:1 metres). Map data (c) OpenStreetMap contributors, ODbL-1.0.\n")
        for x, y, z in out_verts:
            f.write(f"v {x} {y} {z}\n")
        for mat, tris in mb.tris_by_mat.items():
            f.write(f"usemtl {mat}\n")
            for a, b, c in tris:
                ra, rb, rc = remap[a], remap[b], remap[c]
                if ra != rb and rb != rc and ra != rc:
                    f.write(f"f {ra} {rb} {rc}\n")
    return len(out_verts), n_tris


if __name__ == "__main__":
    raise SystemExit(main())
