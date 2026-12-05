#!/usr/bin/env python3
"""
mkbanner_art.py - Generate UEFI boot banner ASCII/color art C header and PNG preview.

Converts an input image into `banner_art.h` matching the format expected by
`arch/arm64/boot/src/console.c`:
  - `BANNER_ART_W`, `BANNER_ART_H`
  - `static const char banner_art_ch[BANNER_ART_H][BANNER_ART_W + 1]`
  - `static const uint8_t banner_art_attr[BANNER_ART_H][BANNER_ART_W]`
    where each byte is `EFI_TEXT_ATTRIBUTE(fg, bg) = (fg & 0x0F) | ((bg & 0x07) << 4)`.

Uses Pillow (`PIL.Image`, `ImageEnhance`, `ImageOps`, `ImageDraw`, `ImageFont`) and
`numpy` when available, with a pure-Python/math + `ffmpeg`/`cairo` fallback if Pillow
or numpy are not installed.
"""

from __future__ import annotations

import argparse
import math
import os
import subprocess
import sys
from typing import List, Optional, Sequence, Tuple

try:
    from PIL import Image, ImageDraw, ImageEnhance, ImageFont, ImageOps
    HAS_PIL = True
except ImportError:
    HAS_PIL = False

try:
    import numpy as np
    HAS_NUMPY = True
except ImportError:
    HAS_NUMPY = False

try:
    import cairo
    HAS_CAIRO = True
except ImportError:
    HAS_CAIRO = False


DEFAULT_OUT = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    "arch",
    "arm64",
    "boot",
    "src",
    "banner_art.h",
)
DEFAULT_CHARS = " .:-=+*#%@"

# Standard UEFI GraphicsConsoleDxe 16-color text palette (RGB).
# Indices 0..7 are valid for both foreground and background; 8..15 for foreground only.
UEFI_PALETTE: List[Tuple[int, int, int]] = [
    (0, 0, 0),        # 0: EFI_BLACK
    (0, 0, 170),      # 1: EFI_BLUE
    (0, 170, 0),      # 2: EFI_GREEN
    (0, 170, 170),    # 3: EFI_CYAN
    (170, 0, 0),      # 4: EFI_RED
    (170, 0, 170),    # 5: EFI_MAGENTA
    (170, 85, 0),     # 6: EFI_BROWN
    (170, 170, 170),  # 7: EFI_LIGHTGRAY
    (85, 85, 85),     # 8: EFI_DARKGRAY
    (85, 85, 255),    # 9: EFI_LIGHTBLUE
    (85, 255, 85),    # 10: EFI_LIGHTGREEN
    (85, 255, 255),   # 11: EFI_LIGHTCYAN
    (255, 85, 85),    # 12: EFI_LIGHTRED
    (255, 85, 255),   # 13: EFI_LIGHTMAGENTA
    (255, 255, 85),   # 14: EFI_YELLOW
    (255, 255, 255),  # 15: EFI_WHITE
]

# Grayscale subset indices (sorted dark -> light) used in manga mode.
GRAY_INDICES = (0, 8, 7, 15)

BG_COLOR_NAMES = {
    "black": 0,
    "blue": 1,
    "green": 2,
    "cyan": 3,
    "red": 4,
    "magenta": 5,
    "brown": 6,
    "lightgray": 7,
    "gray": 7,
    "white": 7,  # UEFI background is 3-bit (0..7); white maps to max bg (7=lightgray)
}

MONO_FONT_CANDIDATES = [
    "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    "/usr/share/fonts/noto/NotoSansMono-Regular.ttf",
    "/usr/share/fonts/TTF/LiberationMono-Regular.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
]


def parse_bg_fill(value: str) -> int:
    """Parse --bg-fill argument into a valid UEFI background color index (0..7)."""
    low = value.strip().lower()
    if low in BG_COLOR_NAMES:
        return BG_COLOR_NAMES[low]
    try:
        idx = int(low)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(
            f"Invalid --bg-fill '{value}': expected 0..7 or color name ({', '.join(BG_COLOR_NAMES)})"
        ) from exc
    if not 0 <= idx <= 7:
        raise argparse.ArgumentTypeError(f"--bg-fill index must be 0..7, got {idx}")
    return idx


def c_escape_string(s: str) -> str:
    """Escape a string for safe embedding inside a C string literal."""
    out = []
    for ch in s:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        elif ord(ch) < 32 or ord(ch) >= 127:
            out.append(f"\\x{ord(ch):02x}")
        else:
            out.append(ch)
    return "".join(out)


