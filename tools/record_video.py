#!/usr/bin/env python3
"""Render the ttybuffs trailer: a deterministic ~18 s, 60 fps MP4 of the campus.

Each shot streams camera poses into `./ttyworld-ssh --record COLS ROWS` (the same renderer and sky
players see), composites the glyph cells into pixels, and pipes them to ffmpeg.

    make && make scene
    python3 -m pip install numpy pillow imageio-ffmpeg   # or have ffmpeg on PATH
    python3 tools/record_video.py --out ttybuffs.mp4

Shots: golden hour on Norlin Quad with players walking past, a flight east over the red roofs into
Folsom Field, the Engineering Center from dusk into night, then a title card.
"""

from __future__ import annotations

import argparse
import math
import os
import shutil
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
SCENE = ROOT / "scenes/cuboulder.scene"
EYE = 1.75
GOLD = (207, 184, 124)
FONTS = ["/System/Library/Fonts/Menlo.ttc", "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
         "/usr/share/fonts/TTF/DejaVuSansMono.ttf"]


def find_ffmpeg() -> str:
    exe = os.environ.get("FFMPEG") or shutil.which("ffmpeg")
    if exe:
        return exe
    try:
        import imageio_ffmpeg
        return imageio_ffmpeg.get_ffmpeg_exe()
    except ImportError:
        sys.exit("ffmpeg not found: install it, or `python3 -m pip install imageio-ffmpeg`")


def font_path() -> str:
    p = next((f for f in FONTS if Path(f).exists()), None)
    if not p:
        sys.exit("no monospace font found")
    return p


class Ground:
    """Terrain grid from the scene sidecar (same triangulation as the bake and the server)."""

    def __init__(self, path: Path):
        self.H: list[float] = []
        self.spawn = (0.0, EYE, 0.0, 0.0, 0.1)
        for line in open(path):
            if line.startswith("terrain "):
                _, x0, z0, c, cols, rows = line.split()
                self.x0, self.z0, self.c, self.cols, self.rows = float(x0), float(z0), float(c), int(cols), int(rows)
            elif line.startswith("t "):
                self.H.extend(float(v) for v in line.split()[1:])
            elif line.startswith("spawn "):
                self.spawn = tuple(float(v) for v in line.split()[1:6])

    def y(self, x: float, z: float) -> float:
        if not self.H:
            return 0.0
        fx, fz = (x - self.x0) / self.c, (z - self.z0) / self.c
        i = min(max(int(math.floor(fx)), 0), self.cols - 2)
        j = min(max(int(math.floor(fz)), 0), self.rows - 2)
        u, v = min(max(fx - i, 0.0), 1.0), min(max(fz - j, 0.0), 1.0)
        H, n = self.H, self.cols
        h00, h10, h01, h11 = H[j * n + i], H[j * n + i + 1], H[(j + 1) * n + i], H[(j + 1) * n + i + 1]
        if u >= v:
            return h00 + (h10 - h00) * u + (h11 - h10) * v
        return h00 + (h11 - h01) * u + (h01 - h00) * v


def ease(t: float) -> float:
    return t * t * (3.0 - 2.0 * t)


def lerp(a, b, t):
    return a + (b - a) * t


def look_yaw(px, pz, tx, tz) -> float:
    return math.atan2(-(tx - px), tz - pz)


def unwrap_to(a: float, ref: float) -> float:
    return ref + math.remainder(a - ref, math.tau)


# ----------------------------------------------------------------------------- shots
# Each shot returns a list of frames: (x, y, z, yaw, pitch, hour, [avatars]).

def shot_quad(g: Ground, n: int):
    """Golden hour on Norlin Quad looking toward the Flatirons; three players walk past."""
    sx, _, sz, syaw, _ = g.spawn
    fx, fz = -math.sin(syaw), math.cos(syaw)  # forward
    rx, rz = math.cos(syaw), math.sin(syaw)   # right
    walkers = [  # (start along-forward, start sideways, heading offset, speed, shirt)
        (16.0, -9.0, 0.35, 1.5, (207, 184, 124)),
        (24.0, 6.0, math.pi - 0.2, 1.4, (30, 30, 34)),
        (34.0, -2.5, -0.15, 1.3, (176, 62, 52)),
    ]
    out = []
    for k in range(n):
        t = k / (n - 1)
        e = ease(t)
        d = lerp(0.0, 14.0, e)
        x, z = sx + fx * d, sz + fz * d
        yaw = syaw + lerp(-0.10, 0.06, e)
        pitch = lerp(0.03, 0.09, e)
        av = []
        secs = k / 60.0
        for a, b, hoff, spd, shirt in walkers:
            hx, hz = -math.sin(syaw + hoff), math.cos(syaw + hoff)
            wx = sx + fx * a + rx * b + hx * spd * secs
            wz = sz + fz * a + rz * b + hz * spd * secs
            av.append((wx, g.y(wx, wz) + 1.60, wz, syaw + hoff, secs * spd * 2.2, shirt))
        out.append((x, g.y(x, z) + EYE, z, yaw, pitch, lerp(17.25, 17.5, t), av))
    return out


