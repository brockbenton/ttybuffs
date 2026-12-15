"""Shared mesh-building helpers from the upstream ttyworld campus bake.

MeshBuilder, OSM height parsing, polygon utilities, and generic props
(detailed buildings, path ribbons, benches, lamps, fountains). Imported by
tools/build_cuboulder.py.
"""

from __future__ import annotations

import hashlib
import math

R_EARTH = 6378137.0


def latlon_to_xz(lat: float, lon: float, lat0: float, lon0: float) -> tuple[float, float]:
    cos0 = math.cos(math.radians(lat0))
    x = math.radians(lon - lon0) * R_EARTH * cos0
    z = math.radians(lat - lat0) * R_EARTH
    return x, z


class MeshBuilder:
    def __init__(self) -> None:
        self.verts: list[tuple[float, float, float]] = []
        self.tris_by_mat: dict[str, list[tuple[int, int, int]]] = {}

    def add_v(self, x: float, y: float, z: float) -> int:
        self.verts.append((x, y, z))
        return len(self.verts)  # 1-based OBJ index

    def add_tri(self, mat: str, a: int, b: int, c: int) -> None:
        self.tris_by_mat.setdefault(mat, []).append((a, b, c))

    def add_quad(self, mat: str, a: int, b: int, c: int, d: int) -> None:
        lst = self.tris_by_mat.setdefault(mat, [])
        lst.append((a, b, c))
        lst.append((a, c, d))

    def add_box(self, mat: str, x0: float, y0: float, z0: float,
                x1: float, y1: float, z1: float, bottom: bool = False) -> None:
        v = [
            self.add_v(x0, y0, z0), self.add_v(x1, y0, z0),
            self.add_v(x1, y0, z1), self.add_v(x0, y0, z1),
            self.add_v(x0, y1, z0), self.add_v(x1, y1, z0),
            self.add_v(x1, y1, z1), self.add_v(x0, y1, z1),
        ]
        self.add_quad(mat, v[0], v[1], v[5], v[4])
        self.add_quad(mat, v[1], v[2], v[6], v[5])
        self.add_quad(mat, v[2], v[3], v[7], v[6])
        self.add_quad(mat, v[3], v[0], v[4], v[7])
        self.add_quad(mat, v[4], v[5], v[6], v[7])
        if bottom:
            self.add_quad(mat, v[3], v[2], v[1], v[0])

    def add_cylinder(self, mat: str, cx: float, y0: float, cz: float,
                     r0: float, r1: float, y1: float, segs: int = 12, cap_top: bool = True) -> None:
        bot = []
        top = []
        for i in range(segs):
            ang = (math.tau * i) / segs
            ca, sa = math.cos(ang), math.sin(ang)
            bot.append(self.add_v(cx + ca * r0, y0, cz + sa * r0))
            top.append(self.add_v(cx + ca * r1, y1, cz + sa * r1))
        for i in range(segs):
            j = (i + 1) % segs
            self.add_quad(mat, bot[i], bot[j], top[j], top[i])
        if cap_top and r1 > 0.01:
            tc = self.add_v(cx, y1, cz)
            for i in range(segs):
                j = (i + 1) % segs
                self.add_tri(mat, tc, top[i], top[j])



def poly_signed_area(pts: list[tuple[float, float]]) -> float:
    s = 0.0
    n = len(pts)
    for i in range(n):
        x0, z0 = pts[i]
        x1, z1 = pts[(i + 1) % n]
        s += x0 * z1 - x1 * z0
    return 0.5 * s


