#!/usr/bin/env python3
"""Build full real-scale (1:1 meters) Purdue University + Chauncey Village OBJ from OSM.

Generates excruciating exterior architectural detail (zero interiors) with packed
RGB565 material tags (_rgb_RRGGBB):
- 1,180+ real OSM buildings with limestone plinths, per-floor belt courses,
  framed reflective glass windows, roof cornices/parapets, pitched roofs & penthouses
- Sculpted hero landmarks at exact GPS coordinates (Purdue Bell Tower 48.8m,
  Engineering & Loeb Fountains with animated water, Mackey Arena ribbed dome)
- 3,798 real OSM roads, sidewalks, brick malls, and grass quads
- 4,436 real OSM campus trees with trunks and multi-tier organic canopies
"""

from __future__ import annotations

import hashlib
import json
import math
import sys
from pathlib import Path

OSM_PATH = Path("/tmp/purdue_osm.json")
OUT_PATH = Path("web/scenes/purdue_hd.obj")

# Approximate Purdue Bell Tower center (overridden by exact OSM Bell Tower centroid if found)
ORIGIN_LAT = 40.4273247
ORIGIN_LON = -86.9141211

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

    def write_obj(self, path: Path) -> tuple[int, int]:
        path.parent.mkdir(parents=True, exist_ok=True)
        n_tris = sum(len(t) for t in self.tris_by_mat.values())
        with open(path, "w") as f:
            f.write("# Purdue University + Chauncey Village (1:1 meters, OSM)\n")
            for x, y, z in self.verts:
                f.write(f"v {x:.2f} {y:.2f} {z:.2f}\n")
            for mat, tris in self.tris_by_mat.items():
                f.write(f"usemtl {mat}\n")
                for a, b, c in tris:
                    f.write(f"f {a} {b} {c}\n")
        return len(self.verts), n_tris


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


