#!/usr/bin/env python3
"""Render the ttybuffs trailer: a deterministic 20 s, 60 fps MP4 of the campus.

Each shot streams camera poses into `./ttyworld-ssh --record COLS ROWS` (the same renderer and sky
players see), composites the glyph cells into pixels, and pipes them to ffmpeg.

    make && make scene
    python3 -m pip install numpy pillow imageio-ffmpeg   # or have ffmpeg on PATH
    python3 tools/record_video.py --out ttybuffs.mp4

Opens on a terminal typing the ssh command, cuts in, then one continuous take: golden hour on Norlin Quad with players walking past, lift off and bank over
the red roofs, look down into Folsom Field's bowl, then glide to the Engineering Center as night
falls while the title builds over the moving shot and the ssh command types itself out.
"""

from __future__ import annotations

import argparse
import math
import os
import shutil
import subprocess
import sys
import threading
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


# ----------------------------------------------------------------------------- the take
# One continuous camera move. Keyframes: (seconds, x, z, metres above ground, yaw, pitch).
# Yaw is unwrapped (it keeps increasing through south so the camera banks left, not right).
# World frame: +X east, +Z north; forward = (-sin yaw, cos yaw); positive pitch looks up.

INTRO = 2.6      # black terminal where the ssh command types itself, then a hard cut into the campus
DURATION = 17.4  # the take after the intro; total 20 s
TITLE_AT = 12.8
SSH_COMMAND = "ssh -C -p 2222 ttybuffs.northcentralus.cloudapp.azure.com"

KEYS = [
    (0.0, 137.0, 34.0, 1.75, 2.45, 0.04),    # Norlin Quad, facing the Flatirons at golden hour
    (2.6, 129.0, 24.5, 2.0, 2.41, 0.07),     # walk forward as players pass
    (5.6, 195.0, 2.0, 38.0, 3.45, -0.06),    # lift off, banking left through south
    (8.4, 385.0, 42.0, 64.0, 4.62, -0.30),   # east over the red roofs
    (11.0, 505.0, 36.0, 58.0, 5.50, -0.64),  # over Folsom's bowl, looking down onto the field
    (13.8, 700.0, -28.0, 42.0, 4.10, -0.15), # swing toward the Engineering Center at dusk
    (17.4, 800.0, -74.0, 26.0, 3.76, -0.02), # settle on the towers as night falls
]
HOURS = [(0.0, 17.25), (5.6, 17.55), (11.0, 18.1), (12.8, 18.85), (17.4, 20.4)]

WALKERS = [  # players on the quad: (metres ahead, metres right, heading offset, speed m/s, shirt)
    (16.0, -9.0, 0.35, 1.5, (207, 184, 124)),
    (24.0, 6.0, math.pi - 0.2, 1.4, (30, 30, 34)),
    (34.0, -2.5, -0.15, 1.3, (176, 62, 52)),
]


def smooth_curve(ts, ys):
    """Monotone cubic (PCHIP) through (ts, ys): smooth, never overshoots a keyframe, and starts and
    ends at rest so the move eases in and out."""
    n = len(ts)
    h = [ts[i + 1] - ts[i] for i in range(n - 1)]
    dl = [(ys[i + 1] - ys[i]) / h[i] for i in range(n - 1)]
    m = [0.0] * n
    for i in range(1, n - 1):
        if dl[i - 1] * dl[i] > 0:
            w1, w2 = 2 * h[i] + h[i - 1], h[i] + 2 * h[i - 1]
            m[i] = (w1 + w2) / (w1 / dl[i - 1] + w2 / dl[i])

    def f(t):
        i = min(max(int(np.searchsorted(ts, t)) - 1, 0), n - 2)
        u = (t - ts[i]) / h[i]
        u = min(max(u, 0.0), 1.0)
        h00, h10 = 2 * u ** 3 - 3 * u ** 2 + 1, u ** 3 - 2 * u ** 2 + u
        h01, h11 = -2 * u ** 3 + 3 * u ** 2, u ** 3 - u ** 2
        return h00 * ys[i] + h10 * h[i] * m[i] + h01 * ys[i + 1] + h11 * h[i] * m[i + 1]
    return f


