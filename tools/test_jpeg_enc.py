#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Verify mosaico_jpeg_encode_rgb565 output decodes cleanly with Pillow."""

from __future__ import annotations

import ctypes
import io
import os
import platform
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]


def _pack565(r: int, g: int, b: int) -> int:
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


class JpegEncoderRoundTripTests(unittest.TestCase):
    def test_rgb565_encodes_to_pillow_decodable_jpeg_with_mirror_and_odd_dims(self) -> None:
        cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
        self.assertIsNotNone(cc)
        with tempfile.TemporaryDirectory() as td:
            ext = ".dylib" if platform.system() == "Darwin" else ".so"
            so = Path(td) / f"libmosaico_jpeg{ext}"
            subprocess.run(
                [
                    cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC",
                    f"-I{ROOT / 'components' / 'mosaico_jpeg' / 'include'}",
                    str(ROOT / "components" / "mosaico_jpeg" / "src" / "mosaico_jpeg_enc.c"),
                    "-o", str(so),
                ],
                check=True,
            )
            lib = ctypes.CDLL(str(so))
            lib.mosaico_jpeg_encode_rgb565.argtypes = [
                ctypes.POINTER(ctypes.c_uint16), ctypes.c_int, ctypes.c_int,
                ctypes.c_bool, ctypes.c_int,
                ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t,
            ]
            lib.mosaico_jpeg_encode_rgb565.restype = ctypes.c_size_t

            # Odd non-16-aligned dimensions: left half bright red, right half bright blue
            w, h = 50, 34
            pixels = (ctypes.c_uint16 * (w * h))()
            red = _pack565(240, 20, 20)
            blue = _pack565(20, 40, 240)
            for y in range(h):
                for x in range(w):
                    pixels[y * w + x] = red if x < w // 2 else blue

            out = (ctypes.c_uint8 * 32768)()
            n = lib.mosaico_jpeg_encode_rgb565(pixels, w, h, False, 85, out, 32768)
            self.assertGreater(n, 200)
            im = Image.open(io.BytesIO(bytes(out[:n]))).convert("RGB")
            self.assertEqual(im.size, (w, h))
            lr, lg, lb = im.getpixel((8, h // 2))
            rr, rg, rb = im.getpixel((w - 9, h // 2))
            self.assertGreater(lr, 180)
            self.assertLess(lb, 70)
            self.assertGreater(rb, 180)
            self.assertLess(rr, 70)

            # Mirrored: left becomes blue, right becomes red
            n_mir = lib.mosaico_jpeg_encode_rgb565(pixels, w, h, True, 85, out, 32768)
            self.assertGreater(n_mir, 200)
            im_m = Image.open(io.BytesIO(bytes(out[:n_mir]))).convert("RGB")
            self.assertEqual(im_m.size, (w, h))
            mlr, _, mlb = im_m.getpixel((8, h // 2))
            mrr, _, mrb = im_m.getpixel((w - 9, h // 2))
            self.assertGreater(mlb, 180)
            self.assertGreater(mrr, 180)
            self.assertLess(mlr, 70)
            self.assertLess(mrb, 70)


if __name__ == "__main__":
    unittest.main()
