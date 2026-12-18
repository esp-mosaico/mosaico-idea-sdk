#!/usr/bin/env python3
"""Convert a delivery animation into a deterministic frame strip.

Delivery packages ship animations as large GIFs or rendered PNG sequences
(for example 848x848 mascot GIFs or Lottie exports). Firmware must not decode
those at runtime: this tool crops, subsamples and requantizes the source once,
at build time, into a single binary "strip" the product maps from the
`product_assets` partition and hands to its UI frame by frame.

The output is deterministic for identical inputs, so the strip belongs in the
product repository like any other reviewed asset. The optional emitted header
is a compatibility forwarding header; the shared layout and frame helpers live
in the baseline's public `mosaico_animation_strip.h` API.

Formats:
  i8        8-bit indexed + 256-entry ARGB8888 palette (default; supports
            transparency, half the size of RGB565A8)
  rgb565    opaque 16-bit, drawn directly from Flash
  rgb565a8  16-bit color plane plus an appended A8 alpha plane

Example:
  python3 tools/convert_product_animation.py \
    --input delivery/assets/echo/front.gif \
    --size 160x160 --max-frames 12 \
    --output assets/echo_front.strip \
    --emit-header include/echo_strip.h

The tool prints the manifest asset entry to declare in product.json. A strip
drawn straight from Flash needs no working bytes; copy it to PSRAM only when
profiling shows mmap reads are the bottleneck, and then declare the copy size.
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from pathlib import Path

try:
    from PIL import Image, ImageSequence
except ImportError:  # pragma: no cover - environment guard, not logic
    print("ERROR Pillow is required: python3 -m pip install pillow",
          file=sys.stderr)
    sys.exit(2)


STRIP_MAGIC = 0x4D4E4156  # 'VANM' little-endian
STRIP_VERSION = 1
FORMATS = {"i8": 0, "rgb565": 1, "rgb565a8": 2}
HEADER_STRUCT = struct.Struct("<IHHHHHHII")
PALETTE_COLORS = 256
TRANSPARENT_INDEX = 255
ALPHA_OPAQUE_THRESHOLD = 128


class ConversionError(ValueError):
    """Raised for invalid inputs or specification conflicts."""


def parse_size(value: str) -> tuple[int, int]:
    try:
        width_text, height_text = value.lower().split("x", 1)
        width, height = int(width_text), int(height_text)
    except ValueError as exc:
        raise ConversionError(f"invalid --size '{value}', expected WxH") from exc
    if not (8 <= width <= 480 and 8 <= height <= 480):
        raise ConversionError("--size must stay within 8x8..480x480")
    return width, height


def load_frames(path: Path) -> list[tuple[Image.Image, int]]:
    """Return (RGBA frame, duration_ms) pairs from a GIF/APNG or PNG directory."""

    if path.is_dir():
        stills = sorted(p for p in path.iterdir()
                        if p.suffix.lower() in {".png", ".bmp"})
        if not stills:
            raise ConversionError(f"no .png frames inside directory {path}")
        return [(Image.open(p).convert("RGBA"), 0) for p in stills]
    if not path.is_file():
        raise ConversionError(f"input {path} does not exist")
    image = Image.open(path)
    frames: list[tuple[Image.Image, int]] = []
    for frame in ImageSequence.Iterator(image):
        duration = int(frame.info.get("duration", 0))
        frames.append((frame.convert("RGBA"), duration))
    if not frames:
        raise ConversionError(f"{path} contains no frames")
    return frames


def subsample(frames: list[tuple[Image.Image, int]],
              max_frames: int) -> list[tuple[Image.Image, int]]:
    if max_frames <= 0:
        raise ConversionError("--max-frames must be positive")
    if len(frames) <= max_frames:
        return frames
    # Even spacing that always keeps the first frame; the final frame joins
    # naturally when the stride lands on it, matching a looping animation.
    step = len(frames) / max_frames
    return [frames[int(index * step)] for index in range(max_frames)]


def fit_frame(frame: Image.Image, width: int, height: int,
              crop: tuple[int, int, int, int] | None) -> Image.Image:
    if crop is not None:
        x, y, w, h = crop
        if w <= 0 or h <= 0 or x < 0 or y < 0 or \
                x + w > frame.width or y + h > frame.height:
            raise ConversionError(
                f"--crop {crop} escapes the {frame.width}x{frame.height} source")
        frame = frame.crop((x, y, x + w, y + h))
    else:
        # Center-crop to the target aspect ratio before scaling.
        target_aspect = width / height
        source_aspect = frame.width / frame.height
        if source_aspect > target_aspect:
            new_width = round(frame.height * target_aspect)
            left = (frame.width - new_width) // 2
            frame = frame.crop((left, 0, left + new_width, frame.height))
        elif source_aspect < target_aspect:
            new_height = round(frame.width / target_aspect)
            top = (frame.height - new_height) // 2
            frame = frame.crop((0, top, frame.width, top + new_height))
    return frame.resize((width, height), Image.LANCZOS)


# 4x4 ordered-dither matrix, values 0..15 — the same one the scene renderers
# use (components/mosaico_pixel/include/mosaico_pixel.h).
BAYER4 = ((0, 8, 2, 10), (12, 4, 14, 6), (3, 11, 1, 9), (15, 7, 13, 5))


def rgb565_bytes(frame: Image.Image, dither: bool = False) -> bytes:
    """Pack to RGB565, rounding to the nearest representable level.

    This used to be a bare mask — `(r & 0xF8) << 8 | ...` — which truncates.
    Truncation is a one-sided error: every colour is pulled down by up to
    7/255, mean -3.5 on red and blue and -1.5 on green. Rounding halves the
    worst case and makes the error two-sided, so it does not accumulate into
    a visible darkening across a whole asset.

    The clamp is load-bearing: 255+4 is 259, and 259 & 0xF8 is 256, which
    shifts out of the 5-bit field and turns white into black.

    `dither` additionally spreads the residual with the ordered pattern.
    Leave it off for flat artwork — the Bayer threshold is fixed in frame
    space while an animated sprite moves through it, so dithering a moving
    edge makes it crawl at a 4 px period. Turn it on for source frames that
    contain real gradients, which otherwise band on the panel exactly the
    way a hand-drawn gradient does.
    """
    rgb = frame.convert("RGB")
    width = rgb.width
    pixels = rgb.tobytes()
    out = bytearray(len(pixels) // 3 * 2)
    for index in range(0, len(pixels), 3):
        r, g, b = pixels[index], pixels[index + 1], pixels[index + 2]
        if dither:
            pixel = index // 3
            t = BAYER4[(pixel // width) & 3][(pixel % width) & 3]
            # Non-negative and exactly one quantization step wide, because
            # the mask below truncates. See mosaico_pixel.h invariant 1.
            r += t >> 1
            g += t >> 2
            b += t >> 1
        else:
            r += 4
            g += 2
            b += 4
        if r > 255:
            r = 255
        if g > 255:
            g = 255
        if b > 255:
            b = 255
        value = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        struct.pack_into("<H", out, index // 3 * 2, value)
    return bytes(out)


def alpha_bytes(frame: Image.Image) -> bytes:
    return frame.getchannel("A").tobytes()


def quantize_strip(frames: list[Image.Image]) -> tuple[bytes, list[bytes]]:
    """Return a shared ARGB8888 palette plus per-frame index planes."""

    width, height = frames[0].size
    sheet = Image.new("RGBA", (width, height * len(frames)))
    for row, frame in enumerate(frames):
        sheet.paste(frame, (0, row * height))
    opaque = Image.new("RGB", sheet.size)
    opaque.paste(sheet.convert("RGB"))
    quantized = opaque.quantize(colors=PALETTE_COLORS - 1,
                                method=Image.MEDIANCUT, dither=Image.NONE)
    palette_rgb = quantized.getpalette()[: (PALETTE_COLORS - 1) * 3]
    # Sources with few colors yield a short palette; keep the strip layout
    # fixed at 256 BGRA entries regardless.
    palette_rgb += [0] * ((PALETTE_COLORS - 1) * 3 - len(palette_rgb))
    palette = bytearray()
    for index in range(PALETTE_COLORS - 1):
        r, g, b = palette_rgb[index * 3: index * 3 + 3]
        palette += bytes((b, g, r, 0xFF))  # Palette entries are BGRA in memory.
    palette += bytes((0, 0, 0, 0))  # TRANSPARENT_INDEX
    indices = quantized.tobytes()
    alpha = sheet.getchannel("A").tobytes()
    merged = bytearray(indices)
    for offset, alpha_value in enumerate(alpha):
        if alpha_value < ALPHA_OPAQUE_THRESHOLD:
            merged[offset] = TRANSPARENT_INDEX
    plane_size = width * height
    planes = [bytes(merged[row * plane_size:(row + 1) * plane_size])
              for row in range(len(frames))]
    return bytes(palette), planes


def convert(frames: list[tuple[Image.Image, int]], *, size: tuple[int, int],
            crop: tuple[int, int, int, int] | None, max_frames: int,
            frame_ms: int | None, fmt: str,
            dither: bool = False) -> bytes:
    width, height = size
    sampled = subsample(frames, max_frames)
    fitted = [fit_frame(frame, width, height, crop) for frame, _ in sampled]
    if frame_ms is None:
        total_source_ms = sum(duration for _, duration in frames)
        frame_ms = round(total_source_ms / len(sampled)) if total_source_ms else 100
    if not 10 <= frame_ms <= 10000:
        raise ConversionError(f"frame duration {frame_ms} ms escapes 10..10000")

    palette = b""
    planes: list[bytes]
    if fmt == "i8":
        palette, planes = quantize_strip(fitted)
    elif fmt == "rgb565":
        planes = [rgb565_bytes(frame, dither) for frame in fitted]
    else:
        planes = [rgb565_bytes(frame, dither) + alpha_bytes(frame)
                  for frame in fitted]

    # Each stored frame block is palette + pixels so every frame is a
    # self-contained image, usable straight from the mapped strip;
    # repeating the 1 KiB palette per I8 frame costs ~4% and removes any
    # runtime staging requirement.
    frame_bytes = len(planes[0])
    header = HEADER_STRUCT.pack(
        STRIP_MAGIC, STRIP_VERSION, FORMATS[fmt], width, height,
        len(planes), frame_ms, len(palette), frame_bytes)
    blocks = b"".join(palette + plane for plane in planes)
    return header + blocks


HEADER_TEMPLATE = """\
/** Generated by tools/convert_product_animation.py; regenerate rather than edit. */
#pragma once

