#!/usr/bin/env python3
"""Fetch the campus slice of the USGS 3DEP DRCOG 2020 LiDAR point cloud (public domain).

Source: Entwine Point Tile (EPT) dataset CO_DRCOG_1_2020 in the AWS `usgs-lidar-public` bucket,
EPSG:3857 metres, Z = NAVD88 metres. Same 2020 DRCOG flight the City of Boulder publishes.

Reads only the octree nodes that intersect the campus bbox, down to --depth (10 ~= 1.2 m spacing),
and writes a compact cache (gitignored) for tools/lidar_derive.py:
    campus/cuboulder/lidar_cache/points.npz  (x, y in EPSG:3857; z; classification; return info)

Requires: pip install numpy "laspy[lazrs]"
"""

from __future__ import annotations

import argparse
import io
import json
import math
import sys
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import laspy
import numpy as np

ROOT = Path(__file__).resolve().parent.parent
BASE = "https://s3-us-west-2.amazonaws.com/usgs-lidar-public/CO_DRCOG_1_2020"
OSM_PATH = ROOT / "campus/cuboulder/cuboulder_osm.json"
CACHE = ROOT / "campus/cuboulder/lidar_cache"
R = 6378137.0


def ll_to_3857(lat: float, lon: float) -> tuple[float, float]:
    return math.radians(lon) * R, math.log(math.tan(math.pi / 4 + math.radians(lat) / 2)) * R


def get(url: str) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": "ttybuffs-campus-bake/0.1"})
    for attempt in range(4):
        try:
            with urllib.request.urlopen(req, timeout=60) as r:
                return r.read()
        except Exception:  # noqa: BLE001 - retry transient S3 errors
            if attempt == 3:
                raise
    raise RuntimeError(url)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--depth", type=int, default=10)
    ap.add_argument("--margin", type=float, default=200.0, help="metres (EPSG:3857) around the bbox")
    args = ap.parse_args()

    meta = json.loads(get(f"{BASE}/ept.json"))
    bx0, by0, bz0, bx1, by1, bz1 = meta["bounds"]
    w, s, e, n = json.load(open(OSM_PATH))["bbox"]
    qx0, qy0 = ll_to_3857(s, w)
    qx1, qy1 = ll_to_3857(n, e)
    qx0, qy0, qx1, qy1 = qx0 - args.margin, qy0 - args.margin, qx1 + args.margin, qy1 + args.margin

    def node_bounds(d, x, y, z):
        size = (bx1 - bx0) / (2 ** d)
        return bx0 + x * size, by0 + y * size, bx0 + (x + 1) * size, by0 + (y + 1) * size

    def intersects(d, x, y, z):
        a, b, c, dd = node_bounds(d, x, y, z)
        return a < qx1 and c > qx0 and b < qy1 and dd > qy0

    # Walk the hierarchy (JSON pages; a count of -1 points to a sub-page).
    wanted: list[str] = []
    pages = ["0-0-0-0"]
    seen_pages = set()
    while pages:
        page = pages.pop()
        if page in seen_pages:
            continue
        seen_pages.add(page)
        h = json.loads(get(f"{BASE}/ept-hierarchy/{page}.json"))
        for key, count in h.items():
            d, x, y, z = map(int, key.split("-"))
            if d > args.depth or not intersects(d, x, y, z):
                continue
            if count == -1:
                pages.append(key)
            elif count > 0:
                wanted.append(key)
    print(f"{len(wanted)} octree nodes intersect the campus to depth {args.depth}")

    def fetch(key):
        las = laspy.read(io.BytesIO(get(f"{BASE}/ept-data/{key}.laz")))
        x, y = np.asarray(las.x), np.asarray(las.y)
        m = (x >= qx0) & (x <= qx1) & (y >= qy0) & (y <= qy1)
        return (x[m], y[m], np.asarray(las.z)[m].astype(np.float32),
                np.asarray(las.classification)[m].astype(np.uint8),
                np.asarray(las.return_number)[m].astype(np.uint8),
                np.asarray(las.number_of_returns)[m].astype(np.uint8))

    parts = []
    with ThreadPoolExecutor(max_workers=12) as ex:
        for i, p in enumerate(ex.map(fetch, wanted), 1):
            parts.append(p)
            if i % 50 == 0 or i == len(wanted):
                print(f"  {i}/{len(wanted)} nodes", flush=True)
    cols = [np.concatenate([p[k] for p in parts]) for k in range(6)]
    CACHE.mkdir(parents=True, exist_ok=True)
    np.savez_compressed(CACHE / "points.npz", x=cols[0], y=cols[1], z=cols[2], cls=cols[3], ret=cols[4], nret=cols[5])
    cls, counts = np.unique(cols[3], return_counts=True)
    print(f"{len(cols[0]):,} points; classes {dict(zip(cls.tolist(), counts.tolist()))}")
    print(f"Wrote {(CACHE / 'points.npz').relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
