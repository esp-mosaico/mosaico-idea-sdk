#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Unit tests for tools/mosaico_compress_asset.py."""

from __future__ import annotations

import gzip
import struct
import tempfile
import time
import unittest
import zlib
from pathlib import Path

import mosaico_compress_asset as compressor


class CompressAssetTests(unittest.TestCase):
    def test_gzip_is_deterministic_and_round_trips(self) -> None:
        raw = b"<!doctype html><html><body>Mosaico Portal</body></html>" * 16
        a = compressor.compress_bytes(raw, mode="gzip")
        time.sleep(0.01)
        b = compressor.compress_bytes(raw, mode="gzip")
        self.assertEqual(a, b)
        self.assertEqual(gzip.decompress(a), raw)
        self.assertLess(len(a), len(raw))

    def test_zlib_hdr_layout_and_adler32(self) -> None:
        raw = b"Shortcut payload\x00\x01\x02" * 32
        blob = compressor.compress_bytes(raw, mode="zlib-hdr")
        raw_len, adler = struct.unpack("<II", blob[:8])
        self.assertEqual(raw_len, len(raw))
        self.assertEqual(adler, zlib.adler32(raw) & 0xFFFFFFFF)
        self.assertEqual(zlib.decompress(blob[8:]), raw)

    def test_cli_skips_redundant_rewrite(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "portal.html"
            dst = Path(td) / "portal.html.gz"
            src.write_bytes(b"<h1>Hello</h1>" * 20)
            self.assertEqual(compressor.main(["--gzip", str(src), str(dst)]), 0)
            mtime_before = dst.stat().st_mtime_ns
            time.sleep(0.02)
            self.assertEqual(compressor.main(["--gzip", str(src), str(dst)]), 0)
            self.assertEqual(dst.stat().st_mtime_ns, mtime_before)


if __name__ == "__main__":
    unittest.main()
