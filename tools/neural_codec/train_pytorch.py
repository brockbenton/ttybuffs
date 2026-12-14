#!/usr/bin/env python3
"""PR-14: Real PyTorch Perceptual Neural ASCII Codec Trainer.

Trains a compact int8 MLP (12 -> 48 -> 94) with differentiable Gumbel-Softmax
rendering through the real DejaVuSansMono FreeType glyph ink profiles in
font_shapes.h, optimizing a perceptual SSIM + Sobel edge-structure + MSE loss
on real rendered 3D scene patches (Purdue, Sponza, Taj Mahal HD) plus synthetic
geometric edge/gradient patches.

Exports quantized int8 weights + bit-exact C17 parity vectors to ttyworld_codec.h.
"""

from __future__ import annotations

import math
import os
import re
import subprocess
import sys
from pathlib import Path

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

ROOT = Path(__file__).resolve().parents[2]
FONT_SHAPES_H = ROOT / "font_shapes.h"
OUT_HEADER = ROOT / "ttyworld_codec.h"
TTY_BIN = ROOT / "ttyworld"

IN_DIM = 12
HIDDEN_DIM = 48
OUT_DIM = 94
SHIFT1 = 8


def load_font_shapes() -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Parse exact 2x4 FreeType ink vectors w[0..7], tangent (tx, ty), aniso from font_shapes.h."""
    txt = FONT_SHAPES_H.read_text(encoding="utf-8")
    pat = re.compile(
        r"\{\{([0-9eE.+\-, f]+)\},\s*([0-9eE.+\-]+)f,\s*([0-9eE.+\-]+)f,\s*"
        r"([0-9eE.+\-]+)f,\s*([0-9eE.+\-]+)f,\s*([0-9eE.+\-]+)f,\s*"
        r"([0-9eE.+\-]+)f,\s*([0-9eE.+\-]+)f\}"
    )
    matches = pat.findall(txt)
    assert len(matches) == 95, f"Expected 95 glyph entries in font_shapes.h, got {len(matches)}"
    # Skip glyph 0 (' ') -> indices 1..94 map to model outputs 0..93
    W = np.zeros((OUT_DIM, 8), dtype=np.float32)
    tangents = np.zeros((OUT_DIM, 2), dtype=np.float32)
    aniso = np.zeros((OUT_DIM,), dtype=np.float32)
    for i, m in enumerate(matches[1:]):
        ws = [float(x.strip().rstrip("f")) for x in m[0].split(",")]
        W[i] = ws
        tangents[i] = [float(m[5]), float(m[6])]
        aniso[i] = float(m[7])
    return W, tangents, aniso


def build_cleanliness_penalty() -> np.ndarray:
    """Mild perceptual preference for clean structural/tonal glyphs over noisy digits/letters."""
    pen = np.zeros((OUT_DIM,), dtype=np.float32)
    clean_chars = set(" .'`,-_:;~=+*oO#%@|/\\()[]{}<>^v\"!")
    for i in range(OUT_DIM):
        ch = chr(33 + i)
        if ch in clean_chars:
            pen[i] = 0.0
        elif ch.isdigit():
            pen[i] = 0.045
        elif ch.isalpha():
            pen[i] = 0.035
        else:
            pen[i] = 0.015
    return pen


def extract_real_scene_patches(rng: np.random.Generator, target_count: int = 24000) -> np.ndarray:
    """Render real 3D frames from Purdue, Sponza, and Taj Mahal HD via ./ttyworld --dump-frame
    and slice 2x4 luminance patches from the true 2x-pixel framebuffers."""
    if not TTY_BIN.exists():
        return np.zeros((0, 8), dtype=np.float32)

    scenes = [
        ("web/scenes/purdue_hd.obj", 160, 80, [
            (0.0, 2.5, -42.0, 0.0, 0.14),
            (35.0, 22.0, -75.0, -0.45, -0.22),
            (-25.0, 3.0, 20.0, 0.85, 0.08),
            (180.0, 14.0, -40.0, 1.35, -0.15),
        ]),
        ("web/scenes/sponza.obj", 160, 80, [
            (-8.5, 2.95, 0.0, -1.57, 0.06),
            (4.0, 6.2, -2.5, 1.20, -0.18),
            (-2.0, 2.2, 3.2, -0.60, 0.12),
        ]),
        ("web/scenes/taj_mahal_hd.obj", 160, 80, [
            (0.0, 2.15, -20.0, 0.0, 0.10),
            (12.0, 5.5, -14.0, -0.72, 0.02),
        ]),
    ]

    patches: list[np.ndarray] = []
    for rel_path, w, h, views in scenes:
        full_path = ROOT / rel_path
        if not full_path.exists():
            continue
        for sun_mode in ("high", "low"):
            stdin_lines = "\n".join(f"{x} {y} {z} {yaw} {pitch} 0.0" for x, y, z, yaw, pitch in views) + "\n"
            cmd = [
                str(TTY_BIN), "--dump-seq", "--width", str(w), "--height", str(h),
                "--mode", "2", "--sun", sun_mode, "--obj", str(full_path),
            ]
            proc = subprocess.run(cmd, input=stdin_lines.encode(), stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            if proc.returncode != 0:
                continue
            buf = proc.stdout
            cell_cnt = w * h
            frame_bytes = cell_cnt * 7  # glyphs(1) + fg(3) + bg(3)
            n_frames = len(buf) // frame_bytes
            for fi in range(n_frames):
                off = fi * frame_bytes
                fg = np.frombuffer(buf, dtype=np.uint8, count=cell_cnt * 3, offset=off + cell_cnt).reshape(h, w, 3)
                bg = np.frombuffer(buf, dtype=np.uint8, count=cell_cnt * 3, offset=off + cell_cnt * 4).reshape(h, w, 3)
                # Interleave fg (top half-pixel) and bg (bottom half-pixel) -> true (2*h, w, 3) RGB image!
                img = np.empty((h * 2, w, 3), dtype=np.float32)
                img[0::2] = fg.astype(np.float32) / 255.0
                img[1::2] = bg.astype(np.float32) / 255.0
                lum = 0.299 * img[..., 0] + 0.587 * img[..., 1] + 0.114 * img[..., 2]
                # Slice non-overlapping & strided 2x4 (width=2, height=4) patches
                H2, W2 = lum.shape
                for py in range(0, H2 - 4, 2):
                    for px in range(0, W2 - 2, 1):
                        p = lum[py:py + 4, px:px + 2].reshape(8)
                        if p.max() - p.min() > 0.015 or rng.random() < 0.08:
                            patches.append(p)

    if not patches:
        return np.zeros((0, 8), dtype=np.float32)
    arr = np.asarray(patches, dtype=np.float32)
    if len(arr) > target_count:
        idx = rng.choice(len(arr), size=target_count, replace=False)
        arr = arr[idx]
    return arr


def generate_synthetic_patches(rng: np.random.Generator, count: int = 36000) -> np.ndarray:
    """Generate crisp architectural edges, diagonals, thin strokes, corners, and tonal gradients."""
    # Sub-cell 2x4 coordinates centered in [-1, 1] x [-1, 1]
    xs = np.array([-0.5, 0.5] * 4, dtype=np.float32)
    ys = np.array([-0.75, -0.75, -0.25, -0.25, 0.25, 0.25, 0.75, 0.75], dtype=np.float32)
    out = np.empty((count, 8), dtype=np.float32)
    for i in range(count):
        kind = i % 5
        lo = rng.uniform(0.02, 0.65)
        hi = np.clip(lo + rng.uniform(0.08, 0.92), 0.05, 1.0)
        if rng.random() < 0.5:
            lo, hi = hi, lo
        if kind in (0, 1):
            # Oriented sharp/soft step edge (silhouettes, roofs, pillars, arches)
            ang = rng.uniform(0.0, math.tau)
            nx, ny = math.cos(ang), math.sin(ang)
            off = rng.uniform(-0.85, 0.85)
            sharp = rng.uniform(3.5, 18.0)
            t = 1.0 / (1.0 + np.exp(-sharp * (nx * xs + ny * ys - off)))
            out[i] = lo + (hi - lo) * t
        elif kind == 2:
            # Thin bar / wire / spire / window mullion
            ang = rng.uniform(0.0, math.pi)
            nx, ny = math.cos(ang), math.sin(ang)
            off = rng.uniform(-0.6, 0.6)
            width = rng.uniform(0.18, 0.55)
            d = np.abs(nx * xs + ny * ys - off)
            t = np.clip(1.0 - d / width, 0.0, 1.0)
            out[i] = lo + (hi - lo) * t
        elif kind == 3:
            # Corner / L-junction / window frame
            cx = rng.uniform(-0.4, 0.4)
            cy = rng.uniform(-0.5, 0.5)
            sx = 1.0 if rng.random() < 0.5 else -1.0
            sy = 1.0 if rng.random() < 0.5 else -1.0
            t = ((sx * (xs - cx) > 0) & (sy * (ys - cy) > 0)).astype(np.float32)
            out[i] = lo + (hi - lo) * t
        else:
            # Smooth shaded dome/column gradient + slight texture
            ang = rng.uniform(0.0, math.tau)
            gx, gy = math.cos(ang) * 0.45, math.sin(ang) * 0.45
            base = rng.uniform(0.08, 0.92)
            p = base + gx * xs + gy * ys + rng.normal(0.0, 0.03, size=8)
            out[i] = np.clip(p, 0.0, 1.0)
    return out


def extract_features_c17(patches: np.ndarray) -> np.ndarray:
    """Compute EXACT same 12 int8 features as ttyworld.c lines 1410-1428."""
    N = patches.shape[0]
    p_min = patches.min(axis=1, keepdims=True)
    p_max = patches.max(axis=1, keepdims=True)
    span = p_max - p_min
    inv_span = np.where(span > 0.04, 1.0 / np.maximum(span, 1e-6), 0.0)
    norm8 = np.where(span > 0.04, 2.0 * (patches - p_min) * inv_span - 1.0, 0.0)

    mean_l = patches.mean(axis=1, keepdims=True)
    f8 = 2.0 * mean_l - 1.0
    f9 = 2.0 * np.clip(span, 0.0, 1.0) - 1.0
    gx = ((patches[:, 1] - patches[:, 0]) + (patches[:, 3] - patches[:, 2]) +
          (patches[:, 5] - patches[:, 4]) + (patches[:, 7] - patches[:, 6])) * 0.25
    gy = ((patches[:, 4] + patches[:, 5] + patches[:, 6] + patches[:, 7]) -
          (patches[:, 0] + patches[:, 1] + patches[:, 2] + patches[:, 3])) * 0.25

    feats = np.concatenate([norm8, f8, f9, gx[:, None], gy[:, None]], axis=1)
    feats = np.clip(feats, -1.0, 1.0)
    # Match C17 q_feat: round to int8 in [-127, 127]
    q = np.where(feats >= 0.0, np.floor(feats * 127.0 + 0.5), np.ceil(feats * 127.0 - 0.5))
    return np.clip(q, -127, 127).astype(np.int8)


class PerceptualCodecNet(nn.Module):
    def __init__(self) -> None:
        super().__init__()
        self.fc1 = nn.Linear(IN_DIM, HIDDEN_DIM)
        self.fc2 = nn.Linear(HIDDEN_DIM, OUT_DIM)

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        h = F.relu(self.fc1(x))
        h = torch.clamp(h, 0.0, 1.0)
        return self.fc2(h)


def perceptual_patch_loss(
    logits: torch.Tensor,
    target: torch.Tensor,
    W_glyph: torch.Tensor,
    clean_pen: torch.Tensor,
    tau: float,
) -> torch.Tensor:
    """Differentiable Gumbel-Softmax ASCII rendering + SSIM + Sobel edge + MSE loss."""
    probs = F.gumbel_softmax(logits, tau=tau, hard=False, dim=-1)  # [B, 94]
    w_hat = probs @ W_glyph  # [B, 8]

    # Closed-form optimal (fg, bg) least-squares fit per patch for the soft glyph w_hat
    sum_w = w_hat.sum(dim=1, keepdim=True)
    sum_w2 = (w_hat * w_hat).sum(dim=1, keepdim=True)
    sum_y = target.sum(dim=1, keepdim=True)
    sum_wy = (w_hat * target).sum(dim=1, keepdim=True)
    denom = 8.0 * sum_w2 - sum_w * sum_w
    dl = (8.0 * sum_wy - sum_w * sum_y) / (denom + 1e-4)
    bg = (sum_y - sum_w * dl) * 0.125
    bg = torch.clamp(bg, 0.0, 1.0)
    fg = torch.clamp(bg + dl, 0.0, 1.0)
    y_hat = bg + (fg - bg) * w_hat  # [B, 8]

    # 1. Pixel MSE
    mse = F.mse_loss(y_hat, target)

    # 2. Patch-level Structural Similarity (SSIM) over 2x4 patch
    mu_x = target.mean(dim=1)
    mu_y = y_hat.mean(dim=1)
    vx = ((target - mu_x[:, None]) ** 2).mean(dim=1)
    vy = ((y_hat - mu_y[:, None]) ** 2).mean(dim=1)
    vxy = ((target - mu_x[:, None]) * (y_hat - mu_y[:, None])).mean(dim=1)
    c1, c2 = 0.01 ** 2, 0.03 ** 2
    ssim = ((2.0 * mu_x * mu_y + c1) * (2.0 * vxy + c2)) / (
        (mu_x ** 2 + mu_y ** 2 + c1) * (vx + vy + c2) + 1e-6
    )
    ssim_loss = (1.0 - ssim).mean()

    # 3. Sobel-like horizontal & vertical gradient structure loss
    gx_t = (target[:, 1::2] - target[:, 0::2])
    gx_p = (y_hat[:, 1::2] - y_hat[:, 0::2])
    gy_t = (target[:, 2:] - target[:, :-2])
    gy_p = (y_hat[:, 2:] - y_hat[:, :-2])
    edge_loss = F.mse_loss(gx_p, gx_t) + F.mse_loss(gy_p, gy_t)

    # 4. Mild clean-glyph aesthetic prior
    prior_loss = (probs * clean_pen[None, :]).sum(dim=1).mean()

    return mse + 0.35 * ssim_loss + 0.45 * edge_loss + 0.08 * prior_loss


def quantize_and_infer_c17(
    model: PerceptualCodecNet,
    x_q: np.ndarray,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Quantize trained PyTorch weights to exact C17 tty_codec_infer int8/int32 format."""
    w1_f = model.fc1.weight.detach().cpu().numpy()  # [H, 12]
    b1_f = model.fc1.bias.detach().cpu().numpy()    # [H]
    w2_f = model.fc2.weight.detach().cpu().numpy()  # [94, H]
    b2_f = model.fc2.bias.detach().cpu().numpy()    # [94]

    # Layer 1: x_q is x_float * 127; after w1_q * x_q + b1_q we shift right by SHIFT1 (8 -> /256)
    # To map float hidden h in [0, 1] -> int8 h_q in [0, 127]:
    # h_q = (w1_q * (x_f * 127) + b1_q) / 256  =>  w1_q * (127/256) = w1_f * 127  =>  w1_q = w1_f * 256
    # Scale w1 cleanly so max(|w1_q|) <= 127 by absorbing scale s1 into w2!
    max_w1 = max(float(np.max(np.abs(w1_f))), 1e-6)
    s1 = 126.0 / (max_w1 * 256.0)
    # Wait: if w1_q = round(w1_f * 256 * s1), then h_q = round(h_f * 127 * s1) clamped to [0, 127]
    # Better: ensure h_f * 127 * s1 fits in [0, 127] without saturating!
    s1 = min(1.0, 126.0 / (max_w1 * 256.0))
    w1_q = np.clip(np.round(w1_f * 256.0 * s1), -127, 127).astype(np.int8)
    b1_q = np.round(b1_f * 127.0 * 256.0 * s1).astype(np.int32)

    max_w2 = max(float(np.max(np.abs(w2_f))), 1e-6)
    s2 = 126.0 / max_w2
    w2_q = np.clip(np.round(w2_f * s2), -127, 127).astype(np.int8)
    # b2_q matches h_q scale = 127 * s1
    b2_q = np.round(b2_f * s2 * 127.0 * s1).astype(np.int32)

    # Run bit-exact C17 integer inference on x_q
    h = x_q.astype(np.int32) @ w1_q.astype(np.int32).T + b1_q[None, :]
    h = np.maximum(h, 0) >> SHIFT1
    h = np.minimum(h, 127)
    logits = h @ w2_q.astype(np.int32).T + b2_q[None, :]
    preds = (np.argmax(logits, axis=1) + 1).astype(np.uint8)
    return w1_q, b1_q, w2_q, b2_q, preds