def shot_flight(g: Ground, n: int):
    """Lift off the quad and fly east over the roofs, ending above Folsom Field looking into the bowl."""
    p0 = (60.0, 30.0)
    p1 = (300.0, 20.0)
    p2 = (470.0, 40.0)
    folsom = (558.0, 89.0)
    out = []
    for k in range(n):
        t = k / (n - 1)
        e = ease(t)
        # quadratic Bezier over the campus
        x = (1 - e) ** 2 * p0[0] + 2 * (1 - e) * e * p1[0] + e * e * p2[0]
        z = (1 - e) ** 2 * p0[1] + 2 * (1 - e) * e * p1[1] + e * e * p2[1]
        alt = lerp(4.0, 62.0, ease(min(1.0, t * 1.6)))
        y = g.y(x, z) + alt
        yaw_east = -math.pi / 2
        yaw_f = look_yaw(x, z, *folsom)
        yaw = lerp(yaw_east, unwrap_to(yaw_f, yaw_east), ease(max(0.0, (t - 0.35) / 0.65)))
        pitch = lerp(0.02, -0.42, ease(max(0.0, (t - 0.2) / 0.8)))
        out.append((x, y, z, yaw, pitch, lerp(18.05, 18.35, t), []))
    return out


def shot_engineering(g: Ground, n: int):
    """Slow orbit around the Engineering Center towers as dusk turns to night."""
    cx, cz = 868.0, -151.0
    r = 150.0
    out = []
    for k in range(n):
        t = k / (n - 1)
        a = lerp(math.pi * 0.62, math.pi * 0.38, ease(t))  # north side, sweeping west -> east
        x, z = cx + r * math.cos(a), cz + r * math.sin(a)
        y = g.y(x, z) + lerp(14.0, 22.0, t)
        yaw = look_yaw(x, z, cx, cz)
        out.append((x, y, z, yaw, 0.04, lerp(19.1, 20.4, ease(t)), []))
    return out


# ----------------------------------------------------------------------------- rendering

