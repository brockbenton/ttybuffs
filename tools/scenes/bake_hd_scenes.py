#!/usr/bin/env python3
"""Procedural high-detail architectural OBJ baker for ttyworld.

Generates watertight, multi-material (usemtl) high-detail scenes:
  - web/scenes/taj_mahal_hd.obj
  - web/scenes/observatory_hd.obj
"""

from __future__ import annotations

import math
from pathlib import Path


class MeshBuilder:
    def __init__(self, header: str) -> None:
        self.header = header
        self.verts: list[tuple[float, float, float]] = []
        self.faces: list[tuple[int, int, int, str]] = []
        self.mat = "marble_stone"

    def set_mat(self, mat: str) -> None:
        self.mat = mat

    def add_v(self, x: float, y: float, z: float) -> int:
        self.verts.append((x, y, z))
        return len(self.verts)  # 1-based OBJ index

    def add_tri(self, a: int, b: int, c: int) -> None:
        self.faces.append((a, b, c, self.mat))

    def add_quad(self, a: int, b: int, c: int, d: int) -> None:
        self.add_tri(a, b, c)
        self.add_tri(a, c, d)

    def add_box(self, x0: float, y0: float, z0: float, x1: float, y1: float, z1: float) -> None:
        v000 = self.add_v(x0, y0, z0)
        v100 = self.add_v(x1, y0, z0)
        v110 = self.add_v(x1, y1, z0)
        v010 = self.add_v(x0, y1, z0)
        v001 = self.add_v(x0, y0, z1)
        v101 = self.add_v(x1, y0, z1)
        v111 = self.add_v(x1, y1, z1)
        v011 = self.add_v(x0, y1, z1)
        self.add_quad(v000, v100, v110, v010)  # -z
        self.add_quad(v101, v001, v011, v111)  # +z
        self.add_quad(v001, v000, v010, v011)  # -x
        self.add_quad(v100, v101, v111, v110)  # +x
        self.add_quad(v010, v110, v111, v011)  # +y
        self.add_quad(v001, v101, v100, v000)  # -y

    def add_lathe(
        self,
        cx: float,
        cy: float,
        cz: float,
        profile: list[tuple[float, float]],
        segs: int = 24,
        flute_amp: float = 0.0,
        flute_freq: int = 12,
        cap_top: bool = True,
        cap_bottom: bool = False,
    ) -> None:
        rings: list[list[int]] = []
        for r, y in profile:
            ring = []
            for s in range(segs):
                ang = (2.0 * math.pi * s) / segs
                rf = r * (1.0 + flute_amp * math.cos(flute_freq * ang)) if r > 1e-5 else 0.0
                ring.append(self.add_v(cx + rf * math.cos(ang), cy + y, cz + rf * math.sin(ang)))
            rings.append(ring)
        for i in range(len(rings) - 1):
            r0, r1 = rings[i], rings[i + 1]
            for s in range(segs):
                sn = (s + 1) % segs
                self.add_quad(r0[s], r0[sn], r1[sn], r1[s])
        if cap_top and profile[-1][0] > 1e-5:
            top_c = self.add_v(cx, cy + profile[-1][1], cz)
            r_top = rings[-1]
            for s in range(segs):
                self.add_tri(r_top[s], r_top[(s + 1) % segs], top_c)
        if cap_bottom and profile[0][0] > 1e-5:
            bot_c = self.add_v(cx, cy + profile[0][1], cz)
            r_bot = rings[0]
            for s in range(segs):
                self.add_tri(r_bot[(s + 1) % segs], r_bot[s], bot_c)

    def add_cylinder(
        self, cx: float, y0: float, cz: float, r0: float, r1: float, h: float, segs: int = 16
    ) -> None:
        self.add_lathe(cx, y0, cz, [(r0, 0.0), (r1, h)], segs=segs, cap_top=True, cap_bottom=True)

    def add_arch_frame(
        self,
        cx: float,
        y0: float,
        z: float,
        w: float,
        h: float,
        depth: float,
        thickness: float,
        axis: str = "z",
    ) -> None:
        """Build a recessed pointed-arch pishtaq frame with pilasters and spandrels."""
        hw = w * 0.5
        inner_w = hw - thickness
        arch_base = y0 + h * 0.56
        arch_top = y0 + h - thickness * 0.7

        def box_oriented(lx0: float, ly0: float, lz0: float, lx1: float, ly1: float, lz1: float) -> None:
            if axis == "z":
                self.add_box(cx + lx0, ly0, z + lz0, cx + lx1, ly1, z + lz1)
            else:
                self.add_box(z + lz0, ly0, cx + lx0, z + lz1, ly1, cx + lx1)

        # Left & right pilasters
        box_oriented(-hw, y0, -depth * 0.5, -inner_w, y0 + h, depth * 0.5)
        box_oriented(inner_w, y0, -depth * 0.5, hw, y0 + h, depth * 0.5)
        # Top cornice lintel
        box_oriented(-hw, arch_top, -depth * 0.5, hw, y0 + h, depth * 0.5)
        # Stepped pointed-arch spandrel blocks (creates crisp recessed Mughal arch)
        steps = 6
        for k in range(steps):
            t0 = k / steps
            t1 = (k + 1) / steps
            ay0 = arch_base + (arch_top - arch_base) * t0
            ay1 = arch_base + (arch_top - arch_base) * t1
            # Pointed arch curve
            span = inner_w * (1.0 - t1 ** 1.35)
            if span < inner_w - 0.01:
                box_oriented(-inner_w, ay0, -depth * 0.45, -span, ay1, depth * 0.45)
                box_oriented(span, ay0, -depth * 0.45, inner_w, ay1, depth * 0.45)

    def add_cypress_tree(self, cx: float, y0: float, cz: float, scale: float = 1.0) -> None:
        self.set_mat("marble_stone")
        self.add_cylinder(cx, y0, cz, 0.04 * scale, 0.03 * scale, 0.18 * scale, segs=6)
        self.set_mat("foliage_garden")
        # Layered organic cypress silhouette
        profile = [
            (0.02 * scale, 0.14 * scale),
            (0.16 * scale, 0.24 * scale),
            (0.18 * scale, 0.42 * scale),
            (0.15 * scale, 0.65 * scale),
            (0.11 * scale, 0.88 * scale),
            (0.06 * scale, 1.08 * scale),
            (0.01 * scale, 1.24 * scale),
        ]
        self.add_lathe(cx, y0, cz, profile, segs=10, flute_amp=0.14, flute_freq=5, cap_top=True)

    def write(self, path: Path) -> tuple[int, int]:
        lines = [f"# {self.header}"]
        for x, y, z in self.verts:
            lines.append(f"v {x:.5f} {y:.5f} {z:.5f}")
        cur = None
        for a, b, c, m in self.faces:
            if m != cur:
                lines.append(f"usemtl {m}")
                cur = m
            lines.append(f"f {a} {b} {c}")
        path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        return len(self.verts), len(self.faces)