def ear_clip_triangulate(pts: list[tuple[float, float]]) -> list[tuple[int, int, int]]:
    """Simple, robust ear-clipping triangulation for 2D simple polygons (returns index triples)."""
    n = len(pts)
    if n < 3:
        return []
    if n == 3:
        return [(0, 1, 2)]
    idxs = list(range(n))
    if poly_signed_area(pts) < 0:
        idxs.reverse()

    def cross2(o: tuple[float, float], a: tuple[float, float], b: tuple[float, float]) -> float:
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])

    def in_tri(p: tuple[float, float], a: tuple[float, float],
               b: tuple[float, float], c: tuple[float, float]) -> bool:
        c1 = cross2(a, b, p)
        c2 = cross2(b, c, p)
        c3 = cross2(c, a, p)
        return c1 >= -1e-7 and c2 >= -1e-7 and c3 >= -1e-7

    tris: list[tuple[int, int, int]] = []
    guard = n * n + 10
    while len(idxs) > 3 and guard > 0:
        guard -= 1
        m = len(idxs)
        clipped = False
        for i in range(m):
            ia, ib, ic = idxs[(i - 1) % m], idxs[i], idxs[(i + 1) % m]
            a, b, c = pts[ia], pts[ib], pts[ic]
            if cross2(a, b, c) <= 1e-6:
                continue
            ok = True
            for j in range(m):
                ij = idxs[j]
                if ij in (ia, ib, ic):
                    continue
                if in_tri(pts[ij], a, b, c):
                    ok = False
                    break
            if ok:
                tris.append((ia, ib, ic))
                idxs.pop(i)
                clipped = True
                break
        if not clipped:
            # Fallback fan for slightly self-intersecting OSM footprints
            for k in range(1, len(idxs) - 1):
                tris.append((idxs[0], idxs[k], idxs[k + 1]))
            return tris
    if len(idxs) == 3:
        tris.append((idxs[0], idxs[1], idxs[2]))
    return tris


def simplify_ring(pts: list[tuple[float, float]], min_edge: float = 0.6) -> list[tuple[float, float]]:
    if len(pts) > 1 and math.hypot(pts[0][0] - pts[-1][0], pts[0][1] - pts[-1][1]) < 1e-4:
        pts = pts[:-1]
    out: list[tuple[float, float]] = []
    for p in pts:
        if not out or math.hypot(p[0] - out[-1][0], p[1] - out[-1][1]) >= min_edge:
            out.append(p)
    if len(out) > 2 and math.hypot(out[0][0] - out[-1][0], out[0][1] - out[-1][1]) < min_edge:
        out.pop()
    return out


def stable_hash(s: str) -> int:
    return int(hashlib.md5(s.encode("utf-8")).hexdigest()[:8], 16)


def parse_height(tags: dict[str, str], btype: str, name: str) -> tuple[float, int]:
    h = None
    if "height" in tags:
        try:
            raw = tags["height"].strip().lower().replace("m", "").replace("ft", "").strip()
            h = float(raw.split()[0])
            if "ft" in tags["height"].lower():
                h *= 0.3048
        except ValueError:
            pass
    levels = None
    if "building:levels" in tags:
        try:
            levels = max(1, int(round(float(tags["building:levels"].split(";")[0]))))
        except ValueError:
            pass
    if h is None and levels is not None:
        h = levels * 3.7
    if h is None:
        nl = name.lower()
        if "stadium" in nl or btype == "stadium":
            h = 24.0
        elif "arena" in nl or "mackey" in nl:
            h = 28.0
        elif btype in ("university", "college", "school", "public"):
            h = 14.8
        elif btype in ("apartments", "dormitory", "hotel"):
            h = 16.0
        elif btype in ("commercial", "retail"):
            h = 9.5
        elif btype in ("garage", "shed", "roof"):
            h = 4.2
        elif btype in ("house", "detached", "semidetached_house", "residential"):
            h = 7.2
        else:
            h = 10.5
    h = max(3.5, min(65.0, h))
    if levels is None:
        levels = max(1, int(round(h / 3.7)))
    return h, levels


