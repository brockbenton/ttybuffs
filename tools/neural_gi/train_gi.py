#!/usr/bin/env python3
"""PR-15: Real-Time Neural Global Illumination (Screen-Space Bounce Light) Trainer.

Generates an offline 2-bounce multi-radius screen-space radiosity dataset from
real rendered 3D frames of Crytek Sponza, Purdue University, and Taj Mahal HD
across Day, Sunset, and Night presets via ./ttyworld --dump-seq.

Trains a compact PyTorch MLP (12 -> 24 -> 3) to predict indirect bounce-light RGB
from fast local + near/wide neighborhood features, quantizes to int8 (~1 KB), and
exports ttyworld_gi.h for zero-allocation real-time inference in tty_postprocess().
"""

from __future__ import annotations

import math
import os
import subprocess
from pathlib import Path

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

ROOT = Path(__file__).resolve().parents[2]
TTY_BIN = ROOT / "ttyworld"
OUT_HEADER = ROOT / "ttyworld_gi.h"

IN_DIM = 12
HIDDEN_DIM = 24
OUT_DIM = 3
SHIFT1 = 8
SHIFT2 = 8


def render_scene_frames() -> list[np.ndarray]:
    """Render real 3D RGB frames from Sponza, Purdue, and Taj Mahal HD."""
    scenes = [
        ("web/scenes/sponza.obj", 140, 70, [
            (-8.5, 2.95, 0.0, -1.57, 0.06),
            (6.0, 3.1, -1.5, 1.57, 0.04),
            (0.0, 6.2, -3.5, 0.40, -0.20),
            (-4.0, 2.2, 4.0, -0.90, 0.10),
        ]),
        ("web/scenes/purdue_hd.obj", 140, 70, [
            (0.0, 2.5, -42.0, 0.0, 0.14),
            (32.0, 18.0, -68.0, -0.45, -0.18),
            (-22.0, 2.8, 18.0, 0.85, 0.08),
            (175.0, 12.0, -35.0, 1.35, -0.12),
        ]),
        ("web/scenes/taj_mahal_hd.obj", 140, 70, [
            (0.0, 2.15, -20.0, 0.0, 0.10),
            (11.0, 4.8, -13.0, -0.72, 0.04),
        ]),
    ]
    frames: list[np.ndarray] = []
    for rel, w, h, views in scenes:
        full = ROOT / rel
        if not full.exists():
            continue
        for sun_mode in ("high", "low", "night"):
            stdin_lines = "\n".join(f"{x} {y} {z} {yaw} {pitch} 0.0" for x, y, z, yaw, pitch in views) + "\n"
            cmd = [
                str(TTY_BIN), "--dump-seq", "--width", str(w), "--height", str(h),
                "--mode", "2", "--sun", sun_mode, "--obj", str(full),
            ]
            proc = subprocess.run(cmd, input=stdin_lines.encode(), stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            if proc.returncode != 0:
                continue
            buf = proc.stdout
            cnt = w * h
            fbytes = cnt * 7
            nf = len(buf) // fbytes
            for fi in range(nf):
                off = fi * fbytes
                fg = np.frombuffer(buf, dtype=np.uint8, count=cnt * 3, offset=off + cnt).reshape(h, w, 3)
                bg = np.frombuffer(buf, dtype=np.uint8, count=cnt * 3, offset=off + cnt * 4).reshape(h, w, 3)
                rgb = (fg.astype(np.float32) + bg.astype(np.float32)) * (0.5 / 255.0)
                frames.append(rgb)
    return frames


def box_blur(img: np.ndarray, rad: int) -> np.ndarray:
    """Fast separable box blur over HxWxC image."""
    k = 2 * rad + 1
    p = np.pad(img, ((0, 0), (rad, rad), (0, 0)), mode="edge")
    cs = np.cumsum(np.pad(p, ((0, 0), (1, 0), (0, 0)), mode="constant"), axis=1)
    tmp = (cs[:, k:, :] - cs[:, :-k, :]) / float(k)
    p2 = np.pad(tmp, ((rad, rad), (0, 0), (0, 0)), mode="edge")
    cs2 = np.cumsum(np.pad(p2, ((1, 0), (0, 0), (0, 0)), mode="constant"), axis=0)
    return (cs2[k:, :, :] - cs2[:-k, :, :]) / float(k)


def compute_offline_2bounce_gi(rgb: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Compute exact screen-space input features (H, W, 12) and offline 2-bounce
    multi-radius radiosity ground-truth bounce RGB (H, W, 3)."""
    H, W, _ = rgb.shape
    lum = 0.299 * rgb[..., 0] + 0.587 * rgb[..., 1] + 0.114 * rgb[..., 2]

    # Fast runtime-identical near (r=2) and wide (r=7) neighborhood averages
    near = box_blur(rgb, 2)
    wide = box_blur(rgb, 7)

    # Local contrast / corner enclosure proxy: how much brighter surroundings are than local cell
    near_lum = 0.299 * near[..., 0] + 0.587 * near[..., 1] + 0.114 * near[..., 2]
    wide_lum = 0.299 * wide[..., 0] + 0.587 * wide[..., 1] + 0.114 * wide[..., 2]
    enclosure = np.clip((wide_lum - lum) * 1.8 + 0.35, 0.0, 1.0)
    chroma = np.max(wide, axis=-1) - np.min(wide, axis=-1)

    # 12 input features matching tty_neural_gi() in ttyworld.c
    feats = np.stack([
        rgb[..., 0], rgb[..., 1], rgb[..., 2],
        near[..., 0], near[..., 1], near[..., 2],
        wide[..., 0], wide[..., 1], wide[..., 2],
        lum, enclosure, chroma,
    ], axis=-1)

    # Offline ground-truth 2-bounce radiosity:
    # Cast 24 golden-angle rays across radii 2..18 with inverse-distance + chroma-boosted bounce
    bounce1 = np.zeros_like(rgb)
    w_tot = np.zeros((H, W, 1), dtype=np.float32) + 1e-5
    yy, xx = np.mgrid[0:H, 0:W]
    golden = 2.39996323
    for k in range(24):
        ang = k * golden
        rad = 2.0 + (k / 23.0) * 16.0
        dy = int(round(math.sin(ang) * rad * 0.65))
        dx = int(round(math.cos(ang) * rad))
        sy = np.clip(yy + dy, 0, H - 1)
        sx = np.clip(xx + dx, 0, W - 1)
        sc = rgb[sy, sx]
        sl = lum[sy, sx, None]
        sc_max = np.max(sc, axis=-1, keepdims=True)
        sc_min = np.min(sc, axis=-1, keepdims=True)
        sat = sc_max - sc_min
        # Strongly lit & colorful surfaces radiate more indirect bounce light
        emit = sc * (0.55 + 0.95 * sat) * (0.35 + 0.65 * sl)
        falloff = 1.0 / (1.0 + 0.14 * rad)
        bounce1 += emit * falloff
        w_tot += falloff
    bounce1 /= w_tot

    # Second bounce: diffuse radiosity of bounce1 + subtle warm sky/ground fill
    bounce2 = box_blur(bounce1, 5) * 0.55 + bounce1 * 0.45

    # Physical reception: shadow cavities & midtones receive rich bounce; already-clipped highlights get less
    shadow_gain = (1.0 - 0.65 * lum[..., None]) * (0.55 + 0.65 * enclosure[..., None])
    # Surface albedo modulates how much bounce light it reflects back to the eye
    albedo_tint = 0.45 + 0.55 * rgb
    target_gi = np.clip(bounce2 * shadow_gain * albedo_tint * 0.52, 0.0, 0.48)
    return feats, target_gi


class NeuralGINet(nn.Module):
    def __init__(self) -> None:
        super().__init__()
        self.fc1 = nn.Linear(IN_DIM, HIDDEN_DIM)
        self.fc2 = nn.Linear(HIDDEN_DIM, OUT_DIM)

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        h = torch.clamp(F.relu(self.fc1(x)), 0.0, 1.0)
        return torch.clamp(self.fc2(h), 0.0, 0.5)


def quantize_and_infer_c17(
    model: NeuralGINet, x_q: np.ndarray
) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Quantize to exact C17 int8/int32 inference format returning uint8 GI delta in [0, 127]."""
    w1_f = model.fc1.weight.detach().cpu().numpy()
    b1_f = model.fc1.bias.detach().cpu().numpy()
    w2_f = model.fc2.weight.detach().cpu().numpy()
    b2_f = model.fc2.bias.detach().cpu().numpy()

    max_w1 = max(float(np.max(np.abs(w1_f))), 1e-6)
    s1 = min(1.0, 126.0 / (max_w1 * 256.0))
    w1_q = np.clip(np.round(w1_f * 256.0 * s1), -127, 127).astype(np.int8)
    b1_q = np.round(b1_f * 127.0 * 256.0 * s1).astype(np.int32)

    # Output scale: float GI in [0, 0.5] -> uint8 pixel delta [0, 127] (out_f * 255)
    # After h_q * w2_q + b2_q, shift right by SHIFT2 (8 -> /256):
    # (h_f * 127 * s1) * w2_q / 256 = out_f * 255  =>  w2_q = w2_f * (255 * 256) / (127 * s1)
    scale_w2 = (255.0 * 256.0) / (127.0 * s1)
    # Clamp w2_f during training so w2_q stays cleanly inside [-127, 127]
    w2_q = np.clip(np.round(w2_f * scale_w2), -127, 127).astype(np.int8)
    b2_q = np.round(b2_f * 255.0 * 256.0).astype(np.int32)

    # Exact C17 integer inference
    h = x_q.astype(np.int32) @ w1_q.astype(np.int32).T + b1_q[None, :]
    h = np.minimum(np.maximum(h, 0) >> SHIFT1, 127)
    out = h @ w2_q.astype(np.int32).T + b2_q[None, :]
    out = np.clip(out >> SHIFT2, 0, 127).astype(np.uint8)
    return w1_q, b1_q, w2_q, b2_q, out


def format_array(vals: np.ndarray, per_line: int = 12) -> str:
    flat = [str(int(v)) for v in vals.flatten()]
    return "\n".join(
        "    " + ", ".join(flat[i:i + per_line]) + "," for i in range(0, len(flat), per_line)
    )


def main() -> int:
    torch.set_num_threads(os.cpu_count() or 8)
    torch.manual_seed(1337)
    rng = np.random.default_rng(1337)

    frames = render_scene_frames()
    print(f"Rendered {len(frames)} real 3D frames across Sponza, Purdue, and Taj Mahal HD")
    xs_list, ys_list = [], []
    for f in frames:
        feat, gi = compute_offline_2bounce_gi(f)
        xs_list.append(feat.reshape(-1, IN_DIM))
        ys_list.append(gi.reshape(-1, OUT_DIM))
    X = np.concatenate(xs_list, axis=0)
    Y = np.concatenate(ys_list, axis=0)
    idx = rng.choice(len(X), size=min(80000, len(X)), replace=False)
    X, Y = X[idx], Y[idx]
    print(f"Training Neural GI on {len(X)} screen-space radiosity samples")

    # Quantize input features to uint8 [0, 127] matching C17 runtime
    X_q = np.clip(np.round(X * 127.0), 0, 127).astype(np.int8)
    X_f = X_q.astype(np.float32) / 127.0

    n_val = 6000
    x_tr, y_tr = torch.from_numpy(X_f[:-n_val]), torch.from_numpy(Y[:-n_val])
    x_va, y_va = torch.from_numpy(X_f[-n_val:]), torch.from_numpy(Y[-n_val:])
    x_va_q, y_va_np = X_q[-n_val:], Y[-n_val:]

    model = NeuralGINet()
    opt = torch.optim.AdamW(model.parameters(), lr=6e-3, weight_decay=1e-4)
    epochs = 24
    batch_size = 512
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=epochs)

    for ep in range(epochs):
        model.train()
        perm = torch.randperm(len(x_tr))
        tot = 0.0
        nb = 0
        for i in range(0, len(x_tr), batch_size):
            b = perm[i:i + batch_size]
            opt.zero_grad()
            pred = model(x_tr[b])
            loss = F.smooth_l1_loss(pred, y_tr[b], beta=0.04)
            loss.backward()
            opt.step()
            with torch.no_grad():
                model.fc1.weight.clamp_(-0.48, 0.48)
                model.fc2.weight.clamp_(-0.24, 0.24)
            tot += float(loss.item())
            nb += 1
        sched.step()
        if (ep + 1) in (1, 12, epochs):
            model.eval()
            with torch.no_grad():
                vl = float(F.smooth_l1_loss(model(x_va), y_va, beta=0.04).item())
            print(f"Epoch {ep + 1:2d}/{epochs} | train_loss={tot / nb:.5f} | val_loss={vl:.5f}")

    w1_q, b1_q, w2_q, b2_q, out_q = quantize_and_infer_c17(model, x_va_q)
    mae_px = float(np.mean(np.abs(out_q.astype(np.float32) - y_va_np * 255.0)))
    weight_bytes = w1_q.size + b1_q.size * 4 + w2_q.size + b2_q.size * 4
    print(f"Quantized int8 Neural GI MAE vs 2-bounce ground truth: {mae_px:.2f} / 255 RGB | Weights: {weight_bytes} bytes")

    ref_in = x_va_q[:8]
    ref_out = out_q[:8]
    ref_in_lines = "\n".join("    {" + ", ".join(str(int(v)) for v in row) + "}," for row in ref_in)
    ref_out_lines = "\n".join("    {" + ", ".join(str(int(v)) for v in row) + "}," for row in ref_out)

    header = f"""/* Auto-generated by tools/neural_gi/train_gi.py — do not edit by hand. */
/* PyTorch Real-Time Neural Global Illumination int8 shader ({IN_DIM} -> {HIDDEN_DIM} -> {OUT_DIM}, {weight_bytes} bytes). */
#ifndef TTYWORLD_GI_H
#define TTYWORLD_GI_H

#include <stdint.h>

#define TTY_GI_IN {IN_DIM}
#define TTY_GI_HIDDEN {HIDDEN_DIM}
#define TTY_GI_OUT {OUT_DIM}
#define TTY_GI_SHIFT1 {SHIFT1}
#define TTY_GI_SHIFT2 {SHIFT2}
#define TTY_GI_WEIGHT_BYTES {weight_bytes}

static const int8_t tty_gi_w1[TTY_GI_HIDDEN * TTY_GI_IN] = {{
{format_array(w1_q, 12)}
}};

static const int32_t tty_gi_b1[TTY_GI_HIDDEN] = {{
{format_array(b1_q, 8)}
}};

static const int8_t tty_gi_w2[TTY_GI_OUT * TTY_GI_HIDDEN] = {{
{format_array(w2_q, 12)}
}};

static const int32_t tty_gi_b2[TTY_GI_OUT] = {{
{format_array(b2_q, 3)}
}};

#define TTY_GI_REF_N 8
static const int8_t tty_gi_ref_in[TTY_GI_REF_N][TTY_GI_IN] = {{
{ref_in_lines}
}};
static const uint8_t tty_gi_ref_out[TTY_GI_REF_N][TTY_GI_OUT] = {{
{ref_out_lines}
}};

#endif
"""
    OUT_HEADER.write_text(header, encoding="utf-8")
    print(f"Wrote {OUT_HEADER} ({weight_bytes} weight bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
