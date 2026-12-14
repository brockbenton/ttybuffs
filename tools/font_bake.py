#!/usr/bin/env python3
"""Offline monospace font baker for ttyworld (PR-7).

Rasterizes all 95 printable ASCII glyphs (0x20..0x7E) using libfreetype via
ctypes (no third-party Python packages required) and emits font_shapes.h with
normalized 2x4 (8D) sub-cell shape descriptors, precomputed regression stats,
and dominant edge orientation vectors.
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.util
import math
import os
import sys
from pathlib import Path

DEFAULT_FONTS = [
    "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    "/usr/share/fonts/liberation/LiberationMono-Regular.ttf",
    "/usr/share/fonts/TTF/Hack-Regular.ttf",
]

# FreeType constants
FT_LOAD_RENDER = 1 << 2


class FT_Vector(ctypes.Structure):
    _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]


class FT_Bitmap(ctypes.Structure):
    _fields_ = [
        ("rows", ctypes.c_uint),
        ("width", ctypes.c_uint),
        ("pitch", ctypes.c_int),
        ("buffer", ctypes.POINTER(ctypes.c_ubyte)),
        ("num_grays", ctypes.c_ushort),
        ("pixel_mode", ctypes.c_ubyte),
        ("palette_mode", ctypes.c_ubyte),
        ("palette", ctypes.c_void_p),
    ]


class FT_Glyph_Metrics(ctypes.Structure):
    _fields_ = [
        ("width", ctypes.c_long),
        ("height", ctypes.c_long),
        ("horiBearingX", ctypes.c_long),
        ("horiBearingY", ctypes.c_long),
        ("horiAdvance", ctypes.c_long),
        ("vertBearingX", ctypes.c_long),
        ("vertBearingY", ctypes.c_long),
        ("vertAdvance", ctypes.c_long),
    ]


class FT_GlyphSlotRec(ctypes.Structure):
    _fields_ = [
        ("library", ctypes.c_void_p),
        ("face", ctypes.c_void_p),
        ("next", ctypes.c_void_p),
        ("glyph_index", ctypes.c_uint),
        ("generic_data", ctypes.c_void_p),
        ("generic_finalizer", ctypes.c_void_p),
        ("metrics", FT_Glyph_Metrics),
        ("linearHoriAdvance", ctypes.c_long),
        ("linearVertAdvance", ctypes.c_long),
        ("advance", FT_Vector),
        ("format", ctypes.c_uint),
        ("bitmap", FT_Bitmap),
        ("bitmap_left", ctypes.c_int),
        ("bitmap_top", ctypes.c_int),
    ]


class FT_BBox(ctypes.Structure):
    _fields_ = [
        ("xMin", ctypes.c_long),
        ("yMin", ctypes.c_long),
        ("xMax", ctypes.c_long),
        ("yMax", ctypes.c_long),
    ]


class FT_Size_Metrics(ctypes.Structure):
    _fields_ = [
        ("x_ppem", ctypes.c_ushort),
        ("y_ppem", ctypes.c_ushort),
        ("x_scale", ctypes.c_long),
        ("y_scale", ctypes.c_long),
        ("ascender", ctypes.c_long),
        ("descender", ctypes.c_long),
        ("height", ctypes.c_long),
        ("max_advance", ctypes.c_long),
    ]


class FT_SizeRec(ctypes.Structure):
    _fields_ = [
        ("face", ctypes.c_void_p),
        ("generic_data", ctypes.c_void_p),
        ("generic_finalizer", ctypes.c_void_p),
        ("metrics", FT_Size_Metrics),
    ]


class FT_FaceRec(ctypes.Structure):
    _fields_ = [
        ("num_faces", ctypes.c_long),
        ("face_index", ctypes.c_long),
        ("face_flags", ctypes.c_long),
        ("style_flags", ctypes.c_long),
        ("num_glyphs", ctypes.c_long),
        ("family_name", ctypes.c_char_p),
        ("style_name", ctypes.c_char_p),
        ("num_fixed_sizes", ctypes.c_int),
        ("available_sizes", ctypes.c_void_p),
        ("num_charmaps", ctypes.c_int),
        ("charmaps", ctypes.c_void_p),
        ("generic_data", ctypes.c_void_p),
        ("generic_finalizer", ctypes.c_void_p),
        ("bbox", FT_BBox),
        ("units_per_EM", ctypes.c_ushort),
        ("ascender", ctypes.c_short),
        ("descender", ctypes.c_short),
        ("height", ctypes.c_short),
        ("max_advance_width", ctypes.c_short),
        ("max_advance_height", ctypes.c_short),
        ("underline_position", ctypes.c_short),
        ("underline_thickness", ctypes.c_short),
        ("glyph", ctypes.POINTER(FT_GlyphSlotRec)),
        ("size", ctypes.POINTER(FT_SizeRec)),
    ]


def find_font(user_font: str | None) -> str:
    if user_font:
        if not os.path.isfile(user_font):
            raise FileNotFoundError(f"Font not found: {user_font}")
        return user_font
    for path in DEFAULT_FONTS:
        if os.path.isfile(path):
            return path
    raise FileNotFoundError("No default monospace TTF font found; pass --font PATH")


def rasterize_glyphs_freetype(font_path: str, pixel_height: int = 64) -> tuple[list[list[float]], int, int]:
    lib_name = ctypes.util.find_library("freetype")
    if not lib_name:
        raise RuntimeError("libfreetype not found on this system")
    ft = ctypes.CDLL(lib_name)

    lib = ctypes.c_void_p()
    if ft.FT_Init_FreeType(ctypes.byref(lib)) != 0:
        raise RuntimeError("FT_Init_FreeType failed")

    face = ctypes.POINTER(FT_FaceRec)()
    try:
        if ft.FT_New_Face(lib, font_path.encode("utf-8"), 0, ctypes.byref(face)) != 0:
            raise RuntimeError(f"FT_New_Face failed for {font_path}")
        if ft.FT_Set_Pixel_Sizes(face, 0, pixel_height) != 0:
            raise RuntimeError("FT_Set_Pixel_Sizes failed")

        metrics = face.contents.size.contents.metrics
        ascender = metrics.ascender >> 6
        descender = -(metrics.descender >> 6)
        cell_h = max(pixel_height, ascender + descender)
        # Measure advance width from 'M'
        if ft.FT_Load_Char(face, ord("M"), FT_LOAD_RENDER) != 0:
            raise RuntimeError("FT_Load_Char('M') failed")
        cell_w = max(1, face.contents.glyph.contents.advance.x >> 6)

        bitmaps: list[list[float]] = []
        for code in range(0x20, 0x7F):
            buf = [0.0] * (cell_w * cell_h)
            if ft.FT_Load_Char(face, code, FT_LOAD_RENDER) == 0:
                slot = face.contents.glyph.contents
                bmp = slot.bitmap
                bx = slot.bitmap_left
                by = ascender - slot.bitmap_top
                for row in range(bmp.rows):
                    dy = by + row
                    if dy < 0 or dy >= cell_h:
                        continue
                    row_off = row * abs(bmp.pitch)
                    for col in range(bmp.width):
                        dx = bx + col
                        if dx < 0 or dx >= cell_w:
                            continue
                        val = bmp.buffer[row_off + col] / 255.0
                        if val > buf[dy * cell_w + dx]:
                            buf[dy * cell_w + dx] = val
            bitmaps.append(buf)
        return bitmaps, cell_w, cell_h
    finally:
        if face:
            ft.FT_Done_Face(face)
        if lib:
            ft.FT_Done_FreeType(lib)


def compute_descriptors(bitmaps: list[list[float]], cell_w: int, cell_h: int) -> list[dict]:
    """Compute 2x4 (8D) sub-cell coverage + orientation vectors for 95 ASCII glyphs."""
    raw_vecs: list[list[float]] = []
    # Sub-cell grid: 2 columns x 4 rows (8 regions)
    for buf in bitmaps:
        vec = []
        for sy in range(4):
            y0 = (sy * cell_h) / 4.0
            y1 = ((sy + 1) * cell_h) / 4.0
            iy0 = int(math.floor(y0))
            iy1 = min(cell_h, int(math.ceil(y1)))
            for sx in range(2):
                x0 = (sx * cell_w) / 2.0
                x1 = ((sx + 1) * cell_w) / 2.0
                ix0 = int(math.floor(x0))
                ix1 = min(cell_w, int(math.ceil(x1)))
                total = 0.0
                weight = 0.0
                for y in range(iy0, iy1):
                    wy = min(y + 1.0, y1) - max(float(y), y0)
                    for x in range(ix0, ix1):
                        wx = min(x + 1.0, x1) - max(float(x), x0)
                        w = wx * wy
                        total += buf[y * cell_w + x] * w
                        weight += w
                vec.append(total / weight if weight > 0.0 else 0.0)
        raw_vecs.append(vec)

    # Normalize by 98th percentile / global peak sub-cell ink density so dense
    # glyphs saturate near 1.0 while preserving relative stroke contrast.
    max_sub = max(max(v) for v in raw_vecs)
    if max_sub <= 1e-6:
        max_sub = 1.0

    # Also compute mean ink coverage for brightness-ramp ordering.
    max_mean = max(sum(v) / 8.0 for v in raw_vecs)
    if max_mean <= 1e-6:
        max_mean = 1.0

    entries = []
    for idx, (buf, raw) in enumerate(zip(bitmaps, raw_vecs)):
        code = 0x20 + idx
        w = [min(1.0, v / max_sub) for v in raw]
        sum_w = sum(w)
        sum_w2 = sum(v * v for v in w)
        denom = 8.0 * sum_w2 - sum_w * sum_w
        inv_var = (1.0 / denom) if denom > 1e-5 else 0.0
        density = (sum(raw) / 8.0) / max_mean

        # Dominant stroke orientation via structure tensor on the high-res bitmap
        cxx = cyy = cxy = 0.0
        for y in range(1, cell_h - 1):
            for x in range(1, cell_w - 1):
                gx = buf[y * cell_w + (x + 1)] - buf[y * cell_w + (x - 1)]
                gy = buf[(y + 1) * cell_w + x] - buf[(y - 1) * cell_w + x]
                cxx += gx * gx
                cyy += gy * gy
                cxy += gx * gy
        trace = cxx + cyy
        if trace > 1e-4:
            # Principal gradient direction -> tangent is perpendicular
            # Anisotropy measures how strongly directional (edge-like) the glyph is
            diff = cxx - cyy
            rad = math.hypot(diff, 2.0 * cxy)
            aniso = rad / trace
            angle = 0.5 * math.atan2(2.0 * cxy, diff)
            # Tangent vector (along the stroke)
            tx = -math.sin(angle)
            ty = math.cos(angle)
            # Normalize to upper half-plane for canonical orientation
            if ty < 0.0 or (ty == 0.0 and tx < 0.0):
                tx, ty = -tx, -ty
        else:
            aniso = 0.0
            tx = ty = 0.0

        entries.append({
            "code": code,
            "w": w,
            "sum_w": sum_w,
            "sum_w2": sum_w2,
            "inv_var": inv_var,
            "density": density,
            "tx": tx,
            "ty": ty,
            "aniso": aniso,
        })
    return entries


def emit_header(entries: list[dict], font_path: str, out_path: Path) -> None:
    # Build a 64-entry uniform-fill density LUT using clean, symmetric shading
    # glyphs ordered by actual measured font density (no asymmetric letters on
    # flat interior surfaces, reducing visual noise and boiling).
    symmetric_ramp = " .'`:-=+*#%@"
    fill_candidates = [e for e in entries if chr(e["code"]) in symmetric_ramp]
    fill_candidates.sort(key=lambda e: e["density"])
    # Exclude space from occupied uniform fill so solid faces stay filled
    solid_candidates = [e for e in fill_candidates if e["code"] != 0x20]

    ramp_chars = []
    for i in range(64):
        target = i / 63.0
        best = min(solid_candidates, key=lambda e: abs(e["density"] - target))
        ramp_chars.append(best["code"])

    lines = [
        "/* Auto-generated by tools/font_bake.py — do not edit by hand. */",
        f"/* Source font: {os.path.basename(font_path)} */",
        "#ifndef TTYWORLD_FONT_SHAPES_H",
        "#define TTYWORLD_FONT_SHAPES_H",
        "",
        "#define TTY_FONT_GLYPH_COUNT 95",
        "#define TTY_FONT_FIRST_CHAR 32",
        "",
        "typedef struct {",
        "    float w[8];      /* 2x4 sub-cell normalized ink coverage [0, 1]. */",
        "    float sum_w;     /* sum(w[0..7]) */",
        "    float sum_w2;    /* sum(w[0..7]^2) */",
        "    float inv_var;   /* 1 / (8*sum_w2 - sum_w^2), or 0 if constant */",
        "    float density;   /* normalized overall ink density [0, 1] */",
        "    float tx, ty;    /* dominant stroke tangent unit vector */",
        "    float aniso;     /* stroke anisotropy [0, 1] (high for / \\ | - _) */",
        "} TtyGlyphShape;",
        "",
        "static const TtyGlyphShape tty_font_shapes[TTY_FONT_GLYPH_COUNT] = {",
    ]
    for e in entries:
        ch = chr(e["code"])
        label = ch.replace("\\", "\\\\").replace("*/", "* /")
        w_str = ", ".join(f"{v:.4f}f" for v in e["w"])
        lines.append(
            f"    /* 0x{e['code']:02X} '{label}' */ {{"
            f"{{{w_str}}}, "
            f"{e['sum_w']:.4f}f, {e['sum_w2']:.4f}f, {e['inv_var']:.4f}f, "
            f"{e['density']:.4f}f, {e['tx']:.4f}f, {e['ty']:.4f}f, {e['aniso']:.4f}f}},"
        )
    lines.append("};")
    lines.append("")
    lines.append("static const char tty_font_density_ramp[64] = {")
    for row in range(0, 64, 16):
        chunk = ", ".join(f"{c}" for c in ramp_chars[row : row + 16])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("")

    # Typographic cleanliness multiplier for edge/silhouette matching:
    # 1.00 for pure geometric strokes & punctuation (/ \ | _ - ^ . , ' : [ ] ( ) etc.)
    # 1.55 for clean geometric corner letters (L, 7, J, T, V, Y)
    # 3.20 for noisy alphanumeric/descender glyphs (g, q, p, y, 2, 5, ?, F, Q, etc.)
    pure_geo = set(" /\\|_-=+*#%@:;.,'`^v<>[](){}~\"")
    corner_geo = set("L7JTVY")
    penalties = [
        1.0 if chr(e["code"]) in pure_geo
        else (1.55 if chr(e["code"]) in corner_geo else 3.20)
        for e in entries
    ]
    lines.append("static const float tty_font_edge_penalty[TTY_FONT_GLYPH_COUNT] = {")
    for row in range(0, len(penalties), 10):
        chunk = ", ".join(f"{p:.2f}f" for p in penalties[row : row + 10])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("")

    # 256-entry O(1) lookup table mapping every 8-bit 2x4 occupancy mask
    # (bit k = sub-cell k is occupied, k = sy*2 + sx) to a clean geometric ASCII
    # stroke + polarity flag (bit 7 of polar = 1 if inverted FG/BG fits better).
    edge_vocab = [e for e in entries if chr(e["code"]) in "/\\|_-=+*#%@:;.,'`^v<>[](){}~\""]
    lut_chars = [32] * 256
    lut_invert = [0] * 256
    for mask in range(1, 255):
        target = [1.0 if (mask & (1 << k)) else 0.0 for k in range(8)]
        t_sum = sum(target)
        best_err = 1e30
        best_code = ord(".")
        best_inv = 0
        for e in edge_vocab:
            w = e["w"]
            sw = e["sum_w"]
            sw2 = e["sum_w2"]
            if sw2 < 1e-5:
                continue
            # Normal polarity: ink on occupied bits (bg=0, fg=1 -> err = sum((w_k - t_k)^2))
            s_wt = sum(w[k] * target[k] for k in range(8))
            # Scale w to [0, 1] by its own peak so thin strokes (/ \ | _) compete fairly
            wmax = max(w)
            inv_wm = (1.0 / wmax) if wmax > 1e-5 else 1.0
            wn = [v * inv_wm for v in w]
            err_norm = sum((wn[k] - target[k]) ** 2 for k in range(8))
            # Inverted polarity: ink on empty bits (bg=1, fg=0 -> err = sum(((1 - wn_k) - t_k)^2))
            err_inv = sum(((1.0 - wn[k]) - target[k]) ** 2 for k in range(8))
            # Prefer normal polarity unless inverted is meaningfully cleaner (for 5..7/8 full cells)
            if t_sum >= 5 and err_inv + 0.15 < err_norm:
                err, inv = err_inv, 1
            else:
                err, inv = err_norm, 0
            if err < best_err:
                best_err = err
                best_code = e["code"]
                best_inv = inv
        lut_chars[mask] = best_code
        lut_invert[mask] = best_inv
    lut_chars[255] = ord("#")

    lines.append("static const char tty_edge_lut[256] = {")
    for row in range(0, 256, 16):
        chunk = ", ".join(f"{c}" for c in lut_chars[row : row + 16])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("")
    lines.append("static const unsigned char tty_edge_lut_inv[256] = {")
    for row in range(0, 256, 32):
        chunk = ", ".join(f"{c}" for c in lut_invert[row : row + 32])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("")
    lines.append("#endif")
    lines.append("")

    out_path.write_text("\n".join(lines), encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="Bake ASCII glyph shapes into font_shapes.h")
    parser.add_argument("--font", help="Path to monospace TTF/OTF font")
    parser.add_argument("--out", default="font_shapes.h", help="Output C header path")
    parser.add_argument("--size", type=int, default=64, help="Rasterization pixel height")
    args = parser.parse_args()

    font_path = find_font(args.font)
    bitmaps, cell_w, cell_h = rasterize_glyphs_freetype(font_path, args.size)
    entries = compute_descriptors(bitmaps, cell_w, cell_h)
    emit_header(entries, font_path, Path(args.out))
    print(f"Baked {len(entries)} glyphs from {font_path} ({cell_w}x{cell_h}px) -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