def build_fountain(mb: MeshBuilder, cx: float, cz: float, major: bool = True) -> None:
    """Sculpted fountain: stepped basin with arcing jets (major=True adds the tall centre monolith)."""
    brick = "stone_rgb_a85844"
    lime = "stone_rgb_dfd4c0"
    conc = "stone_rgb_b2aca2"
    conc_d = "stone_rgb_8a847c"
    bronze = "stone_rgb_6c5e4a"
    water = "water_rgb_2e86be"
    water_hi = "water_rgb_62bce8"
    foam = "water_rgb_b8ecff"

    if major:
        # Major fountain: stepped brick/limestone amphitheater + 4-pier concrete monolith + arcing jets
        mb.add_cylinder(brick, cx, 0.0, cz, 12.2, 12.0, 0.14, segs=24)
        mb.add_cylinder(lime, cx, 0.14, cz, 10.6, 10.4, 0.34, segs=24)
        mb.add_cylinder(lime, cx, 0.34, cz, 9.0, 8.8, 0.62, segs=24)
        # Recessed turquoise water pool + sparkling foam rings
        mb.add_cylinder(water, cx, 0.20, cz, 8.4, 8.4, 0.56, segs=24)
        mb.add_cylinder(water_hi, cx, 0.56, cz, 4.6, 4.6, 0.59, segs=20)
        mb.add_cylinder(foam, cx, 0.59, cz, 2.7, 2.7, 0.62, segs=16)

        # Iconic 4-pier brutalist concrete monolith with water cascading down the sides
        mb.add_cylinder(conc_d, cx, 0.56, cz, 2.5, 2.1, 1.8, segs=16)
        for k in range(4):
            ang = k * (math.pi * 0.5) + math.pi * 0.25
            px = cx + math.cos(ang) * 1.15
            pz = cz + math.sin(ang) * 1.15
            mb.add_cylinder(conc, px, 1.4, pz, 0.68, 0.34, 8.2, segs=8)
            # Cascading water curtain between piers
            ang2 = ang + math.pi * 0.25
            wx = cx + math.cos(ang2) * 1.1
            wz = cz + math.sin(ang2) * 1.1
            mb.add_cylinder(water_hi, wx, 0.62, wz, 0.42, 0.22, 6.8, segs=6)

        # 8 Parabolic arcing outer water jets + tall frothy central spray plume
        for k in range(8):
            ang = (math.tau * k) / 8.0
            ca, sa = math.cos(ang), math.sin(ang)
            for s in range(5):
                t0 = s / 5.0
                t1 = (s + 1) / 5.0
                r0_j = 5.6 - t0 * 3.8
                r1_j = 5.6 - t1 * 3.8
                y0_j = 0.62 + 4.4 * math.sin(t0 * math.pi)
                y1_j = 0.62 + 4.4 * math.sin(t1 * math.pi)
                x0_j, z0_j = cx + ca * r0_j, cz + sa * r0_j
                x1_j, z1_j = cx + ca * r1_j, cz + sa * r1_j
                nx, nz = -sa * 0.14, ca * 0.14
                v0 = mb.add_v(x0_j - nx, y0_j, z0_j - nz)
                v1 = mb.add_v(x0_j + nx, y0_j, z0_j + nz)
                v2 = mb.add_v(x1_j + nx, y1_j, z1_j + nz)
                v3 = mb.add_v(x1_j - nx, y1_j, z1_j - nz)
                mb.add_quad((foam if s >= 2 else water_hi) + "_lod_", v0, v1, v2, v3)
        mb.add_cylinder(water_hi, cx, 7.6, cz, 0.65, 0.38, 10.6, segs=10)
        mb.add_cylinder(foam, cx, 10.2, cz, 0.85, 0.22, 12.6, segs=10)
    else:
        # Loeb / Campus Plaza Fountain: stepped limestone rim + tiered bronze bowls + arcing spray
        mb.add_cylinder(lime, cx, 0.0, cz, 5.4, 5.2, 0.28, segs=16)
        mb.add_cylinder(lime, cx, 0.28, cz, 4.7, 4.5, 0.62, segs=16)
        mb.add_cylinder(water, cx, 0.25, cz, 4.2, 4.2, 0.56, segs=16)
        mb.add_cylinder(foam, cx, 0.56, cz, 1.9, 1.9, 0.59, segs=12)
        mb.add_cylinder(bronze, cx, 0.56, cz, 0.85, 0.55, 2.0, segs=10)
        mb.add_cylinder(lime, cx, 1.85, cz, 1.85, 2.05, 2.25, segs=14)
        mb.add_cylinder(water_hi, cx, 2.22, cz, 1.75, 1.75, 2.28, segs=14)
        mb.add_cylinder(bronze, cx, 2.25, cz, 0.45, 0.28, 3.4, segs=10)
        mb.add_cylinder(water_hi, cx, 3.3, cz, 0.42, 0.24, 5.2, segs=8)
        mb.add_cylinder(foam, cx, 4.9, cz, 0.58, 0.14, 6.2, segs=8)
        for k in range(6):
            ang = (math.tau * k) / 6.0
            ca, sa = math.cos(ang), math.sin(ang)
            for s in range(4):
                t0, t1 = s / 4.0, (s + 1) / 4.0
                r0_j, r1_j = 3.2 - t0 * 2.0, 3.2 - t1 * 2.0
                y0_j = 0.58 + 2.4 * math.sin(t0 * math.pi)
                y1_j = 0.58 + 2.4 * math.sin(t1 * math.pi)
                x0_j, z0_j = cx + ca * r0_j, cz + sa * r0_j
                x1_j, z1_j = cx + ca * r1_j, cz + sa * r1_j
                nx, nz = -sa * 0.10, ca * 0.10
                v0 = mb.add_v(x0_j - nx, y0_j, z0_j - nz)
                v1 = mb.add_v(x0_j + nx, y0_j, z0_j + nz)
                v2 = mb.add_v(x1_j + nx, y1_j, z1_j + nz)
                v3 = mb.add_v(x1_j - nx, y1_j, z1_j - nz)
                mb.add_quad((foam if s >= 2 else water_hi) + "_lod_", v0, v1, v2, v3)