def build_atlas(cw: int, ch: int) -> np.ndarray:
    """[256, ch, cw] glyph coverage: printable ASCII plus the two half-block codes."""
    fp = font_path()
    size = ch
    font = ImageFont.truetype(fp, size)
    while size > 6 and (font.getbbox("M")[2] > cw or font.getbbox("Mg|")[3] - font.getbbox("Mg|")[1] > ch):
        size -= 1
        font = ImageFont.truetype(fp, size)
    atlas = np.zeros((256, ch, cw), dtype=np.float32)
    asc = font.getbbox("M")[1]
    for code in range(33, 127):
        im = Image.new("L", (cw, ch), 0)
        d = ImageDraw.Draw(im)
        w = font.getlength(chr(code))
        d.text(((cw - w) / 2, (ch - size) / 2 - asc / 3), chr(code), font=font, fill=255)
        atlas[code] = np.asarray(im, dtype=np.float32) / 255.0
    atlas[1, : ch // 2] = 1.0  # TTY_GLYPH_HALF_TOP
    atlas[2, ch // 2:] = 1.0  # TTY_GLYPH_HALF_BOT
    atlas[128:] = atlas[:128]
    return atlas


def render_shot(frames, args, atlas, emit, preroll: int = 12):
    cells = args.cols * args.rows
    proc = subprocess.Popen([str(ROOT / "ttyworld-ssh"), "--record", str(args.cols), str(args.rows)],
                            cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    lines = []
    seq = [frames[0]] * preroll + list(frames)  # warm up the temporal filter on the first pose
    for x, y, z, yaw, pitch, hour, av in seq:
        lines.append(f"f {x:.4f} {y:.4f} {z:.4f} {yaw:.5f} {pitch:.5f} {hour:.4f} {len(av)}\n")
        for ax, ay, az, ayaw, ph, (r, gg, b) in av:
            lines.append(f"a {ax:.3f} {ay:.3f} {az:.3f} {ayaw:.4f} {ph:.4f} {r} {gg} {b}\n")
    assert proc.stdin and proc.stdout
    proc.stdin.write("".join(lines).encode())
    proc.stdin.close()
    for k in range(len(seq)):
        raw = proc.stdout.read(cells * 7)
        if len(raw) != cells * 7:
            raise RuntimeError("recorder ended early")
        if k < preroll:
            continue
        gl = np.frombuffer(raw, np.uint8, cells).reshape(args.rows, args.cols)
        fg = np.frombuffer(raw, np.uint8, cells * 3, cells).reshape(args.rows, args.cols, 1, 1, 3).astype(np.float32)
        bg = np.frombuffer(raw, np.uint8, cells * 3, cells * 4).reshape(args.rows, args.cols, 1, 1, 3).astype(np.float32)
        a = atlas[gl][..., None]
        img = (bg * (1.0 - a) + fg * a).transpose(0, 2, 1, 3, 4).reshape(args.rows * atlas.shape[1],
                                                                          args.cols * atlas.shape[2], 3)
        emit(img)
    proc.wait()


def title_overlay(w: int, h: int) -> tuple[np.ndarray, np.ndarray]:
    """RGBA layer for the end card."""
    fp = font_path()
    im = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    big = ImageFont.truetype(fp, h // 7)
    mid = ImageFont.truetype(fp, h // 26)
    small = ImageFont.truetype(fp, h // 34)

    def center(text, font, y, fill):
        tw = d.textlength(text, font=font)
        d.text(((w - tw) / 2, y), text, font=font, fill=fill)
    center("ttybuffs", big, h * 0.30, GOLD + (255,))
    center("CU Boulder, walkable in your terminal over SSH", mid, h * 0.52, (236, 232, 222, 255))
    center("github.com/brockbenton/ttybuffs", small, h * 0.62, (170, 166, 158, 255))
    arr = np.asarray(im, dtype=np.float32)
    return arr[..., :3], arr[..., 3:] / 255.0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", default="ttybuffs.mp4")
    ap.add_argument("--cols", type=int, default=192)
    ap.add_argument("--rows", type=int, default=54)
    ap.add_argument("--cell", default="10x20", help="pixel size of one character cell (WxH)")
    ap.add_argument("--fps", type=int, default=60)
    ap.add_argument("--speed", type=float, default=1.0, help="<1 for a quicker low-res test")
    args = ap.parse_args()
    if not (ROOT / "ttyworld-ssh").exists() or not SCENE.exists():
        sys.exit("build first: make && make scene")

    cw, ch = (int(v) for v in args.cell.split("x"))
    atlas = build_atlas(cw, ch)
    W, H = args.cols * cw, args.rows * ch
    g = Ground(SCENE)
    fps = args.fps
    sec = lambda s: max(2, int(round(s * fps * args.speed)))  # noqa: E731
    shots = [shot_quad(g, sec(5.0)), shot_flight(g, sec(5.5)), shot_engineering(g, sec(5.0))]
    title_n = sec(2.8)
    fade_n = max(1, int(0.3 * fps * args.speed))

    ff = subprocess.Popen([find_ffmpeg(), "-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24",
                           "-s", f"{W}x{H}", "-r", str(fps), "-i", "-", "-c:v", "libx264", "-preset", "medium",
                           "-crf", "18", "-pix_fmt", "yuv420p", "-movflags", "+faststart", args.out],
                          stdin=subprocess.PIPE)
    assert ff.stdin
    last = [None]

    def writer(n_total, fade_in=True, fade_out=True):
        idx = [0]

        def emit(img):
            k = idx[0]
            gain = 1.0
            if fade_in and k < fade_n:
                gain = (k + 1) / fade_n
            if fade_out and k >= n_total - fade_n:
                gain = min(gain, (n_total - k) / fade_n)
            out = np.clip(img * gain + 0.5, 0, 255).astype(np.uint8)
            last[0] = img
            ff.stdin.write(out.tobytes())
            idx[0] += 1
        return emit

    for i, frames in enumerate(shots):
        print(f"shot {i + 1}/{len(shots)}: {len(frames)} frames", flush=True)
        render_shot(frames, args, atlas, writer(len(frames), fade_in=True, fade_out=(i < len(shots) - 1)))

    # End card over the darkened last frame of the night shot.
    rgb, alpha = title_overlay(W, H)
    base = last[0]
    for k in range(title_n):
        t = min(1.0, k / (0.5 * fps * args.speed))
        dim = base * lerp(1.0, 0.35, ease(t))
        a = alpha * ease(t)
        out = dim * (1 - a) + rgb * a
        if k >= title_n - fade_n:
            out = out * ((title_n - k) / fade_n)
        ff.stdin.write(np.clip(out + 0.5, 0, 255).astype(np.uint8).tobytes())
    ff.stdin.close()
    if ff.wait() != 0:
        return 1
    total = sum(len(s) for s in shots) + title_n
    print(f"Wrote {args.out}: {W}x{H}, {total / fps / args.speed:.1f} s")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