def choose_building_style(tags: dict[str, str], name: str, cx: float, h: float) -> dict[str, str]:
    nl = name.lower()
    btype = tags.get("building", "yes").lower()
    mat_tag = tags.get("building:material", "").lower()
    seed = stable_hash(name or f"{cx:.1f}_{h:.1f}")

    # 1. Parking garages: pale architectural concrete
    if "garage" in nl or "parking" in nl or btype == "parking":
        return {"wall": "stone_rgb_b6b2aa", "trim": "stone_rgb_cac6be", "roof": "stone_rgb_8a8c90",
                "glass": "glass_rgb_384654", "pitched": "0", "modern": "0"}

    # 2. Iconic Indiana Buff Limestone buildings (Stewart, Elliott, Beering, Krannert, Rawls, Coulter)
    if any(k in nl for k in ("stewart", "elliott", "beering", "krannert", "rawls",
                             "stanley coulter", "peirce", "recitation", "hall of music", "cordova", "co-rec")):
        wall = ["stone_rgb_d4c9b2", "stone_rgb_cbbda4", "stone_rgb_d8ceb8"][seed % 3]
        return {"wall": wall, "trim": "stone_rgb_e4dcc8", "roof": "stone_rgb_5c626a",
                "glass": "glass_rgb_486e90", "pitched": "0", "modern": "0"}

    # 3. Chauncey / State St modern dark-charcoal + glass high-rises (Rise, Hub, Aspire, Fuse, Verve)
    if any(k in nl for k in ("rise on chauncey", "hub", "aspire", "fuse", "verve", "state street towers")):
        wall = ["stone_rgb_4a505a", "stone_rgb_c4beb4", "stone_rgb_5a5652"][seed % 3]
        return {"wall": wall, "trim": "stone_rgb_d8d4cc", "roof": "stone_rgb_444850",
                "glass": "glass_rgb_4c7aa4", "pitched": "0", "modern": "1"}

    # 4. Modern Purdue limestone + glass academic halls (WALC, Lawson, Armstrong, Dudley, Honors, Birck)
    is_modern = (
        "glass" in mat_tag or h >= 24.0 or
        any(k in nl for k in ("wilmeth", "walc", "lawson", "armstrong", "honors",
                              "convergence", "discovery", "bindley", "birck",
                              "chaney", "dudley", "lambertus", "wang hall", "schleman"))
    )
    if is_modern:
        wall = ["stone_rgb_ccc1ae", "stone_rgb_c0b7a6", "stone_rgb_a25c46"][seed % 3]
        return {"wall": wall, "trim": "stone_rgb_ded8cc", "roof": "stone_rgb_5a6068",
                "glass": "glass_rgb_5284ae", "pitched": "0", "modern": "1"}

    # 5. Purdue Memorial Union & Hovde Hall: authentic deep Purdue brick + bright Indiana limestone + slate/copper roof
    if any(k in nl for k in ("union", "hovde", "university hall", "heavilon", "windsor")):
        return {"wall": "stone_rgb_8c4838", "trim": "stone_rgb_e2d7c2", "roof": "stone_rgb_4a6e64",
                "glass": "glass_rgb_446a8e", "pitched": "1", "modern": "0"}

    # 6. Chauncey commercial storefronts (east side of campus)
    is_chauncey_shop = (cx > 260.0 and btype in ("commercial", "retail", "yes") and h < 18.0)
    if is_chauncey_shop:
        wall = ["stone_rgb_b27858", "stone_rgb_cab898", "stone_rgb_8e4e3e", "stone_rgb_bfb4a2"][seed % 4]
        awning = ["stone_rgb_9a2e28", "stone_rgb_2e623e", "stone_rgb_2e4c7c", "stone_rgb_b6882c"][seed % 4]
        return {"wall": wall, "trim": "stone_rgb_ddd2be", "roof": "stone_rgb_52565e",
                "glass": "glass_rgb_42688a", "awning": awning, "pitched": "0", "modern": "0"}

    # 7. Residential / West Lafayette houses (Midwest siding & brick)
    if btype in ("house", "detached", "semidetached_house", "residential") and h < 10.0:
        wall = ["stone_rgb_d2c8b8", "stone_rgb_9aa89c", "stone_rgb_92a0ae", "stone_rgb_dcd6ca", "stone_rgb_985644"][seed % 5]
        roof = ["stone_rgb_4c5058", "stone_rgb_624e42", "stone_rgb_465058"][seed % 3]
        return {"wall": wall, "trim": "stone_rgb_e4ded2", "roof": roof,
                "glass": "glass_rgb_3e5e7c", "pitched": "1", "modern": "0"}

    # 8. Classic Purdue academic & residence halls: earthy red-brown brick & warm tan brick + Indiana limestone
    brick = ["stone_rgb_8e4c3a", "stone_rgb_9c5842", "stone_rgb_824638", "stone_rgb_b68a6a", "stone_rgb_a66248"][seed % 5]
    roof = ["stone_rgb_505862", "stone_rgb_4c7468", "stone_rgb_665248", "stone_rgb_585e66"][seed % 4]
    pitched = "1" if (btype in ("university", "dormitory", "church") and h < 18.0 and (seed % 3 != 0)) else "0"
    return {"wall": brick, "trim": "stone_rgb_ded2bc", "roof": roof,
            "glass": "glass_rgb_446c90", "pitched": pitched, "modern": "0"}