def compute_grid_size(
    img_w: int,
    img_h: int,
    req_w: int,
    req_h: int,
    aspect: float,
) -> Tuple[int, int]:
    """Compute target (cols, rows) accounting for terminal cell aspect ratio."""
    if req_w <= 0 and req_h <= 0:
        raise ValueError("Cannot set both --width 0 and --height 0")
    if aspect <= 0:
        raise ValueError("--aspect must be > 0")
    img_ratio = img_w / max(1, img_h)
    if req_w <= 0:
        cols = max(1, int(round(req_h * img_ratio / aspect)))
        return cols, req_h
    if req_h <= 0:
        rows = max(1, int(round(req_w * aspect / img_ratio)))
        return req_w, rows
    return req_w, req_h


def clamp_u8(val: float) -> int:
    """Clamp a float to integer 0..255."""
    if val <= 0.0:
        return 0
    if val >= 255.0:
        return 255
    return int(round(val))


def rgb_to_luma(r: float, g: float, b: float) -> float:
    """Rec.601 perceptual luminance."""
    return 0.299 * r + 0.587 * g + 0.114 * b


# ---------------------------------------------------------------------------
# Image loading & resizing (PIL primary, ffmpeg fallback)
# ---------------------------------------------------------------------------

def _probe_image_size_ffmpeg(path: str) -> Tuple[int, int]:
    """Probe image dimensions via ffprobe."""
    cmd = [
        "ffprobe",
        "-v", "error",
        "-select_streams", "v:0",
        "-show_entries", "stream=width,height",
        "-of", "csv=s=x:p=0",
        path,
    ]
    res = subprocess.run(cmd, capture_output=True, text=True, check=True)
    w_s, h_s = res.stdout.strip().splitlines()[0].split("x")
    return int(w_s), int(h_s)


def _decode_and_resize_ffmpeg(
    path: str,
    target_w: int,
    target_h: int,
    fit: str,
    aspect: float,
    bg_rgb: Tuple[int, int, int],
) -> List[List[Tuple[int, int, int]]]:
    """Decode and fit-resize image to (target_w, target_h) RGB grid using ffmpeg."""
    src_w, src_h = _probe_image_size_ffmpeg(path)
    vis_target_ratio = (target_w * aspect) / max(1, target_h)
    src_ratio = src_w / max(1, src_h)

    if fit == "stretch":
        vf = f"scale={target_w}:{target_h}:flags=lanczos"
    elif fit == "contain":
        if src_ratio > vis_target_ratio:
            scaled_w = target_w
            scaled_h = max(1, int(round((target_w * aspect) / src_ratio)))
        else:
            scaled_h = target_h
            scaled_w = max(1, int(round((target_h * src_ratio) / aspect)))
        scaled_w = min(scaled_w, target_w)
        scaled_h = min(scaled_h, target_h)
        pad_x = (target_w - scaled_w) // 2
        pad_y = (target_h - scaled_h) // 2
        bg_hex = f"0x{bg_rgb[0]:02x}{bg_rgb[1]:02x}{bg_rgb[2]:02x}"
        vf = (
            f"scale={scaled_w}:{scaled_h}:flags=lanczos,"
            f"pad={target_w}:{target_h}:{pad_x}:{pad_y}:{bg_hex}"
        )
    elif fit == "cover":
        if src_ratio > vis_target_ratio:
            crop_h = src_h
            crop_w = max(1, int(round(src_h * vis_target_ratio)))
        else:
            crop_w = src_w
            crop_h = max(1, int(round(src_w / vis_target_ratio)))
        crop_w = min(crop_w, src_w)
        crop_h = min(crop_h, src_h)
        crop_x = (src_w - crop_w) // 2
        crop_y = (src_h - crop_h) // 2
        vf = f"crop={crop_w}:{crop_h}:{crop_x}:{crop_y},scale={target_w}:{target_h}:flags=lanczos"
    else:
        raise ValueError(f"Unknown --fit mode: {fit}")

    cmd = [
        "ffmpeg",
        "-v", "error",
        "-i", path,
        "-vf", vf,
        "-f", "rawvideo",
        "-pix_fmt", "rgb24",
        "-",
    ]
    raw = subprocess.run(cmd, capture_output=True, check=True).stdout
    expected = target_w * target_h * 3
    if len(raw) < expected:
        raise RuntimeError(f"ffmpeg returned {len(raw)} bytes, expected {expected}")

    grid: List[List[Tuple[int, int, int]]] = []
    idx = 0
    for _ in range(target_h):
        row: List[Tuple[int, int, int]] = []
        for _ in range(target_w):
            row.append((raw[idx], raw[idx + 1], raw[idx + 2]))
            idx += 3
        grid.append(row)
    return grid