def build_detailed_building(mb: MeshBuilder, ring: list[tuple[float, float]],
                            h: float, levels: int, style: dict[str, str],
                            is_core: bool, roof: bool = True) -> None:
    """Extrude a real OSM footprint with limestone plinth, cornice, windows, and roof."""
    n = len(ring)
    if n < 3:
        return
    # Ensure CCW winding so outward normals are consistent
    if poly_signed_area(ring) < 0:
        ring = list(reversed(ring))

    wall_mat = style["wall"]
    trim_mat = style["trim"]
    roof_mat = style["roof"]
    glass_mat = style["glass"]
    awning_mat = style.get("awning")
    pitched = (style.get("pitched") == "1")
    modern = (style.get("modern") == "1")

    plinth_h = min(1.0, h * 0.16)
    cornice_y0 = max(plinth_h + 0.5, h - 0.55)

    # 1. Main exterior walls (lower limestone plinth + upper facade)
    v_bot = [mb.add_v(x, 0.0, z) for x, z in ring]
    v_pl = [mb.add_v(x, plinth_h, z) for x, z in ring]
    v_top = [mb.add_v(x, h, z) for x, z in ring]
    for i in range(n):
        j = (i + 1) % n
        mb.add_quad(trim_mat, v_bot[i], v_bot[j], v_pl[j], v_pl[i])
        mb.add_quad(wall_mat, v_pl[i], v_pl[j], v_top[j], v_top[i])

    # 2. Architectural facade detail on every wall >= 3.8m wide (windows + belt courses + awnings)
    # Keep detail rich across core campus & Chauncey while capping tiny shed walls
    win_spacing = 3.4 if is_core else 4.6
    max_floors_win = min(levels, 14 if modern else 6)
    floor_h = (h - plinth_h - 0.6) / max(1, max_floors_win)

    for i in range(n):
        j = (i + 1) % n
        x0, z0 = ring[i]
        x1, z1 = ring[j]
        dx, dz = x1 - x0, z1 - z0
        elen = math.hypot(dx, dz)
        if elen < 3.6:
            continue
        # Outward normal (for CCW polygon in XZ plane, outward is (+dz, -dx) / len)
        nx, nz = dz / elen, -dx / elen
        ux, uz = dx / elen, dz / elen

        # Roof cornice band slightly proud of wall
        off_c = 0.22
        c0 = mb.add_v(x0 + nx * off_c, cornice_y0, z0 + nz * off_c)
        c1 = mb.add_v(x1 + nx * off_c, cornice_y0, z1 + nz * off_c)
        c2 = mb.add_v(x1 + nx * off_c, h + 0.18, z1 + nz * off_c)
        c3 = mb.add_v(x0 + nx * off_c, h + 0.18, z0 + nz * off_c)
        mb.add_quad(trim_mat + "_lod_", c0, c1, c2, c3)

        # Chauncey storefront awning on ground floor
        if awning_mat and elen >= 4.5:
            ay0, ay1 = 2.8, 3.55
            a0 = mb.add_v(x0 + ux * 0.4 + nx * 0.12, ay1, z0 + uz * 0.4 + nz * 0.12)
            a1 = mb.add_v(x1 - ux * 0.4 + nx * 0.12, ay1, z1 - uz * 0.4 + nz * 0.12)
            a2 = mb.add_v(x1 - ux * 0.4 + nx * 1.15, ay0, z1 - uz * 0.4 + nz * 1.15)
            a3 = mb.add_v(x0 + ux * 0.4 + nx * 1.15, ay0, z0 + uz * 0.4 + nz * 1.15)
            mb.add_quad(awning_mat + "_lod_", a0, a1, a2, a3)

        # Horizontal limestone belt course on multi-story buildings
        if max_floors_win >= 2 and elen >= 6.0:
            by = plinth_h + floor_h
            b0 = mb.add_v(x0 + nx * 0.14, by - 0.16, z0 + nz * 0.14)
            b1 = mb.add_v(x1 + nx * 0.14, by - 0.16, z1 + nz * 0.14)
            b2 = mb.add_v(x1 + nx * 0.14, by + 0.16, z1 + nz * 0.14)
            b3 = mb.add_v(x0 + nx * 0.14, by + 0.16, z0 + nz * 0.14)
            mb.add_quad(trim_mat + "_lod_", b0, b1, b2, b3)

        # Ground-floor grand limestone entry portico on core academic/campus buildings
        if is_core and h >= 9.0 and elen >= 16.0 and i == 0:
            s_mid = elen * 0.5
            ew = min(3.4, elen * 0.22)
            eh = min(3.6, plinth_h + floor_h * 0.95)
            d0 = mb.add_v(x0 + ux * (s_mid - ew * 0.5) + nx * 0.14, 0.12, z0 + uz * (s_mid - ew * 0.5) + nz * 0.14)
            d1 = mb.add_v(x0 + ux * (s_mid + ew * 0.5) + nx * 0.14, 0.12, z0 + uz * (s_mid + ew * 0.5) + nz * 0.14)
            d2 = mb.add_v(x0 + ux * (s_mid + ew * 0.5) + nx * 0.14, eh, z0 + uz * (s_mid + ew * 0.5) + nz * 0.14)
            d3 = mb.add_v(x0 + ux * (s_mid - ew * 0.5) + nx * 0.14, eh, z0 + uz * (s_mid - ew * 0.5) + nz * 0.14)
            mb.add_quad("glass_rgb_263a4e_lod_", d0, d1, d2, d3)
            # Projecting limestone entrance canopy lintel
            e0 = mb.add_v(x0 + ux * (s_mid - ew * 0.65) + nx * 0.10, eh, z0 + uz * (s_mid - ew * 0.65) + nz * 0.10)
            e1 = mb.add_v(x0 + ux * (s_mid + ew * 0.65) + nx * 0.10, eh, z0 + uz * (s_mid + ew * 0.65) + nz * 0.10)
            e2 = mb.add_v(x0 + ux * (s_mid + ew * 0.65) + nx * 1.15, eh + 0.35, z0 + uz * (s_mid + ew * 0.65) + nz * 1.15)
            e3 = mb.add_v(x0 + ux * (s_mid - ew * 0.65) + nx * 1.15, eh + 0.35, z0 + uz * (s_mid - ew * 0.65) + nz * 1.15)
            mb.add_quad(trim_mat + "_lod_", e0, e1, e2, e3)

        # Framed glass windows (continuous ribbon windows on modern glass buildings, punched bays on brick)
        if modern:
            for fl in range(max_floors_win):
                wy0 = plinth_h + fl * floor_h + floor_h * 0.18
                wy1 = plinth_h + fl * floor_h + floor_h * 0.80
                if wy1 >= cornice_y0:
                    continue
                off_w = 0.08
                w0 = mb.add_v(x0 + ux * 0.5 + nx * off_w, wy0, z0 + uz * 0.5 + nz * off_w)
                w1 = mb.add_v(x1 - ux * 0.5 + nx * off_w, wy0, z1 - uz * 0.5 + nz * off_w)
                w2 = mb.add_v(x1 - ux * 0.5 + nx * off_w, wy1, z1 - uz * 0.5 + nz * off_w)
                w3 = mb.add_v(x0 + ux * 0.5 + nx * off_w, wy1, z0 + uz * 0.5 + nz * off_w)
                mb.add_quad(glass_mat + "_lod_", w0, w1, w2, w3)
        else:
            n_win = min(14, int((elen - 1.4) // win_spacing))
            if n_win >= 1:
                step = (elen - 1.2) / n_win
                win_w = min(1.55, step * 0.52)
                for fl in range(max_floors_win):
                    wy0 = plinth_h + fl * floor_h + floor_h * 0.24
                    wy1 = plinth_h + fl * floor_h + floor_h * 0.76
                    if wy1 >= cornice_y0 - 0.1:
                        continue
                    off_w = 0.08
                    # Subtle continuous limestone window sill band on core academic buildings
                    if is_core and elen >= 10.0 and fl >= 1:
                        sl0 = mb.add_v(x0 + ux * 0.4 + nx * 0.13, wy0 - 0.14, z0 + uz * 0.4 + nz * 0.13)
                        sl1 = mb.add_v(x1 - ux * 0.4 + nx * 0.13, wy0 - 0.14, z1 - uz * 0.4 + nz * 0.13)
                        sl2 = mb.add_v(x1 - ux * 0.4 + nx * 0.13, wy0, z1 - uz * 0.4 + nz * 0.13)
                        sl3 = mb.add_v(x0 + ux * 0.4 + nx * 0.13, wy0, z0 + uz * 0.4 + nz * 0.13)
                        mb.add_quad(trim_mat + "_lod_", sl0, sl1, sl2, sl3)
                    for wi in range(n_win):
                        s_mid = 0.6 + (wi + 0.5) * step
                        s0 = s_mid - win_w * 0.5
                        s1 = s_mid + win_w * 0.5
                        w0 = mb.add_v(x0 + ux * s0 + nx * off_w, wy0, z0 + uz * s0 + nz * off_w)
                        w1 = mb.add_v(x0 + ux * s1 + nx * off_w, wy0, z0 + uz * s1 + nz * off_w)
                        w2 = mb.add_v(x0 + ux * s1 + nx * off_w, wy1, z0 + uz * s1 + nz * off_w)
                        w3 = mb.add_v(x0 + ux * s0 + nx * off_w, wy1, z0 + uz * s0 + nz * off_w)
                        mb.add_quad(glass_mat + "_lod_", w0, w1, w2, w3)

    # 3. Roof (pitched pyramid/hipped roof on classic buildings, or flat roof + rooftop penthouse)
    if not roof:
        return
    cx = sum(p[0] for p in ring) / n
    cz = sum(p[1] for p in ring) / n
    if pitched and n <= 10:
        peak_h = h + min(4.2, max(1.6, math.sqrt(abs(poly_signed_area(ring))) * 0.14))
        vc = mb.add_v(cx, peak_h, cz)
        for i in range(n):
            j = (i + 1) % n
            mb.add_tri(roof_mat, v_top[i], v_top[j], vc)
    else:
        roof_tris = ear_clip_triangulate(ring)
        for a, b, c in roof_tris:
            mb.add_tri(roof_mat, v_top[a], v_top[b], v_top[c])
        # Mechanical penthouse on large flat-roofed campus/Chauncey buildings
        area = abs(poly_signed_area(ring))
        if area > 450.0 and h >= 10.0:
            pr = min(5.5, math.sqrt(area) * 0.14)
            mb.add_box(trim_mat + "_lod_", cx - pr, h, cz - pr * 0.7, cx + pr, h + 2.6, cz + pr * 0.7)


def add_ribbon(mb: MeshBuilder, pts: list[tuple[float, float]], half_w: float, y: float, mat: str) -> None:
    """Continuous miter-joined ribbon so curving walkways (e.g. Lawson -> 3rd St -> Bell Tower) have zero gaps."""
    if len(pts) < 2:
        return
    # Compute smooth averaged perpendicular normal at each vertex
    n = len(pts)
    left_v: list[int] = []
    right_v: list[int] = []
    for i in range(n):
        nx_acc, nz_acc = 0.0, 0.0
        if i > 0:
            dx, dz = pts[i][0] - pts[i - 1][0], pts[i][1] - pts[i - 1][1]
            d = math.hypot(dx, dz)
            if d > 1e-4:
                nx_acc += -dz / d
                nz_acc += dx / d
        if i + 1 < n:
            dx, dz = pts[i + 1][0] - pts[i][0], pts[i + 1][1] - pts[i][1]
            d = math.hypot(dx, dz)
            if d > 1e-4:
                nx_acc += -dz / d
                nz_acc += dx / d
        nl = math.hypot(nx_acc, nz_acc)
        if nl < 1e-4:
            nx, nz = 1.0, 0.0
        else:
            nx, nz = nx_acc / nl, nz_acc / nl
        # Clamp miter stretch on sharp bends
        scale = half_w * min(1.35, 1.0 / max(0.74, nl * 0.5 if (0 < i < n - 1) else 1.0))
        x, z = pts[i]
        left_v.append(mb.add_v(x - nx * scale, y, z - nz * scale))
        right_v.append(mb.add_v(x + nx * scale, y, z + nz * scale))
    for i in range(n - 1):
        mb.add_quad(mat, left_v[i], right_v[i], right_v[i + 1], left_v[i + 1])


def add_bench(mb: MeshBuilder, x: float, z: float, rot_z: bool = False) -> None:
    """Wooden-slat campus bench with black cast-iron frame (tagged _lod_)."""
    wood = "stone_rgb_8c5e3a_lod_"
    iron = "stone_rgb_26282e_lod_"
    if not rot_z:
        mb.add_box(iron, x - 0.82, 0.0, z - 0.28, x - 0.72, 0.45, z + 0.28)
        mb.add_box(iron, x + 0.72, 0.0, z - 0.28, x + 0.82, 0.45, z + 0.28)
        mb.add_box(wood, x - 0.90, 0.42, z - 0.26, x + 0.90, 0.50, z + 0.26)
        mb.add_box(wood, x - 0.90, 0.54, z + 0.20, x + 0.90, 0.90, z + 0.28)
    else:
        mb.add_box(iron, x - 0.28, 0.0, z - 0.82, x + 0.28, 0.45, z - 0.72)
        mb.add_box(iron, x - 0.28, 0.0, z + 0.72, x + 0.28, 0.45, z + 0.82)
        mb.add_box(wood, x - 0.26, 0.42, z - 0.90, x + 0.26, 0.50, z + 0.90)
        mb.add_box(wood, x + 0.20, 0.54, z - 0.90, x + 0.28, 0.90, z + 0.90)


def add_streetlamp(mb: MeshBuilder, x: float, z: float) -> None:
    """Cast-iron campus lamp post with warm glowing globe (tagged _lod_)."""
    iron = "stone_rgb_2a2c32_lod_"
    globe = "glass_rgb_ffdc84_lod_"
    mb.add_cylinder(iron, x, 0.0, z, 0.14, 0.08, 3.6, segs=4, cap_top=False)
    mb.add_box(globe, x - 0.24, 3.55, z - 0.24, x + 0.24, 4.15, z + 0.24)