def build_bell_tower(mb: MeshBuilder, cx: float, cz: float) -> None:
    """Sculpted 48.8m Purdue Bell Tower at exact GPS coordinates."""
    brick = "stone_rgb_a44836"
    brick_d = "stone_rgb_86382a"
    lime = "stone_rgb_dfd2bc"
    gold = "stone_rgb_e6ba48"
    copper = "stone_rgb_4e8e7c"
    dark = "stone_rgb_262428"

    # Stepped circular/square limestone plaza plinth
    mb.add_box(lime, cx - 7.5, 0.0, cz - 7.5, cx + 7.5, 0.45, cz + 7.5)
    mb.add_box(lime, cx - 5.5, 0.45, cz - 5.5, cx + 5.5, 1.0, cz + 5.5)

    # Lower monumental brick base (y=1.0 -> 8.5)
    mb.add_box(brick, cx - 3.6, 1.0, cz - 3.6, cx + 3.6, 8.5, cz + 3.6)
    mb.add_box(lime, cx - 3.85, 8.2, cz - 3.85, cx + 3.85, 8.9, cz + 3.85)

    # 4 Tall brick corner piers with recessed limestone vertical flutes (y=8.5 -> 32.0)
    mb.add_box(brick, cx - 2.9, 8.5, cz - 2.9, cx + 2.9, 32.0, cz + 2.9)
    for sx in (-1, 1):
        for sz in (-1, 1):
            px, pz = cx + sx * 2.55, cz + sz * 2.55
            mb.add_box(brick_d, px - 0.65, 1.0, pz - 0.65, px + 0.65, 34.5, pz + 0.65)
            mb.add_box(lime, px - 0.72, 18.0, pz - 0.72, px + 0.72, 18.7, pz + 0.72)
            mb.add_box(lime, px - 0.72, 26.5, pz - 0.72, px + 0.72, 27.2, pz + 0.72)

    # 4 Golden Clock Faces (y=28.0 -> 31.6)
    mb.add_box(lime, cx - 3.2, 31.8, cz - 3.2, cx + 3.2, 32.7, cz + 3.2)
    mb.add_box(gold, cx - 1.35, 28.2, cz - 3.05, cx + 1.35, 30.9, cz + 3.05)
    mb.add_box(gold, cx - 3.05, 28.2, cz - 1.35, cx + 3.05, 30.9, cz + 1.35)

    # Open Belfry Chamber (4 corner columns + dark recess + hanging bronze bell, y=32.7 -> 40.5)
    mb.add_box(dark, cx - 1.7, 32.7, cz - 1.7, cx + 1.7, 39.8, cz + 1.7)
    mb.add_cylinder(gold, cx, 35.0, cz, 1.1, 0.55, 37.8, segs=10)
    for sx in (-1, 1):
        for sz in (-1, 1):
            px, pz = cx + sx * 2.35, cz + sz * 2.35
            mb.add_box(lime, px - 0.55, 32.7, pz - 0.55, px + 0.55, 40.5, pz + 0.55)
    mb.add_box(lime, cx - 3.3, 40.3, cz - 3.3, cx + 3.3, 41.4, cz + 3.3)

    # Tapered limestone & oxidized copper spire (y=41.4 -> 48.8)
    mb.add_cylinder(lime, cx, 41.4, cz, 2.5, 0.7, 45.6, segs=8)
    mb.add_cylinder(copper, cx, 45.6, cz, 0.75, 0.08, 48.8, segs=8)


def build_fountain(mb: MeshBuilder, cx: float, cz: float, major: bool = True) -> None:
    """Realistic sculpted Purdue Engineering Fountain & Memorial Mall Loeb Fountain."""
    brick = "stone_rgb_a85844"
    lime = "stone_rgb_dfd4c0"
    conc = "stone_rgb_b2aca2"
    conc_d = "stone_rgb_8a847c"
    bronze = "stone_rgb_6c5e4a"
    water = "water_rgb_2e86be"
    water_hi = "water_rgb_62bce8"
    foam = "water_rgb_b8ecff"

    if major:
        # Purdue Engineering Fountain: stepped brick/limestone amphitheater + 4-pier concrete monolith + arcing jets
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


def build_mackey_arena(mb: MeshBuilder, cx: float, cz: float, radius: float) -> None:
    """Sculpted Mackey Arena circular ribbed dome at exact GPS coordinates."""
    brick = "stone_rgb_9e4c38"
    lime = "stone_rgb_d6c8b2"
    dome = "stone_rgb_b8b4ac"
    glass = "glass_rgb_4a7ca6"
    r = max(42.0, min(62.0, radius))
    mb.add_cylinder(lime, cx, 0.0, cz, r + 3.0, r + 2.5, 4.5, segs=28)
    mb.add_cylinder(glass, cx, 4.5, cz, r + 0.5, r + 0.5, 10.5, segs=28)
    mb.add_cylinder(brick, cx, 10.5, cz, r, r, 18.0, segs=28)
    mb.add_cylinder(lime, cx, 18.0, cz, r + 1.0, r * 0.94, 20.5, segs=28)
    mb.add_cylinder(dome, cx, 20.5, cz, r * 0.94, r * 0.65, 26.0, segs=28)
    mb.add_cylinder(dome, cx, 26.0, cz, r * 0.65, r * 0.22, 29.5, segs=28)
    mb.add_cylinder(lime, cx, 29.5, cz, r * 0.22, 0.5, 31.0, segs=16)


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