def build_taj_mahal_hd(out_path: Path) -> None:
    b = MeshBuilder("Taj Mahal HD — fluted onion dome, recessed arches, chhatris, minarets, pool & cypress gardens")

    # 1. Ground gardens, pathways, and central reflecting pool
    b.set_mat("foliage_garden")
    b.add_box(-4.2, -1.05, -4.4, -0.55, -0.98, 2.2)
    b.add_box(0.55, -1.05, -4.4, 4.2, -0.98, 2.2)

    b.set_mat("marble_stone")
    # Walkways bordering pool
    b.add_box(-0.55, -1.04, -4.4, -0.34, -0.95, 2.2)
    b.add_box(0.34, -1.04, -4.4, 0.55, -0.95, 2.2)
    # Pool coping rim
    b.add_box(-0.38, -0.98, -4.4, -0.32, -0.91, -1.4)
    b.add_box(0.32, -0.98, -4.4, 0.38, -0.91, -1.4)
    b.add_box(-0.38, -0.98, -4.4, 0.38, -0.91, -4.32)

    b.set_mat("water_pool")
    # Subdivided reflecting pool surface for rich water ripple grammar
    nx, nz = 6, 16
    for ix in range(nx):
        x0 = -0.32 + 0.64 * (ix / nx)
        x1 = -0.32 + 0.64 * ((ix + 1) / nx)
        for iz in range(nz):
            z0 = -4.32 + 2.92 * (iz / nz)
            z1 = -4.32 + 2.92 * ((iz + 1) / nz)
            v0 = b.add_v(x0, -0.95, z0)
            v1 = b.add_v(x1, -0.95, z0)
            v2 = b.add_v(x1, -0.95, z1)
            v3 = b.add_v(x0, -0.95, z1)
            b.add_quad(v0, v1, v2, v3)

    # 2. Raised marble terrace plinth + grand front steps + crenellated parapet
    b.set_mat("marble_stone")
    b.add_box(-2.15, -0.98, -1.45, 2.15, -0.62, 1.85)
    # Recessed plinth niches along front face
    for i in range(-4, 5):
        nx0 = i * 0.42
        b.add_box(nx0 - 0.14, -0.92, -1.49, nx0 - 0.10, -0.66, -1.43)
        b.add_box(nx0 + 0.10, -0.92, -1.49, nx0 + 0.14, -0.66, -1.43)
    # Grand entry stairs
    for s in range(5):
        sy = -0.98 + s * 0.072
        sz = -1.78 + s * 0.075
        b.add_box(-0.48, sy, sz, 0.48, sy + 0.072, -1.45)

    # 3. Main mausoleum body (chamfered octagonal-square massing)
    b.add_box(-1.02, -0.62, -0.88, 1.02, 0.42, 0.88)
    # Corner bevel buttresses
    for sx in (-1.0, 1.0):
        for sz in (-1.0, 1.0):
            b.add_box(sx * 0.86 - 0.18, -0.62, sz * 0.72 - 0.18,
                      sx * 0.86 + 0.18, 0.44, sz * 0.72 + 0.18)

    # Grand central pishtaq archways on all 4 facades
    b.add_arch_frame(0.0, -0.62, -0.92, 0.82, 1.24, 0.14, 0.13, axis="z")
    b.add_arch_frame(0.0, -0.62, 0.92, 0.82, 1.24, 0.14, 0.13, axis="z")
    b.add_arch_frame(0.0, -0.62, -1.05, 0.76, 1.20, 0.14, 0.12, axis="x")
    b.add_arch_frame(0.0, -0.62, 1.05, 0.76, 1.20, 0.14, 0.12, axis="x")

    # Flanking double-tier arched niches on front & back
    for sx in (-0.66, 0.66):
        for sz in (-0.90, 0.90):
            b.add_arch_frame(sx, -0.60, sz, 0.36, 0.48, 0.10, 0.06, axis="z")
            b.add_arch_frame(sx, -0.08, sz, 0.36, 0.46, 0.10, 0.06, axis="z")

    # Roofline parapet & guldasta pinnacles
    b.add_box(-1.06, 0.42, -0.92, 1.06, 0.49, 0.92)
    for sx in (-0.42, 0.42):
        for sz in (-0.92, 0.92):
            b.add_cylinder(sx, 0.48, sz, 0.04, 0.025, 0.34, segs=8)
            b.add_lathe(sx, 0.82, sz, [(0.02, 0.0), (0.045, 0.04), (0.0, 0.11)], segs=8)

    # 4. Grand fluted onion dome on tall cylindrical drum + lotus finial
    drum_profile = [
        (0.56, 0.00),
        (0.56, 0.28),
        (0.59, 0.31),
        (0.54, 0.35),
        (0.62, 0.52),
        (0.66, 0.72),
        (0.62, 0.92),
        (0.50, 1.12),
        (0.32, 1.28),
        (0.14, 1.38),
        (0.03, 1.44),
    ]
    b.add_lathe(0.0, 0.45, 0.0, drum_profile, segs=32, flute_amp=0.022, flute_freq=16, cap_top=True)
    # Golden/glass lotus finial spire
    b.set_mat("glass_dome")
    finial_profile = [
        (0.07, 0.00), (0.03, 0.06), (0.06, 0.12), (0.025, 0.18),
        (0.045, 0.23), (0.015, 0.30), (0.005, 0.42),
    ]
    b.add_lathe(0.0, 1.88, 0.0, finial_profile, segs=12, cap_top=True)

    # 5. Four roof chhatri pavilions (open columns + domed cupolas)
    b.set_mat("marble_stone")
    for sx in (-0.66, 0.66):
        for sz in (-0.58, 0.58):
            b.add_cylinder(sx, 0.48, sz, 0.24, 0.24, 0.05, segs=12)
            for k in range(6):
                ang = (2.0 * math.pi * k) / 6.0
                px = sx + 0.19 * math.cos(ang)
                pz = sz + 0.19 * math.sin(ang)
                b.add_cylinder(px, 0.53, pz, 0.024, 0.022, 0.26, segs=6)
            chhatri_dome = [
                (0.24, 0.00), (0.26, 0.04), (0.21, 0.08),
                (0.23, 0.16), (0.19, 0.24), (0.10, 0.32), (0.01, 0.39),
            ]
            b.add_lathe(sx, 0.79, sz, chhatri_dome, segs=16, cap_top=True)

    # 6. Four corner minarets (tapered shafts, 3 cantilevered balconies, top chhatri)
    for sx in (-1.92, 1.92):
        for sz in (-1.22, 1.62):
            # Octagonal base
            b.add_cylinder(sx, -0.62, sz, 0.24, 0.22, 0.18, segs=8)
            # Tapered shaft in 3 tiers with balconies
            tiers = [(-0.44, 0.18, 0.155, 0.56), (0.12, 0.155, 0.132, 0.52), (0.64, 0.132, 0.112, 0.46)]
            for ty, r0, r1, th in tiers:
                b.add_cylinder(sx, ty, sz, r0, r1, th, segs=14)
                # Balcony ring + railing
                b.add_cylinder(sx, ty + th - 0.02, sz, r1 + 0.06, r1 + 0.07, 0.05, segs=14)
            # Top open chhatri cupola
            top_y = 1.13
            for k in range(6):
                ang = (2.0 * math.pi * k) / 6.0
                b.add_cylinder(sx + 0.10 * math.cos(ang), top_y, sz + 0.10 * math.sin(ang),
                               0.015, 0.014, 0.18, segs=6)
            mini_dome = [(0.13, 0.0), (0.14, 0.05), (0.11, 0.12), (0.05, 0.18), (0.005, 0.25)]
            b.add_lathe(sx, top_y + 0.18, sz, mini_dome, segs=12, cap_top=True)

    # 7. Rows of cypress trees flanking the reflecting pool
    for tz in (-4.0, -3.3, -2.6, -1.9):
        b.add_cypress_tree(-0.82, -0.98, tz, scale=0.82)
        b.add_cypress_tree(0.82, -0.98, tz, scale=0.82)
        b.add_cypress_tree(-1.65, -0.98, tz, scale=0.95)
        b.add_cypress_tree(1.65, -0.98, tz, scale=0.95)

    nv, nf = b.write(out_path)
    print(f"Baked {out_path}: {nv} vertices, {nf} triangles")


