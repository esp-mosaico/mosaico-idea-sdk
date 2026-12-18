#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Unit tests for tools/mosaico_compress_gsp_bundle.py."""

from __future__ import annotations

import struct
import tempfile
import unittest
import zlib
from pathlib import Path

from mosaico_compress_gsp_bundle import GSPZ_MAGIC, MAX_RAW_BYTES, compress_bundle, main


class CompressGspBundleTests(unittest.TestCase):
    def test_round_trip_preserves_bytes_and_header(self) -> None:
        raw = b"GSPB" + bytes(range(256)) * 64 + b"\x00" * 4096
        wrapped = compress_bundle(raw)
        magic, raw_size, adler = struct.unpack_from("<4sII", wrapped, 0)
        self.assertEqual(GSPZ_MAGIC, magic)
        self.assertEqual(len(raw), raw_size)
        self.assertEqual(zlib.adler32(raw) & 0xFFFFFFFF, adler)
        self.assertLess(len(wrapped), len(raw))
        self.assertEqual(raw, zlib.decompress(wrapped[12:]))

    def test_rejects_non_gspb_and_short_and_oversized_inputs(self) -> None:
        with self.assertRaisesRegex(ValueError, "not a GSPB"):
            compress_bundle(b"NOPE" + b"\x00" * 64)
        with self.assertRaisesRegex(ValueError, "not a GSPB"):
            compress_bundle(b"GSPB" + b"\x00" * 16)
        with self.assertRaisesRegex(ValueError, "exceeding limit"):
            compress_bundle(b"GSPB" + b"\x00" * MAX_RAW_BYTES)

    def test_cli_writes_atomically_and_matches_library(self) -> None:
        raw = b"GSPB" + b"abcd" * 200
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "test.app.gspb"
            dst = Path(tmp) / "out" / "test.app.gspz"
            src.write_bytes(raw)
            self.assertEqual(0, main([str(src), str(dst)]))
            self.assertTrue(dst.is_file())
            self.assertFalse(dst.with_suffix(".gspz.tmp").exists())
            self.assertEqual(raw, zlib.decompress(dst.read_bytes()[12:]))


if __name__ == "__main__":
    unittest.main()