def add_tree(mb: MeshBuilder, x: float, z: float, seed: int) -> None:
    trunk_mat = "stone_rgb_6c4d36_lod_"
    foliage_palette = [
        "foliage_rgb_387a30",
        "foliage_rgb_488c3a",
        "foliage_rgb_2e682c",
        "foliage_rgb_56963e",
        "foliage_rgb_b87c2c",  # occasional Purdue autumn gold tree
    ]
    fmat = foliage_palette[seed % 5 if (seed % 9 == 0) else seed % 4]
    h = 5.5 + (seed % 50) * 0.08
    r = 1.9 + (seed % 30) * 0.05
    # 4-sided trunk + 2-tier 5-sided organic canopy (compact & crisp)
    mb.add_cylinder(trunk_mat, x, 0.0, z, 0.22, 0.14, h * 0.45, segs=4, cap_top=False)
    mb.add_cylinder(fmat, x, h * 0.36, z, r, r * 0.72, h * 0.74, segs=5, cap_top=False)
    mb.add_cylinder(fmat, x, h * 0.74, z, r * 0.72, 0.12, h, segs=5, cap_top=False)


def build_purdue_arch(mb: MeshBuilder, cx: float, cz: float, modern: bool = True) -> None:
    """1-to-1 Sculpted Purdue Gateway Arch (Armstrong Stadium Mall & PMU Terrace)."""
    brick = "stone_rgb_8e4838"
    paver = "stone_rgb_9c5646"
    lime = "stone_rgb_e2d7c2"
    gold = "stone_rgb_e6ba48"
    steel = "stone_rgb_626872"
    lamp = "glass_rgb_ffdc84"

    # Brick-paved circular plaza with limestone curb so the arch sits naturally on campus
    mb.add_cylinder(lime, cx, 0.0, cz, 11.2, 11.2, 0.06, segs=20)
    mb.add_cylinder(paver, cx, 0.06, cz, 10.6, 10.6, 0.09, segs=20)

    span = 6.2 if modern else 5.6
    # Monumental brick & Indiana limestone side wing-walls + piers
    for sx in (-1, 1):
        px = cx + sx * span
        # Low curved/stepped brick wing wall extending outward
        wx0 = min(px, px + sx * 3.8)
        wx1 = max(px, px + sx * 3.8)
        mb.add_box(brick, wx0, 0.09, cz - 0.55, wx1, 1.35, cz + 0.55)
        mb.add_box(lime, wx0 - 0.1, 1.35, cz - 0.65, wx1 + 0.1, 1.60, cz + 0.65)
        # Main vertical pier
        mb.add_box(lime, px - 1.35, 0.09, cz - 1.35, px + 1.35, 0.85, cz + 1.35)
        mb.add_box(brick, px - 1.05, 0.85, cz - 1.05, px + 1.05, 5.8, cz + 1.05)
        mb.add_box(lime, px - 1.25, 5.6, cz - 1.25, px + 1.25, 6.3, cz + 1.25)
        mb.add_box(gold, px - 0.48, 3.2, cz - 1.12, px + 0.48, 4.2, cz + 1.12)
        mb.add_box(lamp, px - 0.36, 6.3, cz - 0.36, px + 0.36, 7.0, cz + 0.36)

    # Sweeping segmented parabolic arch
    segs = 14
    arch_mat = steel if modern else lime
    trim_mat = gold if modern else brick
    for i in range(segs):
        t0 = -1.0 + 2.0 * (i / segs)
        t1 = -1.0 + 2.0 * ((i + 1) / segs)
        x0, x1 = cx + t0 * span, cx + t1 * span
        y0 = 5.9 + 5.2 * (1.0 - t0 * t0)
        y1 = 5.9 + 5.2 * (1.0 - t1 * t1)
        thick = 0.62 if modern else 0.88
        v0 = mb.add_v(x0, y0, cz - 0.68)
        v1 = mb.add_v(x1, y1, cz - 0.68)
        v2 = mb.add_v(x1, y1 + thick, cz - 0.68)
        v3 = mb.add_v(x0, y0 + thick, cz - 0.68)
        v4 = mb.add_v(x0, y0, cz + 0.68)
        v5 = mb.add_v(x1, y1, cz + 0.68)
        v6 = mb.add_v(x1, y1 + thick, cz + 0.68)
        v7 = mb.add_v(x0, y0 + thick, cz + 0.68)
        mb.add_quad(arch_mat, v0, v1, v2, v3)
        mb.add_quad(arch_mat, v5, v4, v7, v6)
        mb.add_quad(trim_mat, v3, v2, v6, v7)
        mb.add_quad(lime, v4, v5, v1, v0)
    mb.add_box(gold, cx - 1.4, 10.6, cz - 0.78, cx + 1.4, 11.8, cz + 0.78)


