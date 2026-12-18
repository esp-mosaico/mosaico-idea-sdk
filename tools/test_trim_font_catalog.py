#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Unit tests for tools/mosaico_trim_font_catalog.py."""

from __future__ import annotations

import struct
import sys
import unittest
import zlib
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(TOOLS.parent / "components/mosaico_fonts/tools"))

import gspc_format  # noqa: E402
import mosaico_trim_font_catalog as trim  # noqa: E402


def _make_sfnt_cmap(bmp_cps: list[int], ext_cps: list[int] = ()) -> bytes:
    """Build a minimal valid OTTO SFNT containing cmap format 4 and optional format 12."""
    subtables: list[tuple[int, int, bytes]] = []
    if bmp_cps:
        segs = sorted(set(bmp_cps)) + [0xFFFF]
        seg_count = len(segs)
        ends = struct.pack(f">{seg_count}H", *segs)
        starts = struct.pack(f">{seg_count}H", *segs)
        deltas = []
        for idx, cp in enumerate(segs):
            deltas.append(1 if cp == 0xFFFF else ((idx + 1) - cp))
        # Clamp via 16-bit wrap
        deltas = [((d + 0x8000) & 0xFFFF) - 0x8000 for d in deltas]
        delta_b = struct.pack(f">{seg_count}h", *deltas)
        range_b = struct.pack(f">{seg_count}H", *([0] * seg_count))
        length = 14 + 2 * seg_count + 2 + 6 * seg_count
        sub4 = struct.pack(">HHHHHHH", 4, length, 0, seg_count * 2, 2, 0, 0)
        sub4 += ends + b"\x00\x00" + starts + delta_b + range_b
        subtables.append((3, 1, sub4))
    if ext_cps:
        groups = b"".join(
            struct.pack(">III", cp, cp, 100 + i) for i, cp in enumerate(sorted(set(ext_cps)))
        )
        sub12 = struct.pack(">HHIII", 12, 0, 16 + len(groups), 0, len(set(ext_cps))) + groups
        subtables.append((3, 10, sub12))
    cmap_hdr = struct.pack(">HH", 0, len(subtables))
    offset = 4 + 8 * len(subtables)
    recs = bytearray()
    blobs = bytearray()
    for pid, eid, blob in subtables:
        recs += struct.pack(">HHI", pid, eid, offset)
        blobs += blob
        offset += len(blob)
    cmap = cmap_hdr + bytes(recs) + bytes(blobs)
    padded_len = (len(cmap) + 3) & ~3
    table_off = 12 + 16
    sfnt = struct.pack(">4sHHHH", b"OTTO", 1, 16, 0, 0)
    sfnt += struct.pack(">4sIII", b"cmap", zlib.crc32(cmap), table_off, len(cmap))
    sfnt += cmap + b"\x00" * (padded_len - len(cmap))
    return sfnt


def _make_sample_catalog() -> bytes:
    # Glyph 0 = '?' (replacement), 1 = 'A', 2 = U+4E2D ('中'), 3 = U+0E01 (Thai 'ก'), 4 = U+20000
    glyphs = [
        (gspc_format.glyph_record(4, 6, 1, 6, 8), bytes([0x10] * 24)),
        (gspc_format.glyph_record(6, 8, 0, 8, 10), bytes([0x20] * 48)),
        (gspc_format.glyph_record(10, 10, 1, 9, 12), bytes([0x30] * 100)),
        (gspc_format.glyph_record(8, 10, 1, 9, 10), bytes([0x40] * 80)),
        (gspc_format.glyph_record(10, 10, 1, 9, 12), bytes([0x50] * 100)),
    ]
    direct = [0] * gspc_format.ASCII_DIRECT
    direct[ord("A") - gspc_format.DIRECT_FIRST] = 1
    extended = [(0x0E01, 3), (0x4E2D, 2), (0x20000, 4)]
    metrics = [24, 20, -4, 24, 20, 0, 1, len(glyphs), 0, 0, 0, 0]
    stub = gspc_format.Gfb(
        gspc_format.GFB_VERSION, 1, 0x115C9C74, 0, metrics, [], direct, extended, [(64, 1, b"\x00" * 64)], {}
    )
    gfb = stub.with_glyphs(glyphs, replacement=0, ascent=20, descent=-4, line_height=24)
    return gspc_format.Gspb(
        (1, 1), 1, 0xABCD, 0, [gspc_format.GspbMember(gspc_format.MEMBER_GFB, 0x115C9C74, 0x42, 0, gfb.to_bytes())]
    ).to_bytes()


class TrimFontCatalogTests(unittest.TestCase):
    def test_trims_covered_keeps_missing_and_ascii(self) -> None:
        cat = _make_sample_catalog()
        font = _make_sfnt_cmap([ord("A"), 0x4E2D], [0x20000])
        out, report = trim.trim_catalog_bytes(cat, font, keep_ascii=True)
        gspb = gspc_format.Gspb.parse(out)
        self.assertEqual(len(gspb.members), 1)
        self.assertEqual(gspb.members[0].member_id, 0x115C9C74)
        gfb = gspc_format.Gfb.parse(gspb.members[0].data)
        self.assertEqual([cp for cp, _ in gfb.extended], [0x0E01])
        self.assertEqual(len(gfb.records), 3)  # replacement, 'A', U+0E01
        self.assertEqual(gfb.glyph_bitmap(gfb.extended[0][1]), bytes([0x40] * 80))
        self.assertEqual(report["packs"]["0x115c9c74"]["keptExtended"], 1)

    def test_drop_ascii_omits_covered_ascii(self) -> None:
        cat = _make_sample_catalog()
        font = _make_sfnt_cmap([ord("A"), 0x4E2D, 0x0E01], [0x20000])
        out, _ = trim.trim_catalog_bytes(cat, font, keep_ascii=False)
        gfb = gspc_format.Gfb.parse(gspc_format.Gspb.parse(out).members[0].data)
        self.assertEqual(gfb.extended, [])
        self.assertEqual(len(gfb.records), 1)  # replacement only

    def test_rejects_invalid_sfnt(self) -> None:
        with self.assertRaises(ValueError):
            trim.read_sfnt_codepoints(b"NOPE12345678")


if __name__ == "__main__":
    unittest.main()
