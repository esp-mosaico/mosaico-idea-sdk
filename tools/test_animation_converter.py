#!/usr/bin/env python3
"""Tests for the deterministic delivery-animation strip converter."""

from __future__ import annotations

import json
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

try:
    from PIL import Image
except ImportError:  # pragma: no cover - mirrors the tool's own guard
    Image = None

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import convert_product_animation as converter  # noqa: E402
TOOL = ROOT / "tools" / "convert_product_animation.py"
HEADER_STRUCT = struct.Struct("<IHHHHHHII")


@unittest.skipUnless(Image is not None, "animation converter requires Pillow")
class AnimationConverterTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="mosaico-anim-test-")
        self.root = Path(self.temporary.name)

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def write_gif(self, name: str, frames: int, size: tuple[int, int] = (32, 24),
                  duration: int = 120) -> Path:
        colors = [(255, 0, 0, 255), (0, 255, 0, 255), (0, 0, 255, 255),
                  (255, 255, 0, 255), (255, 0, 255, 255)]
        images = [Image.new("RGBA", size, colors[index % len(colors)])
                  for index in range(frames)]
        path = self.root / name
        images[0].save(path, save_all=True, append_images=images[1:],
                       duration=duration, loop=0, disposal=2)
        return path

    def write_png_sequence(self, name: str,
                           colors: list[tuple[int, int, int, int]],
                           size: tuple[int, int] = (32, 24)) -> Path:
        """GIF cannot carry 8-bit alpha, so alpha fixtures use PNG frames."""
        frames_dir = self.root / name
        frames_dir.mkdir()
        for index, color in enumerate(colors):
            Image.new("RGBA", size, color).save(
                frames_dir / f"frame_{index:02d}.png")
        return frames_dir

    def run_tool(self, *arguments: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [sys.executable, str(TOOL), *arguments],
            capture_output=True, text=True, check=False)

    def read_header(self, path: Path) -> tuple[bytes, tuple]:
        strip = path.read_bytes()
        return strip, HEADER_STRUCT.unpack_from(strip)

    def test_i8_strip_layout_and_manifest_entry(self) -> None:
        source = self.write_png_sequence(
            "cat", [(255, 0, 0, 255), (0, 255, 0, 255), (0, 0, 0, 0)])
        output = self.root / "assets" / "cat.strip"
        result = self.run_tool(
            "--input", str(source), "--output", str(output),
            "--size", "16x16", "--format", "i8", "--frame-ms", "120",
            "--asset-id", "echo_front", "--product-root", str(self.root))
        self.assertEqual(0, result.returncode, result.stderr)
        strip, header = self.read_header(output)
        magic, version, fmt, width, height, count, frame_ms, palette, frame = header
        self.assertEqual(0x4D4E4156, magic)
        self.assertEqual(1, version)
        self.assertEqual(0, fmt)
        self.assertEqual((16, 16), (width, height))
        self.assertEqual(3, count)
        self.assertEqual(120, frame_ms)
        self.assertEqual(1024, palette)
        self.assertEqual(16 * 16, frame)
        self.assertEqual(HEADER_STRUCT.size + count * (palette + frame),
                         len(strip))
        transparent_plane = strip[HEADER_STRUCT.size + 2 * (palette + frame) +
                                  palette:]
        self.assertEqual({255}, set(transparent_plane))
        entry, _ = json.JSONDecoder().raw_decode(
            result.stdout[result.stdout.index("{"):])
        self.assertEqual(
            {"id": "echo_front", "path": "assets/cat.strip",
             "type": "animation", "storage": "flash"},
            entry)

    def test_output_is_deterministic(self) -> None:
        gif = self.write_gif("loop.gif", frames=4)
        first = self.root / "one.strip"
        second = self.root / "two.strip"
        for output in (first, second):
            result = self.run_tool("--input", str(gif), "--output", str(output),
                                   "--size", "12x12")
            self.assertEqual(0, result.returncode, result.stderr)
        self.assertEqual(first.read_bytes(), second.read_bytes())

    def test_rgb565_pixels_and_subsampling(self) -> None:
        gif = self.write_gif("red.gif", frames=10)
        output = self.root / "red.strip"
        result = self.run_tool(
            "--input", str(gif), "--output", str(output),
            "--size", "8x8", "--format", "rgb565", "--max-frames", "4",
            "--frame-ms", "90")
        self.assertEqual(0, result.returncode, result.stderr)
        strip, header = self.read_header(output)
        _, _, fmt, width, height, count, frame_ms, palette, frame = header
        self.assertEqual((1, 4, 90, 0), (fmt, count, frame_ms, palette))
        self.assertEqual(width * height * 2, frame)
        first_pixel = struct.unpack_from("<H", strip, HEADER_STRUCT.size)[0]
        self.assertEqual(0xF800, first_pixel)

    def test_rgb565a8_appends_alpha_plane(self) -> None:
        source = self.write_png_sequence(
            "fade", [(255, 0, 0, 255), (0, 0, 0, 0)])
        output = self.root / "fade.strip"
        result = self.run_tool("--input", str(source), "--output", str(output),
                               "--size", "8x8", "--format", "rgb565a8")
        self.assertEqual(0, result.returncode, result.stderr)
        strip, header = self.read_header(output)
        _, _, fmt, width, height, count, _, palette, frame = header
        self.assertEqual(2, fmt)
        self.assertEqual(0, palette)
        self.assertEqual(width * height * 3, frame)
        alpha_of_last = strip[HEADER_STRUCT.size + frame + width * height * 2:]
        self.assertEqual({0}, set(alpha_of_last))

    def test_png_directory_input(self) -> None:
        frames_dir = self.root / "frames"
        frames_dir.mkdir()
        for index, color in enumerate(((10, 20, 30, 255), (40, 50, 60, 255))):
            Image.new("RGBA", (20, 20), color).save(
                frames_dir / f"frame_{index:02d}.png")
        output = self.root / "seq.strip"
        result = self.run_tool("--input", str(frames_dir), "--output",
                               str(output), "--size", "10x10")
        self.assertEqual(0, result.returncode, result.stderr)
        _, header = self.read_header(output)
        self.assertEqual(2, header[5])
        self.assertEqual(100, header[6])  # still-frame default cadence

    def test_rejects_bad_geometry(self) -> None:
        gif = self.write_gif("tiny.gif", frames=1)
        for arguments, fragment in (
            (("--size", "4x4"), "8x8..480x480"),
            (("--size", "16x16", "--crop", "0,0,64,64"), "escapes"),
            (("--size", "16x16", "--frame-ms", "5"), "10..10000"),
        ):
            with self.subTest(arguments=arguments):
                result = self.run_tool("--input", str(gif), "--output",
                                       str(self.root / "bad.strip"), *arguments)
                self.assertEqual(1, result.returncode)
                self.assertIn(fragment, result.stderr)

    def test_emitted_header_contract(self) -> None:
        gif = self.write_gif("one.gif", frames=1)
        header_path = self.root / "include" / "strip.h"
        result = self.run_tool("--input", str(gif), "--output",
                               str(self.root / "one.strip"), "--size", "8x8",
                               "--emit-header", str(header_path))
        self.assertEqual(0, result.returncode, result.stderr)
        text = header_path.read_text(encoding="utf-8")
        self.assertIn('#include "mosaico_animation_strip.h"', text)
        self.assertNotIn("typedef struct", text)
        self.assertNotIn("mosaico_anim_strip_frame(", text)

    @unittest.skipUnless(shutil.which("cc"), "public contract test needs a C compiler")
    def test_public_contract_rejects_malformed_payload_layouts(self) -> None:
        source = self.root / "contract.c"
        source.write_text(
            """
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "mosaico_animation_strip.h"

int main(void) {
    union {
        mosaico_anim_strip_header_t align;
        uint8_t bytes[4096];
    } storage = {0};
    uint8_t *bytes = storage.bytes;
    mosaico_anim_strip_header_t *h = (mosaico_anim_strip_header_t *)bytes;
    *h = (mosaico_anim_strip_header_t){
        .magic = MOSAICO_ANIM_STRIP_MAGIC, .version = MOSAICO_ANIM_STRIP_VERSION,
        .format = 0, .width = 8, .height = 8, .frame_count = 2,
        .frame_ms = 100, .palette_bytes = 1024, .frame_bytes = 64,
    };
    assert(mosaico_anim_strip_valid(bytes, sizeof(storage.bytes)));
    size_t block = 0;
    assert(mosaico_anim_strip_frame(bytes, sizeof(storage.bytes), 1, &block) ==
           bytes + sizeof(*h) + 1088u);
    assert(block == 1088u);
    assert(mosaico_anim_strip_frame(bytes, sizeof(storage.bytes), 2, NULL) == NULL);

    h->palette_bytes = 0;
    assert(!mosaico_anim_strip_valid(bytes, sizeof(storage.bytes)));
    h->format = 1;
    h->frame_bytes = 128;
    assert(mosaico_anim_strip_valid(bytes, sizeof(storage.bytes)));
    h->palette_bytes = 4;
    assert(!mosaico_anim_strip_valid(bytes, sizeof(storage.bytes)));
    h->palette_bytes = 0;
    h->format = 2;
    h->frame_bytes = 192;
    assert(mosaico_anim_strip_valid(bytes, sizeof(storage.bytes)));
    h->frame_bytes = 128;
    assert(!mosaico_anim_strip_valid(bytes, sizeof(storage.bytes)));
    h->frame_ms = 0;
    assert(!mosaico_anim_strip_valid(bytes, sizeof(storage.bytes)));
    return 0;
}
""",
            encoding="utf-8",
        )
        executable = self.root / "contract"
        compile_result = subprocess.run(
            [
                shutil.which("cc") or "cc", "-std=c11", "-Wall", "-Wextra",
                "-Werror",
                f"-I{ROOT / 'components/mosaico_core/include'}", str(source),
                "-o", str(executable),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(0, compile_result.returncode, compile_result.stderr)
        run_result = subprocess.run(
            [str(executable)], capture_output=True, text=True, check=False
        )
        self.assertEqual(0, run_result.returncode, run_result.stderr)


class Rgb565PackingProperties(unittest.TestCase):
    """The packing must not be one-sided, and the dither must not be inert.

    The converter shipped for months with a bare mask — `(r & 0xF8) << 8` —
    which truncates: every colour pulled down by up to 7/255, mean -3.5 on
    red and blue. Every gradient in every converted asset landed on the
    panel with the same banding a hand-drawn gradient had, and nothing here
    would have noticed. These are property checks rather than golden bytes
    so they survive a rewrite of the packing loop.
    """

    def _pack_gray(self, value: int, dither: bool):
        from PIL import Image
        frame = Image.new("RGB", (4, 4), (value, value, value))
        data = converter.rgb565_bytes(frame, dither)
        out = []
        for i in range(0, len(data), 2):
            code = struct.unpack_from("<H", data, i)[0]
            out.append((((code >> 11) & 0x1F) << 3,
                        ((code >> 5) & 0x3F) << 2,
                        (code & 0x1F) << 3))
        return out

    def test_flat_packing_error_is_two_sided(self) -> None:
        total_r = total_g = 0
        counted = 0
        for value in range(0, 249):
            r, g, _ = self._pack_gray(value, dither=False)[0]
            self.assertLessEqual(abs(r - value), 4,
                                 f"R {value} packed to {r}")
            self.assertLessEqual(abs(g - value), 2,
                                 f"G {value} packed to {g}")
            total_r += r - value
            total_g += g - value
            counted += 1
        # Truncation gives a mean of -3.5 on red; rounding-half-up gives
        # +0.5. The bound sits between them.
        self.assertLessEqual(abs(total_r / counted), 1.0,
                             f"R error one-sided: mean {total_r / counted:+.3f}")
        self.assertLessEqual(abs(total_g / counted), 1.0,
                             f"G error one-sided: mean {total_g / counted:+.3f}")

    def test_dither_is_unbiased_over_the_bayer_tile(self) -> None:
        """The 4x4 block mean must equal the input — that is what makes the
        dither actually spread error rather than shift it."""
        for value in range(0, 248):
            cells = self._pack_gray(value, dither=True)
            mean_r = sum(c[0] for c in cells) / len(cells)
            mean_b = sum(c[2] for c in cells) / len(cells)
            self.assertAlmostEqual(mean_r, value, places=6,
                                   msg=f"R biased at {value}")
            self.assertAlmostEqual(mean_b, value, places=6,
                                   msg=f"B biased at {value}")
        for value in range(0, 252):
            cells = self._pack_gray(value, dither=True)
            mean_g = sum(c[1] for c in cells) / len(cells)
            self.assertAlmostEqual(mean_g, value, places=6,
                                   msg=f"G biased at {value}")

    def test_dither_off_by_default_and_flat_artwork_stays_flat(self) -> None:
        """A moving sprite over a fixed Bayer grid crawls, so flat frames
        must come out as one code, not sixteen."""
        codes = {tuple(c) for c in self._pack_gray(130, dither=False)}
        self.assertEqual(1, len(codes), f"flat frame split into {codes}")

    def test_white_survives_the_clamp(self) -> None:
        """255+4 is 259, and 259 & 0xF8 is 256 — without the clamp that
        shifts out of the field and turns white into black."""
        for dither in (False, True):
            for r, g, b in self._pack_gray(255, dither):
                self.assertEqual((248, 252, 248), (r, g, b),
                                 f"white broke with dither={dither}")

    def test_bayer_matrix_matches_the_renderers(self) -> None:
        """The framework's scene renderers carry the same matrix; a divergence
        would make converted assets and hand-drawn artwork stipple out of
        step on the same screen."""
        header = (ROOT / "components/mosaico_pixel/include/mosaico_pixel.h").read_text(
            encoding="utf-8")
        for row in converter.BAYER4:
            rendered = ", ".join(f"{v:2d}" if v >= 10 else f" {v}" for v in row)
            self.assertIn(rendered.replace("  ", " "),
                          header.replace("  ", " "),
                          f"Bayer row {row} not found in mosaico_pixel.h")


if __name__ == "__main__":
    unittest.main()