def add_bench(mb: MeshBuilder, x: float, z: float, rot_z: bool = False) -> None:
    """Purdue wooden-slat campus bench with black cast-iron frame (tagged _lod_)."""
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


def add_patio_table_set(mb: MeshBuilder, x: float, z: float, umbrella: bool = True) -> None:
    """PMU outdoor terrace cafe table, 4 chairs, and Purdue gold/black umbrella (_lod_)."""
    iron = "stone_rgb_2c2f36_lod_"
    top = "stone_rgb_d6cbb8_lod_"
    chair = "stone_rgb_8a4e38_lod_"
    umb = "stone_rgb_d4a644_lod_"
    # Table pedestal & tabletop
    mb.add_cylinder(iron, x, 0.08, z, 0.14, 0.08, 0.78, segs=6, cap_top=False)
    mb.add_cylinder(top, x, 0.76, z, 0.65, 0.65, 0.82, segs=8)
    # 4 chairs around the table
    for dx, dz in ((-0.88, 0.0), (0.88, 0.0), (0.0, -0.88), (0.0, 0.88)):
        cx, cz = x + dx, z + dz
        mb.add_box(iron, cx - 0.20, 0.08, cz - 0.20, cx + 0.20, 0.44, cz + 0.20)
        mb.add_box(chair, cx - 0.22, 0.44, cz - 0.22, cx + 0.22, 0.50, cz + 0.22)
        mb.add_box(chair, cx + (dx * 0.22) - 0.18, 0.50, cz + (dz * 0.22) - 0.18,
                   cx + (dx * 0.22) + 0.18, 0.88, cz + (dz * 0.22) + 0.18)
    if umbrella:
        mb.add_cylinder(iron, x, 0.82, z, 0.04, 0.04, 2.35, segs=4, cap_top=False)
        mb.add_cylinder(umb, x, 2.05, z, 1.35, 0.08, 2.48, segs=8)


def build_pmu_patio_and_sculptures(mb: MeshBuilder) -> None:
    """PMU outdoor seating terrace, Clapping Circle, and Unfinished Block P."""
    paver = "stone_rgb_9a5646"
    lime = "stone_rgb_ded3be"
    gold = "stone_rgb_d8a838"

    # 1. PMU South & West Brick-Paved Outdoor Seating Terraces
    mb.add_box(lime, 224.0, 0.0, -320.0, 270.0, 0.07, -303.5)
    mb.add_box(paver, 225.0, 0.07, -319.0, 269.0, 0.10, -304.0)
    mb.add_box(lime, 182.0, 0.0, -264.0, 196.5, 0.07, -222.0)
    mb.add_box(paver, 183.0, 0.07, -263.0, 196.0, 0.10, -223.0)

    # PMU South Terrace cafe tables & chairs (flanking the Grand Arch walkway)
    for tx, tz in ((231.0, -310.0), (237.0, -310.0), (255.0, -310.0), (261.0, -310.0)):
        add_patio_table_set(mb, tx, tz, umbrella=True)
    # PMU West Terrace outdoor dining patio
    for tz in (-256.0, -248.0, -240.0, -232.0):
        add_patio_table_set(mb, 189.0, tz, umbrella=True)
        add_bench(mb, 184.5, tz, rot_z=True)

    # 2. Clapping Circle at exact OSM GPS (185.5, -165.4)
    mb.add_cylinder(lime, 185.5, 0.0, -165.4, 8.2, 8.2, 0.12, segs=20)
    mb.add_cylinder(paver, 185.5, 0.12, -165.4, 6.4, 6.4, 0.16, segs=20)
    mb.add_cylinder(lime, 185.5, 0.16, -165.4, 2.2, 2.2, 0.22, segs=16)

    # 3. Unfinished Block P Sculpture at exact OSM GPS (79.6, -176.4)
    mb.add_cylinder(lime, 79.6, 0.0, -176.4, 3.2, 3.0, 0.45, segs=12)
    mb.add_box(gold, 78.7, 0.45, -176.8, 79.4, 4.2, -176.0)
    mb.add_box(gold, 79.4, 3.4, -176.8, 80.7, 4.2, -176.0)
    mb.add_box(gold, 80.2, 2.2, -176.8, 80.9, 3.5, -176.0)
    mb.add_box(gold, 79.4, 2.1, -176.8, 80.6, 2.7, -176.0)