def build_observatory_hd(out_path: Path) -> None:
    b = MeshBuilder("Observatory HD — walkable stone courtyard, colonnade, ribbed glass dome, telescope & fountain")

    # 1. Courtyard stone slab & perimeter balustrade
    b.set_mat("stone_courtyard")
    b.add_box(-9.0, -0.20, -10.5, 9.0, 0.0, 6.5)
    # Perimeter low wall + pillars
    b.add_box(-9.0, 0.0, -10.5, -8.6, 0.85, 6.5)
    b.add_box(8.6, 0.0, -10.5, 9.0, 0.85, 6.5)
    b.add_box(-9.0, 0.0, 6.1, 9.0, 0.85, 6.5)
    for px in range(-8, 9, 4):
        b.add_box(px - 0.35, 0.0, 5.95, px + 0.35, 1.35, 6.65)
    for pz in range(-10, 7, 4):
        b.add_box(-9.1, 0.0, pz - 0.35, -8.5, 1.35, pz + 0.35)
        b.add_box(8.5, 0.0, pz - 0.35, 9.1, 1.35, pz + 0.35)

    # 2. Central courtyard reflecting fountain in front of observatory
    b.set_mat("marble_stone")
    b.add_cylinder(0.0, 0.0, -4.6, 1.55, 1.55, 0.42, segs=20)
    b.add_cylinder(0.0, 0.42, -4.6, 0.26, 0.18, 0.95, segs=12)
    b.add_lathe(0.0, 1.32, -4.6, [(0.15, 0.0), (0.65, 0.18), (0.58, 0.22)], segs=16, cap_top=True)
    b.set_mat("water_pool")
    b.add_cylinder(0.0, 0.36, -4.6, 1.36, 1.36, 0.04, segs=20)

    # 3. Observatory stepped plinth + classical colonnade drum
    b.set_mat("masonry_wall")
    b.add_cylinder(0.0, 0.0, 1.2, 4.4, 4.3, 0.45, segs=28)
    b.add_cylinder(0.0, 0.45, 1.2, 3.85, 3.85, 0.35, segs=28)
    # Inner rotunda wall
    b.add_cylinder(0.0, 0.80, 1.2, 3.10, 3.10, 3.10, segs=28)
    # 12 exterior colonnade pillars
    for k in range(12):
        ang = (2.0 * math.pi * k) / 12.0
        px = 3.55 * math.cos(ang)
        pz = 1.2 + 3.55 * math.sin(ang)
        b.add_cylinder(px, 0.80, pz, 0.22, 0.18, 2.85, segs=10)
        b.add_box(px - 0.28, 3.65, pz - 0.28, px + 0.28, 3.85, pz + 0.28)
    # Upper entablature ring
    b.add_cylinder(0.0, 3.85, 1.2, 3.92, 3.85, 0.48, segs=28)

    # 4. Ribbed glass observatory dome + projecting telescope barrel
    b.set_mat("glass_dome")
    dome_prof = []
    for i in range(13):
        t = (math.pi * 0.5) * (i / 12.0)
        dome_prof.append((3.45 * math.cos(t), 3.10 * math.sin(t)))
    b.add_lathe(0.0, 4.30, 1.2, dome_prof, segs=32, flute_amp=0.025, flute_freq=16, cap_top=True)

    # Telescope housing & projecting barrel aimed toward the sky
    b.set_mat("masonry_wall")
    # Slit rib rails
    b.add_box(-0.62, 4.32, -2.25, -0.44, 7.10, 1.30)
    b.add_box(0.44, 4.32, -2.25, 0.62, 7.10, 1.30)
    # Projecting telescope tube
    for s in range(10):
        t0 = s / 10.0
        t1 = (s + 1) / 10.0
        ty0, tz0 = 5.4 + 2.2 * t0, 0.5 - 3.6 * t0
        ty1, tz1 = 5.4 + 2.2 * t1, 0.5 - 3.6 * t1
        b.add_box(-0.28, ty0 - 0.24, tz1, 0.28, ty1 + 0.24, tz0)

    # 5. Flanking cypress trees around courtyard
    for sx in (-6.8, -5.2, 5.2, 6.8):
        for sz in (-8.2, -4.6, -1.0, 3.4):
            b.add_cypress_tree(sx, 0.0, sz, scale=2.2)

    nv, nf = b.write(out_path)
    print(f"Baked {out_path}: {nv} vertices, {nf} triangles")


def main() -> int:
    build_taj_mahal_hd(Path("web/scenes/taj_mahal_hd.obj"))
    build_observatory_hd(Path("web/scenes/observatory_hd.obj"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
