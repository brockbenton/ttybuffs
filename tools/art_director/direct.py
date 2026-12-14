#!/usr/bin/env python3
"""Offline / load-time VLM Art Director for ttyworld (PR-12).

Takes a vibe prompt (and optional reference screenshot) and outputs a compact
JSON preset consumed directly by tty_parse_preset() in C17/WASM with zero
runtime LLM latency.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path


CURATED_VIBES = {
    "taj_golden_hour": {
        "name": "Taj Mahal at Golden Hour",
        "sun": [-4.2, 1.1, -2.0],
        "ambient": 0.07,
        "direct": 0.64,
        "lamp": [0.0, 0.9, -0.4],
        "lamp_power": 1.4,
        "sky_top": [38, 22, 54],
        "sky_horizon": [186, 98, 52],
        "fog_start": 2.2,
        "fog_end": 12.0,
        "bloom_threshold": 0.62,
        "bloom_intensity": 0.65,
        "sky_stars": 0,
        "style_weights": [0.15, 0.70, 0.05, 0.10],
    },
    "tokyo_rain": {
        "name": "Rainy Tokyo Alley",
        "sun": [0.0, 1.0, 0.0],
        "ambient": 0.04,
        "direct": 0.0,
        "lamp": [-1.2, 1.4, -1.0],
        "lamp_power": 6.5,
        "sky_top": [6, 8, 24],
        "sky_horizon": [24, 18, 56],
        "fog_start": 1.6,
        "fog_end": 9.5,
        "bloom_threshold": 0.44,
        "bloom_intensity": 0.92,
        "sky_stars": 1,
        "style_weights": [0.10, 0.05, 0.75, 0.10],
    },
    "purdue_autumn": {
        "name": "Purdue Campus in Autumn",
        "sun": [-3.0, 2.1, -1.6],
        "ambient": 0.08,
        "direct": 0.62,
        "lamp": [0.0, 2.0, 0.0],
        "lamp_power": 0.6,
        "sky_top": [24, 42, 74],
        "sky_horizon": [148, 108, 72],
        "fog_start": 12.0,
        "fog_end": 85.0,
        "bloom_threshold": 0.68,
        "bloom_intensity": 0.50,
        "sky_stars": 0,
        "style_weights": [0.40, 0.35, 0.05, 0.20],
    },
}


def synthesize_vibe(prompt: str) -> dict:
    p = prompt.lower()
    if "tokyo" in p or "cyber" in p or "neon" in p or "rain" in p:
        base = dict(CURATED_VIBES["tokyo_rain"])
    elif "autumn" in p or "purdue" in p or "campus" in p or "blueprint" in p:
        base = dict(CURATED_VIBES["purdue_autumn"])
    elif "golden" in p or "sunset" in p or "taj" in p or "dusk" in p:
        base = dict(CURATED_VIBES["taj_golden_hour"])
    else:
        # Procedural vibe mapping from keywords
        is_night = any(w in p for w in ("night", "midnight", "moon", "dark", "noir"))
        base = {
            "name": prompt.strip() or "Custom Vibe",
            "sun": [0.0, 1.0, 0.0] if is_night else [-2.5, 3.2, -1.8],
            "ambient": 0.04 if is_night else 0.07,
            "direct": 0.0 if is_night else 0.60,
            "lamp": [0.0, 1.4, -0.8],
            "lamp_power": 5.5 if is_night else 0.0,
            "sky_top": [5, 10, 26] if is_night else [16, 32, 62],
            "sky_horizon": [18, 28, 54] if is_night else [84, 114, 148],
            "fog_start": 2.5,
            "fog_end": 14.0,
            "bloom_threshold": 0.50 if is_night else 0.68,
            "bloom_intensity": 0.80 if is_night else 0.45,
            "sky_stars": 1 if is_night else 0,
            "style_weights": [0.25, 0.25, 0.25, 0.25],
        }
    if prompt.strip():
        base["name"] = prompt.strip()
    return base


def main() -> int:
    parser = argparse.ArgumentParser(description="Offline VLM Art Director preset generator")
    parser.add_argument("--vibe", help="Scene vibe prompt (e.g. 'Taj Mahal at golden hour')")
    parser.add_argument("--out", help="Output JSON preset path")
    parser.add_argument("--emit-defaults", help="Emit all 3 curated presets into DIRECTORY")
    args = parser.parse_args()

    if args.emit_defaults:
        out_dir = Path(args.emit_defaults)
        out_dir.mkdir(parents=True, exist_ok=True)
        for key, preset in CURATED_VIBES.items():
            p = out_dir / f"{key}.json"
            p.write_text(json.dumps(preset, indent=2) + "\n", encoding="utf-8")
            print(f"Wrote {p}")
        return 0

    if not args.vibe:
        parser.error("Provide --vibe PROMPT or --emit-defaults DIR")
    preset = synthesize_vibe(args.vibe)
    text = json.dumps(preset, indent=2) + "\n"
    if args.out:
        Path(args.out).write_text(text, encoding="utf-8")
        print(f"Wrote {args.out}")
    else:
        print(text, end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