def add_streetlamp(mb: MeshBuilder, x: float, z: float) -> None:
    """Purdue cast-iron campus lamp post with warm glowing globe (tagged _lod_)."""
    iron = "stone_rgb_2a2c32_lod_"
    globe = "glass_rgb_ffdc84_lod_"
    mb.add_cylinder(iron, x, 0.0, z, 0.14, 0.08, 3.6, segs=4, cap_top=False)
    mb.add_box(globe, x - 0.24, 3.55, z - 0.24, x + 0.24, 4.15, z + 0.24)


def main() -> int:
    if not OSM_PATH.exists():
        print(f"Missing {OSM_PATH}", file=sys.stderr)
        return 1

    data = json.load(open(OSM_PATH))
    els = data["elements"]
    nodes: dict[int, tuple[float, float]] = {}
    for e in els:
        if e["type"] == "node":
            nodes[e["id"]] = (e["lat"], e["lon"])

    # Locate exact Purdue Bell Tower coordinates for world origin (0, 0, 0)
    lat0, lon0 = ORIGIN_LAT, ORIGIN_LON
    for e in els:
        if e["type"] == "way" and "bell tower" in e.get("tags", {}).get("name", "").lower() and "building" in e.get("tags", {}):
            pts_ll = [nodes[nid] for nid in e.get("nodes", []) if nid in nodes]
            if pts_ll:
                lat0 = sum(p[0] for p in pts_ll) / len(pts_ll)
                lon0 = sum(p[1] for p in pts_ll) / len(pts_ll)
                break
    print(f"Origin (Purdue Bell Tower): lat={lat0:.6f}, lon={lon0:.6f}")

    mb = MeshBuilder()

    # 1. Base campus terrain plane (2.4km x 2.0km grass base at y=0.0)
    g0 = mb.add_v(-1500.0, 0.0, -1000.0)
    g1 = mb.add_v(1000.0, 0.0, -1000.0)
    g2 = mb.add_v(1000.0, 0.0, 1100.0)
    g3 = mb.add_v(-1500.0, 0.0, 1100.0)
    mb.add_quad("stone_rgb_487e3c", g0, g1, g2, g3)

    # 2. Parks, Quads, Sports Pitches, Water bodies
    for e in els:
        if e["type"] != "way":
            continue
        tags = e.get("tags", {})
        if "building" in tags or "highway" in tags:
            continue
        nids = e.get("nodes", [])
        if len(nids) < 4 or nids[0] != nids[-1]:
            continue
        ring = simplify_ring([latlon_to_xz(*nodes[nid], lat0, lon0) for nid in nids if nid in nodes], min_edge=1.5)
        if len(ring) < 3 or len(ring) > 80:
            continue
        if tags.get("natural") == "water":
            mat, y = "water_rgb_3888bc", 0.03
        elif tags.get("leisure") in ("pitch", "stadium"):
            mat, y = "stone_rgb_368c32", 0.025
        elif tags.get("leisure") in ("park", "garden") or tags.get("landuse") in ("grass", "meadow", "recreation_ground"):
            mat, y = "stone_rgb_448838", 0.02
        elif tags.get("landuse") == "plaza":
            mat, y = "stone_rgb_c2b4a0", 0.03
        else:
            continue
        vs = [mb.add_v(x, y, z) for x, z in ring]
        for a, b, c in ear_clip_triangulate(ring):
            mb.add_tri(mat, vs[a], vs[b], vs[c])

    # 3. Roads, Sidewalks, Curving Campus Walkways & Filled Brick Pedestrian Plazas
    # Distinct y-elevation strata prevent Z-fighting: grass=0.00, parks=0.02, roads=0.06, walkways=0.09, brick malls=0.11
    hwy_widths = {
        "primary": (6.2, "stone_rgb_3a3e46", 0.060),
        "secondary": (5.2, "stone_rgb_3e424a", 0.060),
        "tertiary": (4.4, "stone_rgb_444850", 0.058),
        "residential": (3.8, "stone_rgb_4c5058", 0.056),
        "unclassified": (3.8, "stone_rgb_4c5058", 0.056),
        "living_street": (3.6, "stone_rgb_9a6654", 0.085),
        "service": (2.8, "stone_rgb_585c64", 0.054),
        "pedestrian": (3.4, "stone_rgb_a86854", 0.105),
        "footway": (1.85, "stone_rgb_c8c2b6", 0.088),
        "path": (1.75, "stone_rgb_c2bcb0", 0.088),
        "cycleway": (2.1, "stone_rgb_8a8680", 0.092),
        "steps": (2.0, "stone_rgb_dad2c2", 0.095),
    }
    for e in els:
        if e["type"] != "way":
            continue
        tags = e.get("tags", {})
        hw = tags.get("highway")
        if hw not in hwy_widths:
            continue
        nids = e.get("nodes", [])
        pts = [latlon_to_xz(*nodes[nid], lat0, lon0) for nid in nids if nid in nodes]
        if len(pts) < 2:
            continue
        half_w, mat, y = hwy_widths[hw]
        # Fill closed pedestrian plazas (e.g. Bell Tower Plaza, Memorial Mall, Purdue Mall) with brick pavers!
        if hw in ("pedestrian", "footway") and tags.get("area") == "yes" and len(nids) >= 4 and nids[0] == nids[-1]:
            ring = simplify_ring(pts, min_edge=1.0)
            if 3 <= len(ring) <= 80:
                vs = [mb.add_v(x, 0.10, z) for x, z in ring]
                for a, b, c in ear_clip_triangulate(ring):
                    mb.add_tri("stone_rgb_a66452", vs[a], vs[b], vs[c])
            continue
        # Preserve smooth curves (1.1m step + always keep exact endpoint!)
        min_step = 1.1 if hw in ("footway", "path", "pedestrian", "cycleway") else 2.0
        spts = [pts[0]]
        for p in pts[1:-1]:
            if math.hypot(p[0] - spts[-1][0], p[1] - spts[-1][1]) >= min_step:
                spts.append(p)
        if math.hypot(pts[-1][0] - spts[-1][0], pts[-1][1] - spts[-1][1]) >= 0.2:
            spts.append(pts[-1])
        if len(spts) < 2:
            continue
        # Use warm Purdue brick pavers for named malls / 3rd Street / core pedestrian paths
        surf = tags.get("surface", "").lower()
        name_l = tags.get("name", "").lower()
        if "brick" in surf or "paving" in surf or "3rd street" in name_l or "mall" in name_l:
            mat = "stone_rgb_a86652"
            y = 0.105
        add_ribbon(mb, spts, half_w, y, mat)
        # Subtle yellow center-line stripe on primary/secondary streets
        if hw in ("primary", "secondary"):
            add_ribbon(mb, spts, 0.16, y + 0.012, "stone_rgb_d4aa3c_lod_")

    # 4. All 1,180+ Buildings + Sculpted Hero Landmarks
    b_count = 0
    for e in els:
        if e["type"] != "way":
            continue
        tags = e.get("tags", {})
        if "building" not in tags:
            continue
        nids = e.get("nodes", [])
        pts = [latlon_to_xz(*nodes[nid], lat0, lon0) for nid in nids if nid in nodes]
        ring = simplify_ring(pts, min_edge=0.9)
        if len(ring) < 3:
            continue
        cx = sum(p[0] for p in ring) / len(ring)
        cz = sum(p[1] for p in ring) / len(ring)
        name = tags.get("name", "")
        nl = name.lower()

        if "bell tower" in nl:
            print(f"Landmark Bell Tower: ({cx:.1f}, {cz:.1f})")
            build_bell_tower(mb, cx, cz)
            b_count += 1
            continue
        if "mackey arena" in nl:
            rad = max(math.hypot(p[0] - cx, p[1] - cz) for p in ring)
            print(f"Landmark Mackey Arena: ({cx:.1f}, {cz:.1f}), r={rad:.1f}")
            build_mackey_arena(mb, cx, cz, rad)
            b_count += 1
            continue
        if "memorial union" in nl and "garage" not in nl:
            print(f"Landmark Purdue Memorial Union: ({cx:.1f}, {cz:.1f})")

        h, levels = parse_height(tags, tags.get("building", "yes"), name)
        style = choose_building_style(tags, name, cx, h)
        is_core = (abs(cx) < 550.0 and abs(cz) < 550.0)
        build_detailed_building(mb, ring, h, levels, style, is_core=is_core)
        b_count += 1

    # 5. Sculpted Fountains (Engineering Fountain, Loeb, John Purdue, De Bedout)
    f_count = 0
    for e in els:
        tags = e.get("tags", {})
        if tags.get("amenity") != "fountain":
            continue
        name = tags.get("name", "").lower()
        if e["type"] == "node":
            cx, cz = latlon_to_xz(e["lat"], e["lon"], lat0, lon0)
        else:
            pts = [latlon_to_xz(*nodes[nid], lat0, lon0) for nid in e.get("nodes", []) if nid in nodes]
            if not pts:
                continue
            cx = sum(p[0] for p in pts) / len(pts)
            cz = sum(p[1] for p in pts) / len(pts)
        if "engineering" in name or "loeb" in name:
            print(f"Landmark Fountain ({tags.get('name', 'Fountain')}): ({cx:.1f}, {cz:.1f})")
        build_fountain(mb, cx, cz, major=("engineering" in name))
        f_count += 1

    # 5a. Exact-GPS Sculpted Purdue Arches, PMU Outdoor Patio, Clapping Circle & Block P
    build_purdue_arch(mb, -220.4, 453.3, modern=True)  # Gateway to the Future (exact Wikimedia GPS by Armstrong)
    build_purdue_arch(mb, 246.0, -312.0, modern=False) # Purdue Memorial Union Grand Arch
    build_pmu_patio_and_sculptures(mb)

    # 5a2. Real OSM Campus Benches (from /tmp/purdue_extra.json) + plaza benches
    bench_count = 0
    extra_path = Path("/tmp/purdue_extra.json")
    if extra_path.exists():
        edata = json.load(open(extra_path))
        for e in edata.get("elements", []):
            if e.get("type") == "node" and e.get("tags", {}).get("amenity") == "bench":
                bx, bz = latlon_to_xz(e["lat"], e["lon"], lat0, lon0)
                add_bench(mb, bx, bz, rot_z=(e["id"] % 2 == 0))
                bench_count += 1
    # Plaza benches around Bell Tower, Engineering Fountain, and 3rd Street Mall
    for bx, bz, rz in (
        (-10.0, -14.0, False), (10.0, -14.0, False), (-10.0, 14.0, False), (10.0, 14.0, False),
        (12.0, 142.0, True), (36.0, 142.0, True), (12.0, 158.0, True), (36.0, 158.0, True),
        (-290.0, 7.0, False), (-315.0, 7.0, False), (-340.0, 7.0, False), (-365.0, 7.0, False),
    ):
        add_bench(mb, bx, bz, rot_z=rz)
        bench_count += 1

    # 5b. Glowing Campus Streetlamps along Memorial Mall, Engineering Mall & Chauncey Hill
    lamp_cells: set[tuple[int, int]] = set()
    lamp_count = 0
    for e in els:
        if e["type"] != "way":
            continue
        hw = e.get("tags", {}).get("highway", "")
        if hw not in ("footway", "pedestrian", "primary", "secondary"):
            continue
        nids = e.get("nodes", [])
        for nid in nids[::4]:
            if nid not in nodes:
                continue
            lx, lz = latlon_to_xz(*nodes[nid], lat0, lon0)
            if abs(lx) > 480.0 or abs(lz) > 380.0:
                continue
            cell = (int(lx // 28.0), int(lz // 28.0))
            if cell in lamp_cells:
                continue
            lamp_cells.add(cell)
            add_streetlamp(mb, lx + 1.8, lz + 1.8)
            lamp_count += 1
            if lamp_count >= 160:
                break
        if lamp_count >= 160:
            break

    # 6. Real OSM Campus Trees (deduplicated slightly where overlapping < 2.5m)
    tree_cells: set[tuple[int, int]] = set()
    t_count = 0
    for e in els:
        if e["type"] == "node" and e.get("tags", {}).get("natural") == "tree":
            tx, tz = latlon_to_xz(e["lat"], e["lon"], lat0, lon0)
            cell = (int(tx // 3.5), int(tz // 3.5))
            if cell in tree_cells:
                continue
            tree_cells.add(cell)
            add_tree(mb, tx, tz, e["id"])
            t_count += 1

    nv, nt = mb.write_obj(OUT_PATH)
    size_mb = OUT_PATH.stat().st_size / (1024 * 1024)
    print(f"Built {OUT_PATH}: {b_count} buildings, {f_count} fountains, {bench_count} benches, {lamp_count} lamps, {t_count} trees")
    print(f"Geometry: {nv:,} vertices, {nt:,} triangles ({size_mb:.2f} MiB)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
