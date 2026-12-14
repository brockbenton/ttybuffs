#!/usr/bin/env python3
"""Derive compact 1 m height grids for the campus from the cached LiDAR points.

Input : campus/cuboulder/lidar_cache/points.npz   (from tools/lidar_fetch.py, gitignored)
Output: campus/cuboulder/lidar_1m.npz              (committed; read by tools/build_cuboulder.py)
    ndsm_cm : uint16 [rows, cols]  height of the top surface above bare ground, centimetres,
              from single-return points (roofs and solid structures; most foliage is excluded
              because canopy produces multiple returns)
    dtm_cm  : uint16 [rows, cols]  bare-ground elevation above dtm_base_m, centimetres
    x0, z0, cell, dtm_base_m, lat0, lon0 : grid placement in the bake's local frame
              (+X east, +Z north, metres, origin = Norlin Quad centroid)

Source data: USGS 3DEP DRCOG 2020 LiDAR (public domain).
"""

from __future__ import annotations

import json
import math
import sys
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
OSM_PATH = ROOT / "campus/cuboulder/cuboulder_osm.json"
CACHE = ROOT / "campus/cuboulder/lidar_cache/points.npz"
OUT = ROOT / "campus/cuboulder/lidar_1m.npz"
R_EARTH = 6378137.0
CELL = 1.0


def bake_origin(data: dict) -> tuple[float, float]:
    """Same origin rule as build_cuboulder.py: vertex average of the Norlin Quad way."""
    els = data["elements"]
    nodes = {e["id"]: (e["lat"], e["lon"]) for e in els if e["type"] == "node"}
    quad = next(e for e in els if e["type"] == "way"
                and e.get("tags", {}).get("name") in ("Norlin Quadrangle", "Norlin Quad"))
    ll = [nodes[n] for n in quad["nodes"][:-1] if n in nodes]
    return sum(p[0] for p in ll) / len(ll), sum(p[1] for p in ll) / len(ll)


def fill_holes(grid: np.ndarray, iters: int = 400) -> np.ndarray:
    """Fill NaNs by repeated 3x3 neighbour averaging (bare ground under buildings)."""
    g = grid.copy()
    for _ in range(iters):
        nan = np.isnan(g)
        if not nan.any():
            break
        p = np.pad(g, 1, mode="edge")
        stack = np.stack([p[dy:dy + g.shape[0], dx:dx + g.shape[1]] for dy in range(3) for dx in range(3)])
        cnt = np.sum(~np.isnan(stack), axis=0)
        s = np.nansum(stack, axis=0)
        upd = nan & (cnt > 0)
        g[upd] = s[upd] / cnt[upd]
    g[np.isnan(g)] = np.nanmedian(g)
    return g


def main() -> int:
    data = json.load(open(OSM_PATH))
    lat0, lon0 = bake_origin(data)
    w, s, e, n = data["bbox"]
    cos0 = math.cos(math.radians(lat0))

    def to_local(lat, lon):
        return math.radians(lon - lon0) * R_EARTH * cos0, math.radians(lat - lat0) * R_EARTH

    margin = 160.0
    gx0, gz0 = to_local(s, w)
    gx1, gz1 = to_local(n, e)
    gx0, gz0, gx1, gz1 = gx0 - margin, gz0 - margin, gx1 + margin, gz1 + margin
    cols = int(math.ceil((gx1 - gx0) / CELL))
    rows = int(math.ceil((gz1 - gz0) / CELL))
    print(f"Grid {cols} x {rows} at {CELL} m")

    d = np.load(CACHE)
    x3857, y3857 = d["x"], d["y"]
    lon = np.degrees(x3857 / R_EARTH)
    lat = np.degrees(np.arctan(np.sinh(y3857 / R_EARTH)))
    lx = np.radians(lon - lon0) * R_EARTH * cos0
    lz = np.radians(lat - lat0) * R_EARTH
    z = d["z"].astype(np.float32)
    cls, nret = d["cls"], d["nret"]
    ci = np.floor((lx - gx0) / CELL).astype(np.int64)
    ri = np.floor((lz - gz0) / CELL).astype(np.int64)
    ok = (ci >= 0) & (ci < cols) & (ri >= 0) & (ri < rows) & (cls != 7) & (cls != 18)
    flat = ri * cols + ci

    # Bare ground: minimum ground-class elevation per cell, holes filled.
    g = ok & (cls == 2)
    dtm = np.full(rows * cols, np.inf, dtype=np.float32)
    np.minimum.at(dtm, flat[g], z[g])
    dtm[np.isinf(dtm)] = np.nan
    dtm = fill_holes(dtm.reshape(rows, cols))

    # Top surface: maximum single-return elevation per cell (roofs, walls, stands).
    t = ok & (nret == 1)
    dsm = np.full(rows * cols, -np.inf, dtype=np.float32)
    order = np.argsort(z[t], kind="stable")
    dsm[flat[t][order]] = z[t][order]  # last write wins -> per-cell maximum
    dsm = dsm.reshape(rows, cols)
    dsm[np.isinf(dsm)] = np.nan
    ndsm = np.clip(np.nan_to_num(dsm - dtm, nan=0.0), 0.0, 600.0)

    base = float(np.floor(np.min(dtm)))
    np.savez_compressed(
        OUT,
        ndsm_cm=np.round(ndsm * 100).astype(np.uint16),
        dtm_cm=np.round((dtm - base) * 100).astype(np.uint16),
        x0=gx0, z0=gz0, cell=CELL, dtm_base_m=base, lat0=lat0, lon0=lon0,
    )
    print(f"Ground {base:.1f}..{base + float(np.max(dtm - base)):.1f} m NAVD88; "
          f"max structure {float(ndsm.max()):.1f} m")
    print(f"Wrote {OUT.relative_to(ROOT)} ({OUT.stat().st_size / 1e6:.1f} MB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