#include "mosaico_animation_strip.h"
"""


def emit_header(path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(HEADER_TEMPLATE, encoding="utf-8")


def manifest_entry(asset_id: str, output: Path, root_hint: Path | None,
                   strip: bytes, fmt: str) -> dict:
    header = HEADER_STRUCT.unpack_from(strip)
    _, _, _, width, height, frame_count, _, palette_bytes, frame_bytes = header
    try:
        relative = output.resolve().relative_to(
            (root_hint or output.parent).resolve())
        path_text = str(relative)
    except ValueError:
        path_text = output.name
    entry = {
        "id": asset_id,
        "path": path_text if path_text.startswith("assets/")
        else f"assets/{output.name}",
        "type": "animation",
        "storage": "flash",
    }
    note = (f"{fmt} {width}x{height} x{frame_count} frames, "
            f"{palette_bytes} palette bytes, {frame_bytes} bytes/frame")
    return {"entry": entry, "note": note}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True,
                        help="GIF/APNG file or directory of ordered PNG frames")
    parser.add_argument("--output", type=Path, required=True,
                        help="Strip output path (conventionally under assets/)")
    parser.add_argument("--size", required=True,
                        help="Target frame size WxH, for example 160x160")
    parser.add_argument("--crop", help="Optional source crop x,y,w,h before scaling")
    parser.add_argument("--max-frames", type=int, default=12)
    parser.add_argument("--frame-ms", type=int,
                        help="Playback duration per frame; default derives "
                        "from source timing")
    parser.add_argument("--format", choices=sorted(FORMATS), default="i8")
    parser.add_argument(
        "--dither", action="store_true",
        help="ordered-dither the RGB565 packing. For source frames with real "
             "gradients, which otherwise band on the panel. Leave off for "
             "flat artwork: a fixed Bayer grid makes a moving sprite crawl.")
    parser.add_argument("--asset-id",
                        help="Manifest asset id used in the printed entry")
    parser.add_argument("--product-root", type=Path,
                        help="Product root for the printed manifest path")
    parser.add_argument("--emit-header", type=Path,
                        help="Write the strip layout helper header here")
    args = parser.parse_args(argv)

    try:
        size = parse_size(args.size)
        crop = None
        if args.crop:
            parts = args.crop.split(",")
            if len(parts) != 4:
                raise ConversionError("--crop expects x,y,w,h")
            crop = tuple(int(part) for part in parts)  # type: ignore[assignment]
        frames = load_frames(args.input)
        strip = convert(frames, size=size, crop=crop,
                        max_frames=args.max_frames, frame_ms=args.frame_ms,
                        fmt=args.format, dither=args.dither)
    except (ConversionError, OSError) as exc:
        print(f"ERROR {exc}", file=sys.stderr)
        return 1

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(strip)
    if args.emit_header is not None:
        emit_header(args.emit_header)

    asset_id = args.asset_id or args.output.stem.replace("-", "_")
    described = manifest_entry(asset_id, args.output, args.product_root,
                               strip, args.format)
    source = args.input
    source_bytes = (sum(p.stat().st_size for p in source.iterdir())
                    if source.is_dir() else source.stat().st_size)
    print(f"ANIMATION STRIP PASS: {args.output} "
          f"({source_bytes} -> {len(strip)} bytes)")
    print(f"  {described['note']}")
    print("  manifest entry (add under content.assets):")
    print(json.dumps(described["entry"], indent=2))
    print("  Flash-mapped strips need no working_bytes; declare a PSRAM copy "
          "only when profiling demands it.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