def format_array(vals: np.ndarray, per_line: int = 16) -> str:
    flat = [str(int(v)) for v in vals.flatten()]
    lines = []
    for i in range(0, len(flat), per_line):
        lines.append("    " + ", ".join(flat[i:i + per_line]) + ",")
    return "\n".join(lines)


def main() -> int:
    torch.set_num_threads(os.cpu_count() or 8)
    torch.manual_seed(42)
    rng = np.random.default_rng(42)

    W_np, _, _ = load_font_shapes()
    clean_np = build_cleanliness_penalty()

    real_p = extract_real_scene_patches(rng, target_count=24000)
    synth_p = generate_synthetic_patches(rng, count=36000)
    patches = np.concatenate([real_p, synth_p], axis=0) if len(real_p) else synth_p
    rng.shuffle(patches)
    print(f"Dataset: {len(real_p)} real 3D scene patches + {len(synth_p)} synthetic patches = {len(patches)} total")

    x_q = extract_features_c17(patches)
    x_f = x_q.astype(np.float32) / 127.0

    # Train / val split
    n_val = 4000
    x_tr, y_tr = torch.from_numpy(x_f[:-n_val]), torch.from_numpy(patches[:-n_val])
    x_va, y_va = torch.from_numpy(x_f[-n_val:]), torch.from_numpy(patches[-n_val:])
    x_va_q, y_va_np = x_q[-n_val:], patches[-n_val:]

    W_t = torch.from_numpy(W_np)
    clean_t = torch.from_numpy(clean_np)

    model = PerceptualCodecNet()
    opt = torch.optim.AdamW(model.parameters(), lr=4e-3, weight_decay=1e-4)
    epochs = 26
    batch_size = 512
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=epochs)

    for ep in range(epochs):
        model.train()
        perm = torch.randperm(len(x_tr))
        tau = max(0.18, 1.15 * (0.90 ** ep))
        tot_loss = 0.0
        n_b = 0
        for i in range(0, len(x_tr), batch_size):
            idx = perm[i:i + batch_size]
            xb, yb = x_tr[idx], y_tr[idx]
            opt.zero_grad()
            logits = model(xb)
            loss = perceptual_patch_loss(logits, yb, W_t, clean_t, tau)
            loss.backward()
            opt.step()
            # Keep layer-1 weights bounded so int8 quantization has zero clipping loss
            with torch.no_grad():
                model.fc1.weight.clamp_(-0.48, 0.48)
            tot_loss += float(loss.item())
            n_b += 1
        sched.step()
        if (ep + 1) in (1, 10, 20, epochs):
            model.eval()
            with torch.no_grad():
                val_logits = model(x_va)
                val_loss = float(perceptual_patch_loss(val_logits, y_va, W_t, clean_t, 0.15).item())
            print(f"Epoch {ep + 1:2d}/{epochs} | tau={tau:.2f} | train_loss={tot_loss / n_b:.4f} | val_loss={val_loss:.4f}")

    # Quantize & evaluate int8 perceptual reconstruction vs float32
    w1_q, b1_q, w2_q, b2_q, preds_q = quantize_and_infer_c17(model, x_va_q)
    with torch.no_grad():
        preds_f = (torch.argmax(model(x_va), dim=1).numpy() + 1).astype(np.uint8)
    agreement = float(np.mean(preds_q == preds_f)) * 100.0
    unique_glyphs = len(np.unique(preds_q))

    # Measure true pixel MSE of quantized int8 codec on validation patches
    w_sel = W_np[preds_q - 1]
    sw = w_sel.sum(axis=1, keepdims=True)
    sw2 = (w_sel * w_sel).sum(axis=1, keepdims=True)
    sy = y_va_np.sum(axis=1, keepdims=True)
    swy = (w_sel * y_va_np).sum(axis=1, keepdims=True)
    dl = (8.0 * swy - sw * sy) / np.maximum(8.0 * sw2 - sw * sw, 1e-4)
    bg = np.clip((sy - sw * dl) * 0.125, 0.0, 1.0)
    fg = np.clip(bg + dl, 0.0, 1.0)
    recon = bg + (fg - bg) * w_sel
    val_mse = float(np.mean((recon - y_va_np) ** 2))
    print(f"Quantized int8 vs float32 agreement: {agreement:.2f}% | Val MSE: {val_mse:.5f} | Active glyphs: {unique_glyphs}/94")

    # Reference parity vectors (16 diverse validation patches)
    ref_in = x_va_q[:16]
    ref_out = preds_q[:16]
    weight_bytes = w1_q.size + b1_q.size * 4 + w2_q.size + b2_q.size * 4

    ref_in_lines = "\n".join(
        "    {" + ", ".join(str(int(v)) for v in row) + "}," for row in ref_in
    )
    ref_out_str = ", ".join(str(int(v)) for v in ref_out)

    header = f"""/* Auto-generated by tools/neural_codec/train_pytorch.py — do not edit by hand. */
/* PyTorch Gumbel-Softmax SSIM+Edge perceptual int8 ASCII codec ({IN_DIM} -> {HIDDEN_DIM} -> {OUT_DIM}, {weight_bytes} bytes). */
#ifndef TTYWORLD_CODEC_H
#define TTYWORLD_CODEC_H

#include <stdint.h>

#define TTY_CODEC_IN {IN_DIM}
#define TTY_CODEC_HIDDEN {HIDDEN_DIM}
#define TTY_CODEC_OUT {OUT_DIM}
#define TTY_CODEC_SHIFT1 {SHIFT1}
#define TTY_CODEC_WEIGHT_BYTES {weight_bytes}

static const int8_t tty_codec_w1[TTY_CODEC_HIDDEN * TTY_CODEC_IN] = {{
{format_array(w1_q, 12)}
}};

static const int32_t tty_codec_b1[TTY_CODEC_HIDDEN] = {{
{format_array(b1_q, 8)}
}};

static const int8_t tty_codec_w2[TTY_CODEC_OUT * TTY_CODEC_HIDDEN] = {{
{format_array(w2_q, 16)}
}};

static const int32_t tty_codec_b2[TTY_CODEC_OUT] = {{
{format_array(b2_q, 12)}
}};

#define TTY_CODEC_REF_N 16
static const int8_t tty_codec_ref_in[TTY_CODEC_REF_N][TTY_CODEC_IN] = {{
{ref_in_lines}
}};
static const uint8_t tty_codec_ref_out[TTY_CODEC_REF_N] = {{
    {ref_out_str}
}};

#endif
"""
    OUT_HEADER.write_text(header, encoding="utf-8")
    print(f"Wrote {OUT_HEADER} ({weight_bytes} weight bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