def take(g: Ground, fps: int):
    ts = [k[0] for k in KEYS]
    fx, fz, falt, fyaw, fpitch = (smooth_curve(ts, [k[j] for k in KEYS]) for j in range(1, 6))
    fhour = smooth_curve([h[0] for h in HOURS], [h[1] for h in HOURS])
    sx, _, sz, syaw, _ = g.spawn
    ax, az = -math.sin(syaw), math.cos(syaw)
    bx, bz = math.cos(syaw), math.sin(syaw)

    def ground(x, z, alt):
        # near the ground follow it exactly; higher up follow a 40 m average so the camera doesn't bob
        if alt < 4.0:
            return g.y(x, z)
        avg = sum(g.y(x + 40 * math.cos(k * math.tau / 8), z + 40 * math.sin(k * math.tau / 8))
                  for k in range(8)) / 8
        w = min(1.0, (alt - 4.0) / 12.0)
        return g.y(x, z) * (1 - w) + avg * w

    frames = []
    for k in range(int(round(DURATION * fps))):
        t = k / fps
        x, z, alt = fx(t), fz(t), max(1.75, falt(t))
        av = []
        if t < 7.0:
            for a, b, hoff, spd, shirt in WALKERS:
                hx, hz = -math.sin(syaw + hoff), math.cos(syaw + hoff)
                wx = sx + ax * a + bx * b + hx * spd * t
                wz = sz + az * a + bz * b + hz * spd * t
                av.append((wx, g.y(wx, wz) + 1.60, wz, syaw + hoff, t * spd * 2.2, shirt))
        frames.append((x, ground(x, z, alt) + alt, z, fyaw(t), fpitch(t), fhour(t), av))
    return frames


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
    payload = "".join(lines).encode()

    def feed():  # write poses from a thread so a full output pipe can't deadlock the input side
        proc.stdin.write(payload)
        proc.stdin.close()
    feeder = threading.Thread(target=feed, daemon=True)
    feeder.start()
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
    feeder.join()
    proc.wait()


