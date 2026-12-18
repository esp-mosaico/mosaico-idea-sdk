#!/usr/bin/env python3
"""Author the tiny native-size A8 shapes shared by status and guide.

These masks retain the reference UI's small-radius coverage. Native GSP
rounded primitives cover the corner pixels more strongly. Images use the
existing runtime tint path, without resizing or a new font pack.
"""

from __future__ import annotations

import argparse
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "components/mosaico_core/ui/images/coverage"


def rounded_one(width: int, height: int) -> bytes:
    pixels = bytearray([255] * (width * height))
    for y in (0, height - 1):
        for x in (0, width - 1):
            pixels[y * width + x] = 180
    return bytes(pixels)


def guide_dot() -> bytes:
    pixels = bytearray([255] * 40)
    for y in (0, 3):
        for x in (0, 9):
            pixels[y * 10 + x] = 80
        for x in (1, 8):
            pixels[y * 10 + x] = 224
    for y in (1, 2):
        for x in (0, 9):
            pixels[y * 10 + x] = 224
    return bytes(pixels)


def masks() -> dict[str, tuple[int, int, bytes]]:
    result = {"status_dash.svg": (5, 2, rounded_one(5, 2)),
              "guide_dot.svg": (10, 4, guide_dot())}
    result.update({f"battery_level_{width:02}.svg": (width, 10, rounded_one(width, 10))
                   for width in range(1, 17)})
    return result


def svg(width: int, height: int, alpha: bytes) -> bytes:
    # Pixel-aligned horizontal runs preserve the authored coverage. GSP's
    # runtime tint is available on SVG image resources, not on PNG images.
    cells = []
    for y in range(height):
        x = 0
        while x < width:
            coverage, end = alpha[y * width + x], x + 1
            while end < width and alpha[y * width + end] == coverage:
                end += 1
            cells.append(f'<rect x="{x}" y="{y}" width="{end-x}" height="1" '
                         f'fill="white" fill-opacity="{coverage / 255:.9f}"/>')
            x = end
    return (f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" '
            f'viewBox="0 0 {width} {height}">' + "".join(cells) + '</svg>\n').encode("ascii")


def generate(out: Path = OUT, verify: bool = False) -> list[str]:
    problems = []
    if not verify:
        out.mkdir(parents=True, exist_ok=True)
    for name, (width, height, alpha) in masks().items():
        path, expected = out / name, svg(width, height, alpha)
        if verify:
            if not path.is_file() or path.read_bytes() != expected:
                problems.append(name)
        else:
            path.write_bytes(expected)
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    problems = generate(verify=args.verify)
    if problems:
        parser.error("coverage masks differ: " + ", ".join(problems))
    print(f"PASS: {len(masks())} native A8 coverage masks")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