def load_and_fit_image(
    path: str,
    req_w: int,
    req_h: int,
    aspect: float,
    fit: str,
    bg_fill: int,
) -> Tuple[List[List[Tuple[int, int, int]]], int, int]:
    """Load image, resolve grid dimensions, and fit/resize into RGB grid."""
    bg_rgb = UEFI_PALETTE[bg_fill]

    if not HAS_PIL:
        src_w, src_h = _probe_image_size_ffmpeg(path)
        cols, rows = compute_grid_size(src_w, src_h, req_w, req_h, aspect)
        grid = _decode_and_resize_ffmpeg(path, cols, rows, fit, aspect, bg_rgb)
        return grid, cols, rows

    with Image.open(path) as im:
        im = ImageOps.exif_transpose(im).convert("RGB")
        src_w, src_h = im.size
        cols, rows = compute_grid_size(src_w, src_h, req_w, req_h, aspect)

        vis_target_ratio = (cols * aspect) / max(1, rows)
        src_ratio = src_w / max(1, src_h)
        resample = Image.Resampling.LANCZOS if hasattr(Image, "Resampling") else Image.LANCZOS

        if fit == "stretch":
            fitted = im.resize((cols, rows), resample=resample)
        elif fit == "contain":
            if src_ratio > vis_target_ratio:
                scaled_w = cols
                scaled_h = max(1, int(round((cols * aspect) / src_ratio)))
            else:
                scaled_h = rows
                scaled_w = max(1, int(round((rows * src_ratio) / aspect)))
            scaled_w = min(scaled_w, cols)
            scaled_h = min(scaled_h, rows)
            resized = im.resize((scaled_w, scaled_h), resample=resample)
            fitted = Image.new("RGB", (cols, rows), bg_rgb)
            fitted.paste(resized, ((cols - scaled_w) // 2, (rows - scaled_h) // 2))
        elif fit == "cover":
            if src_ratio > vis_target_ratio:
                crop_h = src_h
                crop_w = max(1, int(round(src_h * vis_target_ratio)))
            else:
                crop_w = src_w
                crop_h = max(1, int(round(src_w / vis_target_ratio)))
            crop_w = min(crop_w, src_w)
            crop_h = min(crop_h, src_h)
            left = (src_w - crop_w) // 2
            top = (src_h - crop_h) // 2
            cropped = im.crop((left, top, left + crop_w, top + crop_h))
            fitted = cropped.resize((cols, rows), resample=resample)
        else:
            raise ValueError(f"Unknown --fit mode: {fit}")

        px = fitted.load()
        grid = [[px[x, y] for x in range(cols)] for y in range(rows)]
        return grid, cols, rows


# ---------------------------------------------------------------------------
# Tone & image adjustments
# ---------------------------------------------------------------------------

def apply_adjustments(
    grid: List[List[Tuple[int, int, int]]],
    invert: bool,
    stretch: bool,
    lo_pct: float,
    hi_pct: float,
    brightness: float,
    contrast: float,
    gamma: float,
    sharpness: float,
) -> List[List[Tuple[int, int, int]]]:
    """Apply sharpness, invert, percentile autocontrast, brightness, contrast, gamma."""
    rows = len(grid)
    cols = len(grid[0]) if rows else 0

    if HAS_PIL and sharpness != 1.0:
        im = Image.new("RGB", (cols, rows))
        im.putdata([px for row in grid for px in row])
        im = ImageEnhance.Sharpness(im).enhance(sharpness)
        px = im.load()
        grid = [[px[x, y] for x in range(cols)] for y in range(rows)]
    elif sharpness != 1.0 and rows > 2 and cols > 2:
        # Simple 3x3 unsharp mask fallback when PIL is absent.
        amount = sharpness - 1.0
        sharpened: List[List[Tuple[int, int, int]]] = []
        for y in range(rows):
            row_out: List[Tuple[int, int, int]] = []
            for x in range(cols):
                r, g, b = grid[y][x]
                if 0 < x < cols - 1 and 0 < y < rows - 1:
                    nbrs = (grid[y - 1][x], grid[y + 1][x], grid[y][x - 1], grid[y][x + 1])
                    ar = sum(n[0] for n in nbrs) * 0.25
                    ag = sum(n[1] for n in nbrs) * 0.25
                    ab = sum(n[2] for n in nbrs) * 0.25
                    r = clamp_u8(r + amount * (r - ar))
                    g = clamp_u8(g + amount * (g - ag))
                    b = clamp_u8(b + amount * (b - ab))
                row_out.append((r, g, b))
            sharpened.append(row_out)
        grid = sharpened

    if invert:
        grid = [[(255 - r, 255 - g, 255 - b) for (r, g, b) in row] for row in grid]

    if stretch and rows > 0 and cols > 0:
        lumas = sorted(rgb_to_luma(r, g, b) for row in grid for (r, g, b) in row)
        n = len(lumas)
        lo_idx = min(n - 1, max(0, int(round((lo_pct / 100.0) * (n - 1)))))
        hi_idx = min(n - 1, max(0, int(round((hi_pct / 100.0) * (n - 1)))))
        lo_val = lumas[lo_idx]
        hi_val = lumas[hi_idx]
        if hi_val > lo_val + 1e-6:
            scale = 255.0 / (hi_val - lo_val)
            grid = [
                [
                    (
                        clamp_u8((r - lo_val) * scale),
                        clamp_u8((g - lo_val) * scale),
                        clamp_u8((b - lo_val) * scale),
                    )
                    for (r, g, b) in row
                ]
                for row in grid
            ]

    if brightness != 1.0:
        grid = [
            [(clamp_u8(r * brightness), clamp_u8(g * brightness), clamp_u8(b * brightness)) for (r, g, b) in row]
            for row in grid
        ]

    if contrast != 1.0:
        # Match PIL ImageEnhance.Contrast midpoint around mean luminance.
        mean_luma = sum(rgb_to_luma(r, g, b) for row in grid for (r, g, b) in row) / max(1, rows * cols)
        grid = [
            [
                (
                    clamp_u8(mean_luma + (r - mean_luma) * contrast),
                    clamp_u8(mean_luma + (g - mean_luma) * contrast),
                    clamp_u8(mean_luma + (b - mean_luma) * contrast),
                )
                for (r, g, b) in row
            ]
            for row in grid
        ]

    if gamma != 1.0 and gamma > 0.0:
        inv_gamma = 1.0 / gamma
        lut = [clamp_u8(((i / 255.0) ** inv_gamma) * 255.0) for i in range(256)]
        grid = [[(lut[r], lut[g], lut[b]) for (r, g, b) in row] for row in grid]

    return grid


# ---------------------------------------------------------------------------
# Mapping to UEFI character + attribute cells
# ---------------------------------------------------------------------------

def _nearest_palette_idx(r: float, g: float, b: float, candidates: Sequence[int]) -> int:
    best_idx = candidates[0]
    best_dist = float("inf")
    for idx in candidates:
        pr, pg, pb = UEFI_PALETTE[idx]
        dr = r - pr
        dg = g - pg
        db = b - pb
        dist = dr * dr + dg * dg + db * db
        if dist < best_dist:
            best_dist = dist
            best_idx = idx
    return best_idx


def map_manga(
    grid: List[List[Tuple[int, int, int]]],
    chars: str,
    threshold: Optional[int],
    dither: bool,
) -> Tuple[List[str], List[List[int]]]:
    """Map RGB grid to grayscale ASCII + UEFI gray palette (0, 8, 7, 15) on black bg."""
    rows = len(grid)
    cols = len(grid[0]) if rows else 0
    luma_buf = [[rgb_to_luma(r, g, b) for (r, g, b) in row] for row in grid]
    gray_lumas = [rgb_to_luma(*UEFI_PALETTE[i]) for i in GRAY_INDICES]

    char_rows: List[str] = []
    attr_rows: List[List[int]] = []
    n_chars = len(chars)

    for y in range(rows):
        ch_row: List[str] = []
        at_row: List[int] = []
        for x in range(cols):
            val = max(0.0, min(255.0, luma_buf[y][x]))
            if threshold is not None and val <= threshold:
                ch_row.append(" ")
                at_row.append(0)
                continue

            c_idx = min(n_chars - 1, max(0, int(round((val / 255.0) * (n_chars - 1)))))
            ch_row.append(chars[c_idx])

            # Pick nearest UEFI gray level (0, 8, 7, 15)
            best_g = 0
            best_err = float("inf")
            for gi, gl in zip(GRAY_INDICES, gray_lumas):
                err = abs(val - gl)
                if err < best_err:
                    best_err = err
                    best_g = gi
            at_row.append(best_g)  # bg = 0

            if dither:
                quant_val = rgb_to_luma(*UEFI_PALETTE[best_g])
                err = val - quant_val
                if x + 1 < cols:
                    luma_buf[y][x + 1] += err * (7.0 / 16.0)
                if y + 1 < rows:
                    if x > 0:
                        luma_buf[y + 1][x - 1] += err * (3.0 / 16.0)
                    luma_buf[y + 1][x] += err * (5.0 / 16.0)
                    if x + 1 < cols:
                        luma_buf[y + 1][x + 1] += err * (1.0 / 16.0)

        char_rows.append("".join(ch_row))
        attr_rows.append(at_row)

    return char_rows, attr_rows


def _map_color_numpy(
    grid: List[List[Tuple[int, int, int]]],
    chars: str,
    threshold: Optional[int],
    dither: bool,
    fg_only: bool,
) -> Tuple[List[str], List[List[int]]]:
    """Vectorized numpy implementation for UEFI 16-fg x 8-bg color mode."""
    rows = len(grid)
    cols = len(grid[0]) if rows else 0
    arr = np.array(grid, dtype=np.float32)
    pal = np.array(UEFI_PALETTE, dtype=np.float32)  # (16, 3)

    if fg_only or dither:
        return _map_color_python(grid, chars, threshold, dither, fg_only)

    # Sample up to 8 representative coverage levels across the character ramp.
    n_chars = len(chars)
    steps = min(8, n_chars)
    alphas = np.linspace(0.0, 1.0, steps, dtype=np.float32)  # (S,)
    char_indices = [min(n_chars - 1, int(round(a * (n_chars - 1)))) for a in alphas]

    # Precompute blended RGB table for all (bg 0..7, fg 0..15, step S): shape (8*16*S, 3)
    bg_pal = pal[:8, None, None, :]          # (8, 1, 1, 3)
    fg_pal = pal[None, :16, None, :]         # (1, 16, 1, 3)
    a_view = alphas[None, None, :, None]     # (1, 1, S, 1)
    combos = (1.0 - a_view) * bg_pal + a_view * fg_pal  # (8, 16, S, 3)
    combos_flat = combos.reshape(-1, 3)

    pixels = arr.reshape(-1, 3)
    # Process in chunks to keep memory usage tiny
    best_flat = np.empty(pixels.shape[0], dtype=np.int32)
    chunk = 4096
    for start in range(0, pixels.shape[0], chunk):
        p = pixels[start:start + chunk, None, :]  # (C, 1, 3)
        diff = p - combos_flat[None, :, :]
        dist = np.sum(diff * diff, axis=2)
        best_flat[start:start + chunk] = np.argmin(dist, axis=1)

    best_flat = best_flat.reshape(rows, cols)
    char_rows: List[str] = []
    attr_rows: List[List[int]] = []

    for y in range(rows):
        ch_row: List[str] = []
        at_row: List[int] = []
        for x in range(cols):
            r, g, b = grid[y][x]
            if threshold is not None and rgb_to_luma(r, g, b) <= threshold:
                ch_row.append(" ")
                at_row.append(0)
                continue
            idx = int(best_flat[y, x])
            bg = idx // (16 * steps)
            rem = idx % (16 * steps)
            fg = rem // steps
            s_idx = rem % steps
            ch_row.append(chars[char_indices[s_idx]])
            at_row.append((fg & 0x0F) | ((bg & 0x07) << 4))
        char_rows.append("".join(ch_row))
        attr_rows.append(at_row)

    return char_rows, attr_rows


def _map_color_python(
    grid: List[List[Tuple[int, int, int]]],
    chars: str,
    threshold: Optional[int],
    dither: bool,
    fg_only: bool,
) -> Tuple[List[str], List[List[int]]]:
    """Pure-Python UEFI color mapper (supports --fg-only and --dither)."""
    rows = len(grid)
    cols = len(grid[0]) if rows else 0
    buf: List[List[List[float]]] = [[[float(r), float(g), float(b)] for (r, g, b) in row] for row in grid]
    n_chars = len(chars)
    all_fg = tuple(range(16))
    all_bg = (0,) if fg_only else tuple(range(8))

    char_rows: List[str] = []
    attr_rows: List[List[int]] = []

    # Representative coverage levels for bg+fg blending
    alphas = (0.0, 0.25, 0.5, 0.75, 1.0) if not fg_only else (1.0,)

    for y in range(rows):
        ch_row: List[str] = []
        at_row: List[int] = []
        for x in range(cols):
            r, g, b = buf[y][x]
            luma = max(0.0, min(255.0, rgb_to_luma(r, g, b)))
            if threshold is not None and luma <= threshold:
                ch_row.append(" ")
                at_row.append(0)
                continue

            if fg_only:
                fg = _nearest_palette_idx(r, g, b, all_fg)
                bg = 0
                c_idx = min(n_chars - 1, max(0, int(round((luma / 255.0) * (n_chars - 1)))))
                ch = chars[c_idx]
                qr, qg, qb = UEFI_PALETTE[fg]
            else:
                # Pick top-2 nearest bg and top-3 nearest fg to keep pure-Python fast
                bg_sorted = sorted(
                    all_bg,
                    key=lambda i: (r - UEFI_PALETTE[i][0]) ** 2 + (g - UEFI_PALETTE[i][1]) ** 2 + (b - UEFI_PALETTE[i][2]) ** 2,
                )[:2]
                fg_sorted = sorted(
                    all_fg,
                    key=lambda i: (r - UEFI_PALETTE[i][0]) ** 2 + (g - UEFI_PALETTE[i][1]) ** 2 + (b - UEFI_PALETTE[i][2]) ** 2,
                )[:3]
                best_dist = float("inf")
                bg, fg, ch_alpha = 0, 15, 1.0
                qr, qg, qb = 0.0, 0.0, 0.0
                for b_i in bg_sorted:
                    br, bg_c, bb = UEFI_PALETTE[b_i]
                    for f_i in fg_sorted:
                        fr, fg_c, fb = UEFI_PALETTE[f_i]
                        for a in alphas:
                            cr = (1.0 - a) * br + a * fr
                            cg = (1.0 - a) * bg_c + a * fg_c
                            cb = (1.0 - a) * bb + a * fb
                            dist = (r - cr) ** 2 + (g - cg) ** 2 + (b - cb) ** 2
                            if dist < best_dist:
                                best_dist = dist
                                bg, fg, ch_alpha = b_i, f_i, a
                                qr, qg, qb = cr, cg, cb
                c_idx = min(n_chars - 1, max(0, int(round(ch_alpha * (n_chars - 1)))))
                ch = chars[c_idx]

            ch_row.append(ch)
            at_row.append((fg & 0x0F) | ((bg & 0x07) << 4))

            if dither:
                er, eg, eb = r - qr, g - qg, b - qb
                for dx, dy, w in ((1, 0, 7 / 16), (-1, 1, 3 / 16), (0, 1, 5 / 16), (1, 1, 1 / 16)):
                    nx, ny = x + dx, y + dy
                    if 0 <= nx < cols and 0 <= ny < rows:
                        buf[ny][nx][0] += er * w
                        buf[ny][nx][1] += eg * w
                        buf[ny][nx][2] += eb * w

        char_rows.append("".join(ch_row))
        attr_rows.append(at_row)

    return char_rows, attr_rows


def map_color(
    grid: List[List[Tuple[int, int, int]]],
    chars: str,
    threshold: Optional[int],
    dither: bool,
    fg_only: bool,
) -> Tuple[List[str], List[List[int]]]:
    """Map RGB grid to UEFI 16-fg x 8-bg color ASCII cells."""
    if HAS_NUMPY and not dither and not fg_only:
        return _map_color_numpy(grid, chars, threshold, dither, fg_only)
    return _map_color_python(grid, chars, threshold, dither, fg_only)


# ---------------------------------------------------------------------------
# Output formatting (C header + PNG preview)
# ---------------------------------------------------------------------------

def format_header(
    input_path: str,
    cols: int,
    rows: int,
    mode: str,
    char_rows: List[str],
    attr_rows: List[List[int]],
) -> str:
    """Format `banner_art.h` matching `arch/arm64/boot/src/console.c`."""
    lines: List[str] = [
        f"/* Generated from {os.path.basename(input_path)} ({cols}x{rows}, mode={mode}). */",
        f"#define BANNER_ART_W {cols}",
        f"#define BANNER_ART_H {rows}",
        "",
        "static const char banner_art_ch[BANNER_ART_H][BANNER_ART_W + 1] = {",
    ]
    for row in char_rows:
        lines.append(f'\t"{c_escape_string(row)}",')
    lines.append("};")
    lines.append("")
    lines.append("static const uint8_t banner_art_attr[BANNER_ART_H][BANNER_ART_W] = {")
    for row in attr_rows:
        lines.append("\t{" + ",".join(str(v) for v in row) + "},")
    lines.append("};")
    lines.append("")
    return "\n".join(lines)


def _load_pil_mono_font(font_size: int):
    for candidate in MONO_FONT_CANDIDATES:
        if os.path.exists(candidate):
            try:
                return ImageFont.truetype(candidate, font_size)
            except OSError:
                continue
    try:
        return ImageFont.load_default(size=font_size)
    except TypeError:
        return ImageFont.load_default()


def render_preview(
    out_png: str,
    cols: int,
    rows: int,
    aspect: float,
    char_rows: List[str],
    attr_rows: List[List[int]],
    font_size: int,
) -> None:
    """Render a PNG preview simulating UEFI GraphicsConsoleDxe 16-fg x 8-bg cells."""
    cell_h = max(4, font_size)
    cell_w = max(2, int(round(cell_h * aspect)))
    img_w = cols * cell_w
    img_h = rows * cell_h

    if HAS_PIL:
        font = _load_pil_mono_font(font_size)
        im = Image.new("RGB", (img_w, img_h), UEFI_PALETTE[0])
        draw = ImageDraw.Draw(im)
        for y in range(rows):
            py = y * cell_h
            row_ch = char_rows[y]
            row_at = attr_rows[y]
            for x in range(cols):
                px = x * cell_w
                attr = row_at[x]
                fg = attr & 0x0F
                bg = (attr >> 4) & 0x07
                if bg != 0:
                    draw.rectangle([px, py, px + cell_w - 1, py + cell_h - 1], fill=UEFI_PALETTE[bg])
                ch = row_ch[x]
                if ch != " ":
                    draw.text((px, py), ch, fill=UEFI_PALETTE[fg], font=font)
        im.save(out_png)
        return

    if HAS_CAIRO:
        surface = cairo.ImageSurface(cairo.FORMAT_RGB24, img_w, img_h)
        ctx = cairo.Context(surface)
        ctx.set_source_rgb(0.0, 0.0, 0.0)
        ctx.paint()
        ctx.select_font_face("monospace", cairo.FONT_SLANT_NORMAL, cairo.FONT_WEIGHT_NORMAL)
        ctx.set_font_size(float(font_size))
        for y in range(rows):
            py = y * cell_h
            row_ch = char_rows[y]
            row_at = attr_rows[y]
            for x in range(cols):
                px = x * cell_w
                attr = row_at[x]
                fg = attr & 0x0F
                bg = (attr >> 4) & 0x07
                if bg != 0:
                    br, bg_c, bb = UEFI_PALETTE[bg]
                    ctx.set_source_rgb(br / 255.0, bg_c / 255.0, bb / 255.0)
                    ctx.rectangle(px, py, cell_w, cell_h)
                    ctx.fill()
                ch = row_ch[x]
                if ch != " ":
                    fr, fg_c, fb = UEFI_PALETTE[fg]
                    ctx.set_source_rgb(fr / 255.0, fg_c / 255.0, fb / 255.0)
                    ctx.move_to(px, py + cell_h * 0.82)
                    ctx.show_text(ch)
        surface.write_to_png(out_png)
        return

    raise RuntimeError("Preview rendering requires Pillow (PIL) or pycairo (cairo).")


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        description="Convert an image into UEFI GraphicsConsoleDxe ASCII/color art (banner_art.h).",
        formatter_class=argparse.ArgumentDefaultsHelpFormatter,
    )
    p.add_argument("input", help="Input image path.")
    p.add_argument(
        "--out",
        default=None,
        help="Output C header path, or '-' for stdout (default: banner_art.h unless --preview is given alone).",
    )
    p.add_argument(
        "--preview",
        default=None,
        help="Optional output PNG path rendering the UEFI 16-fg x 8-bg cell grid.",
    )
    p.add_argument(
        "--width",
        type=int,
        default=172,
        help="Grid width in columns (0 to auto-compute from --height and --aspect).",
    )
    p.add_argument(
        "--height",
        type=int,
        default=135,
        help="Grid height in rows (0 to auto-compute from --width and --aspect).",
    )
    p.add_argument(
        "--aspect",
        type=float,
        default=0.5,
        help="Terminal cell width/height ratio (UEFI 8x16=0.5, 8x19~0.42).",
    )
    p.add_argument(
        "--fit",
        choices=("stretch", "contain", "cover"),
        default="contain",
        help=(
            "Resize strategy: 'stretch' fills grid ignoring aspect ratio; "
            "'contain' preserves aspect ratio and pads with --bg-fill; "
            "'cover' preserves aspect ratio and center-crops."
        ),
    )
    p.add_argument(
        "--bg-fill",
        type=parse_bg_fill,
        default=0,
        help="Background color (0..7 or black/blue/green/cyan/red/magenta/brown/lightgray/white) for 'contain' padding.",
    )
    p.add_argument(
        "--mode",
        choices=("manga", "color"),
        default="manga",
        help="'manga' maps luminance to grayscale + ASCII; 'color' maps full 16-fg x 8-bg UEFI palette.",
    )
    p.add_argument(
        "--invert",
        action="store_true",
        help="Invert image brightness before mapping (useful for dark-mode OLED vs manga).",
    )
    p.add_argument(
        "--autocontrast",
        action="store_true",
        help="Enable percentile contrast stretch (enabled by default unless --no-stretch is set).",
    )
    p.add_argument(
        "--no-stretch",
        action="store_true",
        help="Disable percentile contrast stretch.",
    )
    p.add_argument("--lo-pct", type=float, default=2.0, help="Low percentile for contrast stretch.")
    p.add_argument("--hi-pct", type=float, default=98.0, help="High percentile for contrast stretch.")
    p.add_argument("--brightness", type=float, default=1.0, help="Brightness multiplier.")
    p.add_argument("--contrast", type=float, default=1.0, help="Contrast multiplier.")
    p.add_argument("--gamma", type=float, default=1.0, help="Gamma correction (>1 brightens midtones).")
    p.add_argument("--sharpness", type=float, default=1.0, help="Sharpness multiplier.")
    p.add_argument(
        "--threshold",
        type=int,
        default=None,
        help="Optional 0..255 luma cutoff to clamp near-black cells to space ' ' on black bg (OLED).",
    )
    p.add_argument(
        "--chars",
        default=DEFAULT_CHARS,
        help="ASCII character ramp ordered from dark to light.",
    )
    p.add_argument(
        "--dither",
        action="store_true",
        help="Enable Floyd-Steinberg dithering.",
    )
    p.add_argument(
        "--fg-only",
        action="store_true",
        help="Force bg=0 (black) in color mode for pure OLED black background.",
    )
    p.add_argument(
        "--font-size",
        type=int,
        default=12,
        help="Cell font height in pixels for --preview PNG rendering.",
    )
    return p


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    if not args.chars:
        parser.error("--chars must not be empty")
    if args.threshold is not None and not (0 <= args.threshold <= 255):
        parser.error("--threshold must be in 0..255")

    stretch = True if args.autocontrast else (not args.no_stretch)

    grid, cols, rows = load_and_fit_image(
        args.input,
        args.width,
        args.height,
        args.aspect,
        args.fit,
        args.bg_fill,
    )
    grid = apply_adjustments(
        grid,
        invert=args.invert,
        stretch=stretch,
        lo_pct=args.lo_pct,
        hi_pct=args.hi_pct,
        brightness=args.brightness,
        contrast=args.contrast,
        gamma=args.gamma,
        sharpness=args.sharpness,
    )

    if args.mode == "manga":
        char_rows, attr_rows = map_manga(grid, args.chars, args.threshold, args.dither)
    else:
        char_rows, attr_rows = map_color(grid, args.chars, args.threshold, args.dither, args.fg_only)

    out_path = args.out if args.out is not None else (None if args.preview else DEFAULT_OUT)
    if out_path == "-":
        header_text = format_header(args.input, cols, rows, args.mode, char_rows, attr_rows)
        sys.stdout.write(header_text)
    elif out_path is not None:
        header_text = format_header(args.input, cols, rows, args.mode, char_rows, attr_rows)
        os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
        with open(out_path, "w", encoding="utf-8") as f:
            f.write(header_text)
        print(f"Wrote {out_path} ({cols}x{rows}, mode={args.mode})")

    if args.preview:
        os.makedirs(os.path.dirname(os.path.abspath(args.preview)), exist_ok=True)
        render_preview(args.preview, cols, rows, args.aspect, char_rows, attr_rows, args.font_size)
        print(f"Wrote preview {args.preview}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