class Intro:
    """Opening shot: an empty terminal, the ssh command typed at a human pace, Enter, then a cut."""

    LEAD, CPS = 0.35, 30.0

    def __init__(self, w: int, h: int):
        fp = font_path()
        self.w, self.h = w, h
        self.font = ImageFont.truetype(fp, h // 34)
        self.small = ImageFont.truetype(fp, h // 62)
        self.cw = self.font.getlength("M") * 1.12  # a little tracking, like a wide terminal font
        self.x, self.y = int(w * 0.045), int(h * 0.20)
        self.prompt = [("~ ", (120, 118, 112)), ("$ ", GOLD)]

    def frame(self, t: float) -> np.ndarray:
        im = Image.new("RGB", (self.w, self.h), (6, 6, 7))
        d = ImageDraw.Draw(im)
        x = self.x
        for text, col in self.prompt:
            for c in text:
                d.text((x, self.y), c, font=self.font, fill=col)
                x += self.cw
        n = min(len(SSH_COMMAND), max(0, int((t - self.LEAD) * self.CPS)))
        for c in SSH_COMMAND[:n]:
            d.text((x, self.y), c, font=self.font, fill=(236, 234, 226))
            x += self.cw
        typed_at = self.LEAD + len(SSH_COMMAND) / self.CPS
        if t < typed_at + 0.2 and (n < len(SSH_COMMAND) or int(t * 2.5) % 2 == 0):
            a, b = self.font.getmetrics()
            d.rectangle((x + 2, self.y + 2, x + self.cw * 0.6, self.y + a + b - 2), fill=GOLD)
        if t >= typed_at + 0.2:  # Enter: the connection line appears, then we cut into the world
            d.text((self.x, self.y + int(self.h * 0.045)), "connecting to campus…", font=self.small,
                   fill=(120, 118, 112))
        return np.asarray(im, dtype=np.float32)


class Title:
    """End card that builds over the moving shot: a soft bottom gradient, the name and tagline rising
    into place, then a terminal box where the ssh command types itself out."""

    TYPE_AT, TYPE_CPS = 0.75, 42.0  # seconds after the title starts; characters per second

    def __init__(self, w: int, h: int):
        fp = font_path()
        self.w, self.h = w, h
        self.lines = []  # (rgba array, x, y, delay seconds)

        def text_img(text, font, col):
            l, t, r, b = font.getbbox(text)
            im = Image.new("RGBA", (r - l + 8, b - t + 8), (0, 0, 0, 0))
            ImageDraw.Draw(im).text((4 - l, 4 - t), text, font=font, fill=col + (255,))
            return np.asarray(im, dtype=np.float32)

        for text, size, col, ycenter, delay in (
                ("ttybuffs", h // 9, GOLD, 0.50, 0.0),
                ("CU Boulder, walkable in your terminal", h // 30, (238, 234, 224), 0.615, 0.2),
                ("github.com/brockbenton/ttybuffs", h // 42, (150, 146, 138), 0.875, 2.4)):
            arr = text_img(text, ImageFont.truetype(fp, size), col)
            self.lines.append((arr, (w - arr.shape[1]) // 2, int(h * ycenter - arr.shape[0] / 2), delay))

        # Terminal box: "$ " prompt plus the command, revealed one monospace character at a time.
        cfont = ImageFont.truetype(fp, h // 30)
        self.char_w = cfont.getlength("M")
        asc, desc = cfont.getmetrics()
        self.line_h = asc + desc
        pad_x, pad_y = int(self.char_w * 1.6), int(self.line_h * 0.55)
        full = "$ " + SSH_COMMAND
        bw = int(self.char_w * (len(full) + 1)) + 2 * pad_x
        bh = self.line_h + 2 * pad_y
        self.box = np.zeros((bh, bw, 4), dtype=np.float32)
        im = Image.new("RGBA", (bw, bh), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        d.rounded_rectangle((0, 0, bw - 1, bh - 1), radius=bh // 4, fill=(10, 10, 12, 215),
                            outline=GOLD + (120,), width=2)
        self.box = np.asarray(im, dtype=np.float32)
        tim = Image.new("RGBA", (bw, bh), (0, 0, 0, 0))
        td = ImageDraw.Draw(tim)
        td.text((pad_x, pad_y), "$ ", font=cfont, fill=GOLD + (255,))
        td.text((pad_x + self.char_w * 2, pad_y), SSH_COMMAND, font=cfont, fill=(240, 238, 230, 255))
        self.cmd = np.asarray(tim, dtype=np.float32)
        self.pad_x, self.pad_y, self.n_chars = pad_x, pad_y, len(full)
        self.box_x, self.box_y = (w - bw) // 2, int(h * 0.745 - bh / 2)

        yy = np.linspace(0.0, 1.0, h, dtype=np.float32)[:, None, None]
        self.shade = np.clip((yy - 0.30) / 0.70, 0.0, 1.0) ** 1.4 * 0.86  # darkens toward the bottom

    @staticmethod
    def _blend(out, arr, x, y, alpha):
        region = out[y:y + arr.shape[0], x:x + arr.shape[1]]
        a = arr[..., 3:] / 255.0 * alpha
        region[:] = region * (1 - a) + arr[..., :3] * a

    def apply(self, img: np.ndarray, t: float) -> np.ndarray:
        """t = seconds since the title started."""
        out = img * (1.0 - self.shade * ease(min(1.0, t / 0.9)))
        for arr, x, y, delay in self.lines:
            u = min(1.0, max(0.0, (t - delay) / 0.7))
            if u <= 0.0:
                continue
            e = 1 - (1 - u) ** 3  # ease-out
            self._blend(out, arr, x, y + int(round((1.0 - e) * self.h * 0.025)), e)

        u = min(1.0, max(0.0, (t - 0.45) / 0.5))
        if u > 0.0:
            e = 1 - (1 - u) ** 3
            by = self.box_y + int(round((1.0 - e) * self.h * 0.02))
            self._blend(out, self.box, self.box_x, by, e)
            typed = 2 + max(0, int((t - self.TYPE_AT) * self.TYPE_CPS)) if t >= self.TYPE_AT else 2
            typed = min(typed, self.n_chars)
            cut = self.pad_x + int(round(self.char_w * typed))
            self._blend(out, self.cmd[:, :cut], self.box_x, by, e)
            done = typed >= self.n_chars
            if not done or int(t * 2.2) % 2 == 0:  # solid while typing, then blinks
                cx = self.box_x + cut + 2
                cy = by + self.pad_y + int(self.line_h * 0.08)
                out[cy:cy + int(self.line_h * 0.86), cx:cx + max(2, int(self.char_w * 0.55))] = \
                    np.array(GOLD, dtype=np.float32) * e + out[cy:cy + int(self.line_h * 0.86),
                                                               cx:cx + max(2, int(self.char_w * 0.55))] * (1 - e)
        return out


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", default="ttybuffs.mp4")
    ap.add_argument("--cols", type=int, default=384)
    ap.add_argument("--rows", type=int, default=108)
    ap.add_argument("--cell", default="5x10", help="pixel size of one character cell (WxH)")
    ap.add_argument("--fps", type=int, default=60)
    ap.add_argument("--sub", type=int, default=4, help="subframes averaged per frame (motion blur)")
    args = ap.parse_args()
    if not (ROOT / "ttyworld-ssh").exists() or not SCENE.exists():
        sys.exit("build first: make && make scene")

    cw, ch = (int(v) for v in args.cell.split("x"))
    atlas = build_atlas(cw, ch)
    W, H = args.cols * cw, args.rows * ch
    frames = take(Ground(SCENE), args.fps * args.sub)
    title = Title(W, H)
    n = len(frames) // args.sub
    fade_out = int(0.7 * args.fps)

    ff = subprocess.Popen([find_ffmpeg(), "-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24",
                           "-s", f"{W}x{H}", "-r", str(args.fps), "-i", "-", "-c:v", "libx264", "-preset", "medium",
                           "-crf", "18", "-pix_fmt", "yuv420p", "-movflags", "+faststart", args.out],
                          stdin=subprocess.PIPE)
    assert ff.stdin
    idx, acc = [0], [None, 0]

    def emit(sub_img):
        # Average `sub` consecutive subframes into one frame: a short shutter's worth of motion blur,
        # so cells glide between positions instead of snapping.
        acc[0] = sub_img if acc[0] is None else acc[0] + sub_img
        acc[1] += 1
        if acc[1] < args.sub:
            return
        img, acc[0], acc[1] = acc[0] / args.sub, None, 0
        k = idx[0]
        t = k / args.fps
        if t >= TITLE_AT:
            img = title.apply(img, t - TITLE_AT)
        gain = min(1.0, (n - k) / fade_out)
        ff.stdin.write(np.clip(img * gain + 0.5, 0, 255).astype(np.uint8).tobytes())
        idx[0] += 1

    intro = Intro(W, H)
    for k in range(int(round(INTRO * args.fps))):
        ff.stdin.write(np.clip(intro.frame(k / args.fps), 0, 255).astype(np.uint8).tobytes())
    print(f"rendering {n} frames ({n / args.fps:.1f} s, one continuous take)", flush=True)
    render_shot(frames, args, atlas, emit)
    ff.stdin.close()
    if ff.wait() != 0:
        return 1
    print(f"Wrote {args.out}: {W}x{H} @ {args.fps} fps, {INTRO + n / args.fps:.1f} s")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
