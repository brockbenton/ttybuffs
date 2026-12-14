#!/usr/bin/env python3
"""Deterministic 60 FPS showcase video recorder for ttyworld.

Streams camera poses into `./ttyworld --dump-seq`, composites crisp FreeType
ASCII + half-block cells via NumPy, and encodes a 60 FPS H.264 MP4 via ffmpeg.

Example:
    python3 tools/record_video.py --scene taj_mahal_hd --sun low --seconds 6 --out showcase.mp4
"""

from __future__ import annotations

import argparse
import math
import subprocess
import sys
import time
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import font_bake  # noqa: E402


SCENES = {
    "taj_mahal_hd": {
        "obj": "web/scenes/taj_mahal_hd.obj",
        "start": (0.0, 1.65, -20.0, 0.0, 0.10),
        "end": (3.5, 3.0, -10.0, 0.25, 0.16),
    },
    "observatory_hd": {
        "obj": "web/scenes/observatory_hd.obj",
        "start": (0.0, 1.65, -8.5, 0.0, 0.04),
        "end": (1.4, 2.0, -4.5, 0.22, 0.10),
    },
}


def smoothstep(t: float) -> float:
    return t * t * (3.0 - 2.0 * t)


def build_glyph_atlas(pixel_height: int) -> tuple[np.ndarray, int, int]:
    """Build [128, cell_h, cell_w] float32 alpha atlas for ASCII + half-blocks."""
    font_path = next((p for p in font_bake.DEFAULT_FONTS if Path(p).exists()), None)
    if not font_path:
        raise RuntimeError("No monospace TTF font found for video rendering")
    bitmaps, cell_w, cell_h = font_bake.rasterize_glyphs_freetype(font_path, pixel_height)
    atlas = np.zeros((128, cell_h, cell_w), dtype=np.float32)
    for idx, buf in enumerate(bitmaps):
        atlas[0x20 + idx] = np.asarray(buf, dtype=np.float32).reshape(cell_h, cell_w)
    half = cell_h // 2
    atlas[1, :half, :] = 1.0  # TTY_GLYPH_HALF_TOP
    atlas[2, half:, :] = 1.0  # TTY_GLYPH_HALF_BOT
    return atlas, cell_w, cell_h


def main() -> int:
    ap = argparse.ArgumentParser(description="Render a deterministic 60 FPS ttyworld MP4.")
    ap.add_argument("--scene", choices=sorted(SCENES), default="taj_mahal_hd")
    ap.add_argument("--sun", choices=["high", "low", "night"], default="low")
    ap.add_argument("--mode", type=int, default=1, help="1=Hybrid2x 2=Pixels2x 3=PureASCII")
    ap.add_argument("--palette", type=int, default=0, help="0=Full 1=Sandstone 2=Moonlit 3=AmberCRT 4=Blueprint 5=PICO8")
    ap.add_argument("--cols", type=int, default=160)
    ap.add_argument("--rows", type=int, default=56)
    ap.add_argument("--font-px", type=int, default=16)
    ap.add_argument("--fps", type=int, default=60)
    ap.add_argument("--seconds", type=float, default=5.0)
    ap.add_argument("--out", default="ttyworld_showcase.mp4")
    args = ap.parse_args()

    cfg = SCENES[args.scene]
    atlas, cw, ch = build_glyph_atlas(args.font_px)
    vid_w = args.cols * cw
    vid_h = args.rows * ch
    # H.264 yuv420p requires even dimensions
    pad_w = vid_w + (vid_w & 1)
    pad_h = vid_h + (vid_h & 1)

    n_frames = max(1, int(round(args.seconds * args.fps)))
    sx, sy, sz, syaw, spitch = cfg["start"]
    ex, ey, ez, eyaw, epitch = cfg["end"]
    poses = []
    for i in range(n_frames):
        u = i / max(1, n_frames - 1)
        s = smoothstep(u)
        x = sx + (ex - sx) * s + 0.12 * math.sin(u * math.tau)
        y = sy + (ey - sy) * s
        z = sz + (ez - sz) * s
        yaw = syaw + (eyaw - syaw) * s
        pitch = spitch + (epitch - spitch) * s
        t = i / float(args.fps)
        poses.append(f"{x:.5f} {y:.5f} {z:.5f} {yaw:.5f} {pitch:.5f} {t:.5f}\n")

    t0 = time.monotonic()
    tty_cmd = [
        "./ttyworld",
        "--obj", cfg["obj"],
        "--dump-seq",
        "--width", str(args.cols),
        "--height", str(args.rows),
        "--mode", str(args.mode),
        "--sun", args.sun,
        "--palette", str(args.palette),
    ]
    ff_cmd = [
        "ffmpeg", "-y", "-loglevel", "error",
        "-f", "rawvideo", "-pix_fmt", "rgb24",
        "-s", f"{pad_w}x{pad_h}", "-r", str(args.fps),
        "-i", "-",
        "-c:v", "libx264", "-preset", "fast", "-crf", "16",
        "-pix_fmt", "yuv420p", args.out,
    ]

    tty_proc = subprocess.Popen(tty_cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    ff_proc = subprocess.Popen(ff_cmd, stdin=subprocess.PIPE)
    assert tty_proc.stdin and tty_proc.stdout and ff_proc.stdin

    n_cells = args.cols * args.rows
    frame_bytes = n_cells * 7
    canvas = np.zeros((pad_h, pad_w, 3), dtype=np.uint8)

    try:
        for pose in poses:
            tty_proc.stdin.write(pose.encode("ascii"))
        tty_proc.stdin.close()

        for _ in range(n_frames):
            raw = tty_proc.stdout.read(frame_bytes)
            if len(raw) != frame_bytes:
                raise RuntimeError(f"Short frame read ({len(raw)} != {frame_bytes})")
            g = np.frombuffer(raw, dtype=np.uint8, count=n_cells, offset=0).reshape(args.rows, args.cols) & 127
            fg = np.frombuffer(raw, dtype=np.uint8, count=n_cells * 3, offset=n_cells).reshape(args.rows, args.cols, 1, 1, 3)
            bg = np.frombuffer(raw, dtype=np.uint8, count=n_cells * 3, offset=n_cells * 4).reshape(args.rows, args.cols, 1, 1, 3)

            alpha = atlas[g][..., None]  # (rows, cols, ch, cw, 1)
            blended = (bg * (1.0 - alpha) + fg * alpha + 0.5).astype(np.uint8)
            img = blended.transpose(0, 2, 1, 3, 4).reshape(vid_h, vid_w, 3)
            canvas[:vid_h, :vid_w] = img
            ff_proc.stdin.write(canvas.tobytes())
    finally:
        tty_proc.stdout.close()
        ff_proc.stdin.close()
        tty_rc = tty_proc.wait()
        ff_rc = ff_proc.wait()

    if tty_rc != 0 or ff_rc != 0:
        raise RuntimeError(f"Pipeline failed (ttyworld={tty_rc}, ffmpeg={ff_rc})")
    dt = time.monotonic() - t0
    print(f"Wrote {args.out} ({pad_w}x{pad_h} @ {args.fps}fps, {n_frames} frames) in {dt:.2f}s")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
