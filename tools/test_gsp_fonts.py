#!/usr/bin/env python3
"""Tests of the GSP font tools.

components/mosaico_fonts/tools/: the glyph store (glyph_store.py), the importer
of the rasteriser's output (font_import.py), and gsp_fonts.py: the text
arithmetic, the proxy fonts, GFB/GSPB substitution, kerned pairs and
overlapping glyph edges; and the pure parts of tools/gsp_font_grid.py.
The gspc and simulator runs are the gate itself (the fast test font_grid_quick).
The fixture bundle in testdata/gsp_fonts was compiled by gspc 0.5.0 from
fixture.json there. System copy comes from the scene fragments. Product scenes
and conversation text have separate gates.
"""

from __future__ import annotations

import contextlib
import copy
import dataclasses
import io
import json
import re
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest import mock

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "components" / "mosaico_fonts" / "tools"))
sys.path.insert(0, str(ROOT / "tools"))

import font_import  # noqa: E402
import glyph_store  # noqa: E402
import gsp_font_grid as grid  # noqa: E402
import gsp_fonts  # noqa: E402
import gspc_format  # noqa: E402
import icon_font  # noqa: E402

GLYPHS = ROOT / "components" / "mosaico_fonts" / "glyphs"
FIXTURE = Path(__file__).resolve().parent / "testdata" / "gsp_fonts"

try:
    import fontTools  # noqa: F401
    HAVE_FONTTOOLS = True
except ImportError:
    HAVE_FONTTOOLS = False

_LOADED: dict[str, gsp_fonts.GlyphFont] = {}


def font(name: str) -> gsp_fonts.GlyphFont:
    if name not in _LOADED:
        _LOADED[name] = gsp_fonts.GlyphFont.from_file(GLYPHS / f"{name}.mgf")
    return _LOADED[name]


def parse(source: str, version=font_import.READER_VERSION) -> gsp_fonts.GlyphFont:
    """A synthetic converter output, imported as the store holds it."""
    return gsp_fonts.GlyphFont.from_stored(font_import.from_c_source(source, version))


def synthetic(glyphs, cmaps, *, kerning="", kern_dsc="NULL", kern_classes=0, kern_scale=16,
              bitmap=(0,), line_height=10, base_line=2, bpp=4, bitmap_format=0, extra=""):
    """lv_font_conv 1.5.3 output around the given tables (a C source string)."""
    glyph_lines = ",\n".join(
        "    {.bitmap_index = %d, .adv_w = %d, .box_w = %d, .box_h = %d, .ofs_x = %d, .ofs_y = %d}"
        % tuple(g) for g in [(0, 0, 0, 0, 0, 0)] + list(glyphs))
    lists, cmap_lines = [], []
    for index, (start, length, first, unicode_list, ofs_list, kind) in enumerate(cmaps):
        names = {}
        for key, values, ctype in (("unicode_list", unicode_list, "uint16_t"),
                                   ("glyph_id_ofs_list", ofs_list,
                                    "uint8_t" if kind.startswith("FORMAT0") else "uint16_t")):
            if values is None:
                names[key] = "NULL"
            else:
                names[key] = f"{key}_{index}"
                lists.append(f"static const {ctype} {key}_{index}[] = {{\n    "
                             + ", ".join(hex(v) if key == "unicode_list" else str(v) for v in values)
                             + "\n};\n")
        count = len(unicode_list if unicode_list is not None else ofs_list or ())
        cmap_lines.append(
            f"    {{\n        .range_start = {start}, .range_length = {length}, .glyph_id_start = {first},\n"
            f"        .unicode_list = {names['unicode_list']}, .glyph_id_ofs_list = {names['glyph_id_ofs_list']}, "
            f".list_length = {count}, .type = LV_FONT_FMT_TXT_CMAP_{kind}\n    }}")
    return f"""/*******************************************************************************
 * Size: 12 px
 * Bpp: {bpp}
 * Opts: --bpp {bpp} --format lvgl --no-compress
 ******************************************************************************/

#ifdef LV_LVGL_H_INCLUDE_SIMPLE
#include "lvgl.h"
#else
#include "lvgl/lvgl.h"
#endif

#ifndef TEST_FONT
#define TEST_FONT 1
#endif

#if TEST_FONT

static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {{
    /* U+0041 "A" */
    {", ".join(hex(b) for b in bitmap)}
}};

static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {{
{glyph_lines}
}};

{"".join(lists)}
static const lv_font_fmt_txt_cmap_t cmaps[] =
{{
{",".join(cmap_lines)}
}};

{kerning}

#if LVGL_VERSION_MAJOR == 8
static  lv_font_fmt_txt_glyph_cache_t cache;
#endif

#if LVGL_VERSION_MAJOR >= 8
static const lv_font_fmt_txt_dsc_t font_dsc = {{
#else
static lv_font_fmt_txt_dsc_t font_dsc = {{
#endif
    .glyph_bitmap = glyph_bitmap,
    .glyph_dsc = glyph_dsc,
    .cmaps = cmaps,
    .kern_dsc = {kern_dsc},
    .kern_scale = {kern_scale},
    .cmap_num = {len(cmaps)},
    .bpp = {bpp},
    .kern_classes = {kern_classes},
    .bitmap_format = {bitmap_format},
#if LVGL_VERSION_MAJOR == 8
    .cache = &cache
#endif
}};

#if LVGL_VERSION_MAJOR >= 8
const lv_font_t test_font = {{
#else
lv_font_t test_font = {{
#endif
    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,
    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,
    .line_height = {line_height},
    .base_line = {base_line},
#if !(LVGL_VERSION_MAJOR == 6 && LVGL_VERSION_MINOR == 0)
    .subpx = LV_FONT_SUBPX_NONE,
#endif
#if LV_VERSION_CHECK(7, 4, 0) || LVGL_VERSION_MAJOR >= 8
    .underline_position = -1,
    .underline_thickness = 1,
#endif
    .dsc = &font_dsc,
#if LV_VERSION_CHECK(8, 2, 0) || LVGL_VERSION_MAJOR >= 9
    .fallback = NULL,
#endif
    .user_data = NULL,{extra}
}};

#endif /*#if TEST_FONT*/
"""


def class_kerning(left, right, values, left_count, right_count):
    return f"""
static const uint8_t kern_left_class_mapping[] =
{{
    {", ".join(map(str, left))}
}};
static const uint8_t kern_right_class_mapping[] =
{{
    {", ".join(map(str, right))}
}};
static const int8_t kern_class_values[] =
{{
    {", ".join(map(str, values))}
}};
static const lv_font_fmt_txt_kern_classes_t kern_classes =
{{
    .class_pair_values   = kern_class_values,
    .left_class_mapping  = kern_left_class_mapping,
    .right_class_mapping = kern_right_class_mapping,
    .left_class_cnt      = {left_count},
    .right_class_cnt     = {right_count},
}};
"""


def pair_kerning(pairs, values, wide=False):
    ctype = "uint16_t" if wide else "uint8_t"
    return f"""
static const {ctype} kern_pair_glyph_ids[] =
{{
    {", ".join(f"{a}, {b}" for a, b in pairs)}
}};
static const int8_t kern_pair_values[] =
{{
    {", ".join(map(str, values))}
}};
static const lv_font_fmt_txt_kern_pair_t kern_pairs =
{{
    .glyph_ids = kern_pair_glyph_ids,
    .values = kern_pair_values,
    .pair_cnt = {len(pairs)},
    .glyph_ids_size = {1 if wide else 0}
}};
"""


def synthetic_cbin(glyphs, first_codepoint, *, kerning=None, bitmap=(0,), line_height=10,
                   base_line=2, bpp=4, kern_scale=16, flags=0):
    """The same tables as the converter's CBIN (`--format cbin`), laid out as
    font_import.from_cbin reads them: one FORMAT0_TINY codepoint map from
    first_codepoint over the glyphs, and optional class kerning (left, right,
    values, left_count, right_count) with one class per glyph id."""
    everything = [(0, 0, 0, 0, 0, 0)] + list(glyphs)
    count = len(everything)
    maps = struct.pack("<IHHIIHBx", first_codepoint, len(glyphs), 1, 0, 0, 0,
                       font_import.CMAP_FORMAT0_TINY)
    table = b"".join(struct.pack("<IIHHhh", *glyph) for glyph in everything)
    kern = b""
    if kerning:
        left, right, values, left_count, right_count = kerning
        pairs = struct.pack(f"<{len(values)}b", *values)
        kern = (struct.pack("<IIIBBxx", 16, 16 + len(pairs), 16 + len(pairs) + count,
                            left_count, right_count) + pairs + bytes(left) + bytes(right))
    dsc_size = font_import.CBIN_DSC32_SIZE
    maps_at = dsc_size
    glyphs_at = maps_at + len(maps)
    kern_at = glyphs_at + len(table) if kern else 0
    bitmap_at = glyphs_at + len(table) + len(kern)
    packed = 1 | (bpp << 9) | ((1 if kerning else 0) << 13)
    dsc = bytearray(dsc_size)
    struct.pack_into("<IIIIHHB", dsc, 0, bitmap_at, glyphs_at, maps_at, kern_at, kern_scale,
                     packed, 0)
    header = bytearray(font_import.CBIN_FONT32_SIZE)
    struct.pack_into("<II", header, 12, line_height, base_line)
    struct.pack_into("<Bbb", header, 20, flags, -1, 1)
    struct.pack_into("<I", header, 24, len(header))
    return bytes(header + dsc + maps + table + kern + bytes(bitmap))


# Glyphs 1..9 of the cmap test; boxes are empty, adv_w 160 = 10 px.
PLAIN = [(0, 160, 0, 0, 0, 0)] * 9


class ImportTests(unittest.TestCase):
    """font_import.py reads the rasteriser's output as the fonts' reader resolves it."""

    def test_every_framework_font_covers_its_tier(self) -> None:
        manifest = json.loads((GLYPHS.parent / "font_manifest.json").read_text(encoding="utf-8"))
        for tier in manifest["tiers"]:
            parsed = font(Path(tier["output"]).stem)
            charset = manifest["fullCharset"] if tier["charset"] == "@full" else tier["charset"]
            wanted = {ord(ch) for ch in charset if ch != "\n"}
            self.assertEqual(set(parsed.codepoints()), wanted, tier["name"])
            self.assertEqual(parsed.size_px, tier["sizePx"])
            self.assertEqual(parsed.bpp, 4)

    def test_codepoint_maps_resolve_as_the_reader_does(self) -> None:
        parsed = parse(synthetic(PLAIN, [
            (0x41, 3, 1, None, None, "FORMAT0_TINY"),         # A B C -> 1 2 3
            (0x30, 4, 4, None, [0, 0, 1, 2], "FORMAT0_FULL"),  # 0 -> 4, 1 moves on, 2 3 -> 5 6
            (0x31, 0x20, 7, [0x0, 0x10], None, "SPARSE_TINY"),  # 1 -> 7; A is cmap 0's
            (0x35, 1, 9, None, None, "FORMAT0_TINY"),          # shadowed: cmap 2 misses 5 first
            (0x60, 0x10, 8, [0x0, 0x2], [1, 0], "SPARSE_FULL"),  # ` -> 9, b -> 8
        ]))
        self.assertEqual(parsed.codepoints(), {0x30: 4, 0x31: 7, 0x32: 5, 0x33: 6, 0x41: 1,
                                               0x42: 2, 0x43: 3, 0x60: 9, 0x62: 8})
        self.assertEqual(parsed.glyph_id(0x35), 0)  # the reader stops at the sparse miss
        self.assertEqual(parsed.glyph_id(0), 0)

    def test_advance_and_kerning_arithmetic(self) -> None:
        glyphs = [(0, 152, 0, 0, 0, 0), (0, 144, 0, 0, 0, 0), (0, 136, 0, 0, 0, 0)]
        source = synthetic(glyphs, [(0x41, 3, 1, None, None, "FORMAT0_TINY")],
                           kerning=class_kerning([0, 1, 1, 2], [0, 1, 1, 1], [-1, -9], 2, 1),
                           kern_dsc="&kern_classes", kern_classes=1, kern_scale=20)
        parsed = parse(source)
        # kv = (k * 20) >> 4 floors: -1 -> -2, -9 -> -12.
        self.assertEqual(parsed.advance(ord("A")), 10)          # (152 + 8) >> 4
        self.assertEqual(parsed.advance(ord("A"), ord("B")), 9)  # (152 - 2 + 8) >> 4
        self.assertEqual(parsed.advance(ord("B"), ord("A")), 9)  # 144 - 2: no pixel moves
        self.assertEqual(parsed.effective_kerning(ord("B"), ord("A")), 0)
        self.assertEqual(parsed.advance(ord("C")), 9)            # (136 + 8) >> 4
        self.assertEqual(parsed.advance(ord("C"), ord("A")), 8)  # (136 - 12 + 8) >> 4
        self.assertEqual(gsp_fonts.kerned_glyph_pairs(parsed), {(1, 1): -1, (1, 2): -1, (1, 3): -1,
                                                             (3, 1): -1, (3, 2): -1, (3, 3): -1})
        self.assertEqual(gsp_fonts.kerned_pairs(parsed, "B"), [])
        self.assertEqual(gsp_fonts.kerned_pairs(parsed, "AC"), [("A", "A", -1), ("A", "C", -1),
                                                             ("C", "A", -1), ("C", "C", -1)])
        self.assertFalse(parsed.glyph_dsc(0x09).found)  # a tab is looked up as a space

    def test_pair_kerning_with_8_and_16_bit_ids(self) -> None:
        glyphs = [(0, 160, 0, 0, 0, 0)] * 3
        cmap = [(0x41, 3, 1, None, None, "FORMAT0_TINY")]
        for wide in (False, True):
            parsed = parse(synthetic(
                glyphs, cmap, kerning=pair_kerning([(1, 2), (2, 3)], [-16, 8], wide),
                kern_dsc="&kern_pairs"))
            self.assertEqual(parsed.kern_value(1, 2), -16)
            self.assertEqual(parsed.kern_value(2, 1), 0)
            self.assertEqual(parsed.advance(ord("A"), ord("B")), 9)   # (160 - 16 + 8) >> 4
            self.assertEqual(parsed.advance(ord("B"), ord("C")), 11)  # (160 + 8 + 8) >> 4
            self.assertEqual(gsp_fonts.kerned_glyph_pairs(parsed), {(1, 2): -1, (2, 3): 1})

    def test_missing_codepoint_is_the_placeholder(self) -> None:
        glyphs = [(0, 160, 0, 0, 0, 0)] * 2
        parsed = parse(synthetic(
            glyphs, [(0x41, 2, 1, None, None, "FORMAT0_TINY")],
            kerning=pair_kerning([(1, 2)], [-32]), kern_dsc="&kern_pairs", line_height=11))
        missing = parsed.glyph_dsc(0x4E00, ord("A"))
        self.assertEqual((missing.found, missing.adv, missing.box_w, missing.box_h), (False, 7, 5, 11))
        self.assertEqual(parsed.advance(ord("A"), 0x4E00), 10)  # nothing kerns against it
        self.assertEqual(parsed.missing_codepoints("AB\N{CJK UNIFIED IDEOGRAPH-4E00}\n"), [0x4E00])
        box, outline = parsed.placeholder()
        rows = [outline[y * box.adv:(y + 1) * box.adv] for y in range(box.box_h)]
        self.assertEqual(rows[0], b"\xff" * 7)
        self.assertEqual(rows[5], b"\xff" + b"\x00" * 5 + b"\xff")
        self.assertEqual(box.ofs_y + box.box_h, parsed.ascent)

    def test_bitmaps_run_across_rows_without_padding(self) -> None:
        # A 3x2 glyph at 4 bpp: six nibbles 1..6 in three bytes, rows unpadded.
        glyphs = [(0, 160, 3, 2, 0, 0)]
        cmap = [(0x41, 1, 1, None, None, "FORMAT0_TINY")]
        parsed = parse(synthetic(glyphs, cmap, bitmap=(0x12, 0x34, 0x56)))
        self.assertEqual(parsed.coverage(1), bytes(k * 17 for k in range(1, 7)))
        two_bpp = parse(synthetic(glyphs, cmap, bitmap=(0b00011011, 0b11000000), bpp=2))
        self.assertEqual(two_bpp.coverage(1), bytes((0, 85, 170, 255, 255, 0)))

    def test_refuses_what_it_cannot_store_unchanged(self) -> None:
        cmap = [(0x41, 1, 1, None, None, "FORMAT0_TINY")]
        glyphs = [(0, 160, 0, 0, 0, 0)]
        with self.assertRaisesRegex(font_import.FontImportError, "compressed"):
            parse(synthetic(glyphs, cmap, bitmap_format=1))
        with self.assertRaisesRegex(font_import.FontImportError, "fallback"):
            parse(synthetic(glyphs, cmap).replace(".fallback = NULL", ".fallback = &other"))
        # The store has no kerning switch: every store font kerns (the text
        # layout test reads them so).
        with self.assertRaisesRegex(font_import.FontImportError, "kerning switched off"):
            parse(synthetic(glyphs, cmap).replace(".fallback = NULL",
                                                  ".fallback = NULL,\n    .kerning = LV_FONT_KERNING_NONE"))
        cbin = synthetic_cbin(glyphs, 0x41, flags=0x04)
        with self.assertRaisesRegex(font_import.FontImportError, "kerning switched off"):
            font_import.from_cbin(cbin, "noto", 12)
        with self.assertRaisesRegex(font_import.FontImportError, "Size"):
            parse("const lv_font_t f = {};")

    def test_preprocessor_takes_the_reader_versions_branches(self) -> None:
        source = synthetic(PLAIN[:1], [(0x41, 1, 1, None, None, "FORMAT0_TINY")])
        self.assertEqual(parse(source).underline_position, -1)
        # Reader 7.3 has no underline fields in this output: the branch is dropped.
        self.assertEqual(parse(source, (7, 3, 0)).underline_position, 0)

    def test_a_cbin_imports_as_its_c_source_does(self) -> None:
        # The conversation font is regenerated from the converter's CBIN: the
        # same tables must give the same store font as the C source does.
        glyphs = [(0, 152, 3, 2, 0, 1), (3, 144, 0, 0, 0, 0), (3, 136, 1, 1, -1, 0)]
        bitmap = (0x12, 0x34, 0x56, 0xF0)
        kerning = ([0, 1, 1, 2], [0, 1, 1, 1], [-1, -9], 2, 1)
        from_c = gsp_fonts.GlyphFont.from_stored(font_import.from_c_source(synthetic(
            glyphs, [(0x41, 3, 1, None, None, "FORMAT0_TINY")],
            kerning=class_kerning(*kerning), kern_dsc="&kern_classes", kern_classes=1,
            kern_scale=20, bitmap=bitmap)))
        from_cbin = gsp_fonts.GlyphFont.from_stored(font_import.from_cbin(
            synthetic_cbin(glyphs, 0x41, kerning=kerning, kern_scale=20, bitmap=bitmap),
            "test_font", 12))
        for field in ("glyphs", "bitmap", "cmap", "kern_classes", "kern_scale", "line_height",
                      "base_line", "underline_position", "underline_thickness", "bpp"):
            self.assertEqual(getattr(from_c, field), getattr(from_cbin, field), field)
        self.assertEqual(from_cbin.advance(ord("C"), ord("A")), 8)

    def test_the_store_holds_what_was_imported(self) -> None:
        glyphs = [(0, 152, 3, 2, 0, 1), (3, 144, 0, 0, 0, 0), (3, 136, 1, 1, -1, 0)]
        source = synthetic(glyphs, [(0x41, 3, 1, None, None, "FORMAT0_TINY")],
                           kerning=class_kerning([0, 1, 1, 2], [0, 1, 1, 1], [-1, -9], 2, 1),
                           kern_dsc="&kern_classes", kern_classes=1, kern_scale=20,
                           bitmap=(0x12, 0x34, 0x56, 0xF0))
        stored = font_import.from_c_source(source)
        data = glyph_store.encode_font(stored)
        back = glyph_store.decode_font(data)
        self.assertEqual(glyph_store.encode_font(back), data)
        a, b = gsp_fonts.GlyphFont.from_stored(stored), gsp_fonts.GlyphFont.from_stored(back)
        self.assertEqual((a.glyphs, a.bitmap, a.cmap, a.kern_classes), (b.glyphs, b.bitmap, b.cmap,
                                                                        b.kern_classes))
        self.assertEqual(b.advance(ord("C"), ord("A")), 8)


class ProxyTests(unittest.TestCase):
    def test_committed_proxies_match_their_fonts(self) -> None:
        # The stdlib reader checks units, metrics, cmap, advances, boxes and every
        # GPOS pair of all current system proxies, and the manifest's hashes.
        self.assertEqual(gsp_fonts.proxies(check=True), [])

    def test_check_catches_a_wrong_advance_box_or_pair(self) -> None:
        body = font("mosaico_body_24")
        data = bytearray((gsp_fonts.PROXY_DIR / "mosaico_body_24.ttf").read_bytes())
        tables = {}
        for index in range(struct.unpack_from(">H", data, 4)[0]):
            tag, _, offset, _ = struct.unpack_from(">4sIII", data, 12 + 16 * index)
            tables[tag] = offset
        struct.pack_into(">H", data, tables[b"hmtx"] + 4 * 5,
                         struct.unpack_from(">H", data, tables[b"hmtx"] + 4 * 5)[0] + 64)
        self.assertTrue(any("glyph 5 advance" in p for p in gsp_fonts.check_proxy(body, bytes(data))))
        lost = copy.deepcopy(body)
        pair = next(iter(gsp_fonts.kerned_glyph_pairs(body)))
        original = lost.kern_value
        lost.kern_value = lambda a, b: 0 if (a, b) == pair else original(a, b)
        self.assertTrue(any(p.startswith("kerning") for p in gsp_fonts.check_proxy(
            lost, (gsp_fonts.PROXY_DIR / "mosaico_body_24.ttf").read_bytes())))
        moved = copy.deepcopy(body)
        gid = moved.glyph_id(ord("A"))
        moved.glyphs[gid] = dataclasses.replace(moved.glyphs[gid], ofs_x=moved.glyphs[gid].ofs_x + 1)
        self.assertTrue(any("box" in p for p in gsp_fonts.check_proxy(
            moved, (gsp_fonts.PROXY_DIR / "mosaico_body_24.ttf").read_bytes())))

    def test_current_fonts_fit_the_gsp_baseline(self) -> None:
        # The active system tiers fit GSP's signed int8 top-bearing field; the
        # retired 180 px clock tier is intentionally no longer part of the store.
        for name in ("mosaico_emphasis_20", "mosaico_body_24", "mosaico_unitNumber_24",
                     "mosaico_title_36", "mosaico_dataValue_64", "mosaico_hudValue_104",
                     "mosaico_wordmark_56"):
            current = font(name)
            self.assertEqual(current.baseline_shift(), 0, name)
            self.assertTrue(all(-128 <= glyph.ofs_y + glyph.box_h <= 127
                                for glyph in current.glyphs[1:]), name)

    @unittest.skipUnless(HAVE_FONTTOOLS, "fontTools is needed to regenerate proxies")
    def test_proxies_regenerate_byte_for_byte(self) -> None:
        for name in ("mosaico_body_24", "mosaico_title_36", "mosaico_wordmark_56",
                     "mosaico_dataValue_64"):
            data = gsp_fonts.build_proxy(font(name))
            self.assertEqual(data, gsp_fonts.build_proxy(font(name)))
            self.assertEqual(data, (gsp_fonts.PROXY_DIR / f"{name}.ttf").read_bytes(), name)


class GspcFormatTests(unittest.TestCase):
    """gspc_format.py: all the tools know of gspc's containers and records."""

    def setUp(self) -> None:
        self.bundle = (FIXTURE / "fixture.gspb").read_bytes()

    def test_containers_round_trip_byte_for_byte(self) -> None:
        parsed = gspc_format.Gspb.parse(self.bundle)
        self.assertEqual(parsed.to_bytes(), self.bundle)
        packs = parsed.font_packs()
        self.assertEqual(len(packs), 3)
        for member in packs:
            self.assertEqual(gspc_format.Gfb.parse(member.data).to_bytes(), member.data)
        corrupt = bytearray(self.bundle)
        corrupt[-1] ^= 1
        with self.assertRaisesRegex(gspc_format.FormatError, "CRC"):
            gspc_format.Gspb.parse(bytes(corrupt))

    def test_a_pack_with_its_own_glyphs_is_itself(self) -> None:
        # with_glyphs() packs the atlas as gspc does: given a pack's own glyphs,
        # records and coverage, it rebuilds the pack gspc wrote.
        for member in gspc_format.Gspb.parse(self.bundle).font_packs():
            gfb = gspc_format.Gfb.parse(member.data)
            glyphs = [(gspc_format.glyph_record(*record[gspc_format.RECORD_METRICS]), gfb.glyph_bitmap(index))
                      for index, record in enumerate(gfb.records)]
            for (record, _), old in zip(glyphs, gfb.records):
                record[gspc_format.RECORD_KEPT] = old[gspc_format.RECORD_KEPT]
            ascent, descent, line_height, _ = gfb.metrics[gspc_format.M_LINE]
            again = gfb.with_glyphs(glyphs, replacement=gfb.replacement, ascent=ascent,
                                    descent=descent, line_height=line_height)
            self.assertEqual([again.glyph_bitmap(i) for i in range(len(glyphs))],
                             [coverage for _, coverage in glyphs])
            self.assertEqual(again.direct, gfb.direct)
            self.assertEqual(again.metrics, gfb.metrics)

    def test_record_limits(self) -> None:
        self.assertTrue(gspc_format.record_fits(gspc_format.glyph_record(255, 255, -128, 127, 0xFFFF)))
        for bad in ((256, 1, 0, 0, 1), (1, 256, 0, 0, 1), (1, 1, -129, 0, 1), (1, 1, 0, 128, 1),
                    (1, 1, 0, 0, 0x10000)):
            self.assertFalse(gspc_format.record_fits(gspc_format.glyph_record(*bad)), bad)

    def test_compiled_fonts_read_the_execution_records(self) -> None:
        compiled = gspc_format.compiled_fonts(FIXTURE / "gen")
        self.assertEqual(len({entry.asset_id for entry in compiled}), 3)
        self.assertTrue(all(entry.record == "fixture.execution.json" for entry in compiled))
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaisesRegex(gspc_format.FormatError, "no gspc"):
                gspc_format.compiled_fonts(Path(directory))


class SubstitutionTests(unittest.TestCase):
    def setUp(self) -> None:
        self.bundle = (FIXTURE / "fixture.gspb").read_bytes()
        self.manifest = gsp_fonts.read_manifest(gsp_fonts.PROXY_MANIFEST)

    def fonts(self) -> dict[int, gsp_fonts.GlyphFont]:
        return gsp_fonts.fonts_from_gen_dir(FIXTURE / "gen", self.manifest)

    def test_packs_map_to_fonts_through_gspcs_records(self) -> None:
        names = {asset: parsed.name for asset, parsed in self.fonts().items()}
        self.assertEqual(sorted(names.values()), ["mosaico_body_24", "mosaico_dataValue_64",
                                                  "mosaico_unitNumber_24"])
        record = json.loads((FIXTURE / "gen" / "fixture.execution.json").read_text())
        with tempfile.TemporaryDirectory() as directory:
            for change, message in ((lambda f: f.update(source="other.ttf"), "not a proxy"),
                                    (lambda f: f.update(size_px=25), "only valid at 24 px")):
                edited = copy.deepcopy(record)
                change(edited["fonts"][0])
                Path(directory, "x.execution.json").write_text(json.dumps(edited))
                with self.assertRaisesRegex(gsp_fonts.FontError, message):
                    gsp_fonts.fonts_from_gen_dir(Path(directory), self.manifest)
            stale = {k: dataclasses.replace(v, source_sha256="0" * 64) for k, v in self.manifest.items()}
            with self.assertRaisesRegex(gsp_fonts.FontError, "changed since"):
                gsp_fonts.fonts_from_gen_dir(FIXTURE / "gen", stale)

    def test_substitution_writes_the_stores_glyphs(self) -> None:
        fonts = self.fonts()
        data, rewritten = gsp_fonts.substitute_bundle(self.bundle, fonts)
        before, after = gspc_format.Gspb.parse(self.bundle), gspc_format.Gspb.parse(data)
        self.assertEqual([(m.kind, m.member_id, m.name_hash) for m in before.members],
                         [(m.kind, m.member_id, m.name_hash) for m in after.members])
        for old, new in zip(before.members, after.members):
            if not old.is_font_pack:
                self.assertEqual(old.data, new.data)
        self.assertEqual(len(rewritten), 3)
        for gfb in rewritten:
            self.assertEqual(gspc_format.Gfb.parse(gfb.to_bytes()).records, gfb.records)
            parsed = fonts[gfb.asset_id]
            shift = parsed.baseline_shift()
            self.assertEqual(gfb.metrics[1:5], [parsed.ascent - shift, -(parsed.base_line + shift),
                                                parsed.line_height, parsed.ascent - shift])
            for index, cps in gfb.glyph_codepoints().items():
                record, coverage = gsp_fonts.store_glyph(parsed, cps[0])
                self.assertEqual(gfb.records[index][3:8], record[3:8])
                self.assertEqual(gfb.glyph_bitmap(index), coverage)
            box, outline = parsed.placeholder()
            self.assertEqual(gfb.records[gfb.replacement][3:8],
                             [box.box_w, box.box_h, 0, parsed.ascent - shift, box.adv])
            self.assertEqual(gfb.glyph_bitmap(gfb.replacement), outline)
        body = next(g for g in rewritten if fonts[g.asset_id].name == "mosaico_body_24")
        # body_24 has '?': it keeps the store's '?', and the placeholder is appended
        # as the replacement that misses (here 'x') point to.
        self.assertEqual(body.replacement, len(body.records) - 1)
        self.assertEqual(body.direct[ord("x") - 0x20], body.replacement)
        self.assertNotEqual(body.direct[ord("?") - 0x20], body.replacement)
        value = next(g for g in rewritten if fonts[g.asset_id].name == "mosaico_dataValue_64")
        self.assertEqual(value.metrics[0], 64)

    def test_substitution_refuses_foreign_or_missing_fonts(self) -> None:
        fonts = self.fonts()
        wrong = dict(fonts)
        body_asset = next(a for a, f in fonts.items() if f.name == "mosaico_body_24")
        wrong[body_asset] = font("mosaico_title_36")
        with self.assertRaisesRegex(gsp_fonts.FontError, "compiled at 24 px"):
            gsp_fonts.substitute_bundle(self.bundle, wrong)
        other = copy.deepcopy(fonts[body_asset])
        gid = other.glyph_id(ord("A"))
        other.glyphs[gid] = dataclasses.replace(other.glyphs[gid], adv_w=other.glyphs[gid].adv_w + 16)
        wrong[body_asset] = other
        with self.assertRaisesRegex(gsp_fonts.FontError, "gspc compiled"):
            gsp_fonts.substitute_bundle(self.bundle, wrong)
        del wrong[body_asset]
        with self.assertRaisesRegex(gsp_fonts.FontError, "without a store font"):
            gsp_fonts.substitute_bundle(self.bundle, wrong)

    def test_cli_writes_the_bundle_and_its_api_sidecar(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            out, sidecar = Path(directory, "out.gspb"), Path(directory, "app.api.json")
            sidecar.write_text(json.dumps({"artifact": {"bytes": 1, "crc32": "0x0", "kind": "bundle"}}))
            with contextlib.redirect_stdout(io.StringIO()) as printed:
                code = gsp_fonts.main(["substitute", str(FIXTURE / "fixture.gspb"), "--gen-dir",
                                    str(FIXTURE / "gen"), "-o", str(out), "--api-json", str(sidecar)])
            self.assertEqual(code, 0)
            data = out.read_bytes()
            self.assertEqual(json.loads(sidecar.read_text())["artifact"],
                             {"bytes": len(data), "crc32": f"0x{zlib.crc32(data):08x}", "kind": "bundle"})
            self.assertIn("mosaico_unitNumber_24", printed.getvalue())


class KernedPairTests(unittest.TestCase):
    def test_pairs_are_the_advances_kerning_moves(self) -> None:
        body = font("mosaico_body_24")
        ascii_ = "".join(chr(cp) for cp in range(0x20, 0x7F))
        found = {(a, b): shift for a, b, shift in gsp_fonts.kerned_pairs(body, ascii_)}
        brute = {(a, b): body.effective_kerning(ord(a), ord(b)) for a in ascii_ for b in ascii_
                 if body.effective_kerning(ord(a), ord(b))}
        self.assertEqual(found, brute)
        self.assertEqual(len(found), 389)

    def test_numbers_and_cjk_never_kern(self) -> None:
        # Decision O2: runtime strings of digits, numeric punctuation and CJK.
        for path in gsp_fonts.tier_fonts():
            parsed = font(path.stem)
            chars = "".join(chr(cp) for cp in parsed.codepoints()
                            if chr(cp) in "0123456789.%+-:·" or cp >= 0x3000)
            self.assertEqual(gsp_fonts.kerned_pairs(parsed, chars), [], path.stem)

    def test_cli_lists_pairs_and_missing_codepoints(self) -> None:
        with contextlib.redirect_stdout(io.StringIO()) as printed:
            code = gsp_fonts.main(["kerned-pairs", str(GLYPHS / "mosaico_body_24.mgf"),
                                   "--charset", "AVT.\N{EURO SIGN}", "--json"])
        self.assertEqual(code, 0)
        result = json.loads(printed.getvalue())
        self.assertIn({"left": "A", "right": "T", "shift": -1}, result["pairs"])
        self.assertIn({"left": "T", "right": ".", "shift": -3}, result["pairs"])
        self.assertNotIn("V", [pair["right"] for pair in result["pairs"] if pair["left"] == "A"])
        self.assertEqual(result["missing"], ["U+20AC"])


def system_strings() -> dict[tuple[str, str], str]:
    """Use each scene's own font. Only runtime values need test data."""
    minutes = (1, 5, 10, 15, 30)
    percents = [f"{n}%" for n in range(101)]
    triples = [f"{n:02d}" * 3 for n in range(100)]  # Every adjacent digit pair.
    dynamic = {
        "status_time": [f"{h:02d}:{m:02d}" for h in range(24) for m in range(60)] + ["--:--"],
        "status_name": ["主页", "Home"],
        "hud_number": [str(n) for n in range(101)],
        "panel_set_sleep_zh": [f"{n} 分钟" for n in minutes],
        "panel_set_sleep_en": [f"{n} min" for n in minutes],
        "panel_set_brightness": percents[10:],
        "panel_brightness_value": percents[10:],
        "panel_set_volume": percents[1:],
        "panel_volume_value": percents,
        "charging_percent": percents + ["--"],
        "activation_code": triples,
        "pairing_code_head": [code[:3] for code in triples],
        "pairing_code_tail": [code[3:] for code in triples],
    }
    strings = {}
    for path in sorted((ROOT / "components/mosaico_core/ui/fragments").glob("*.json")):
        for obj in json.loads(path.read_text(encoding="utf-8"))["objects"]:
            tier = obj.get("font")
            if not tier or tier == "mosaico_conversation_24":
                continue
            name = obj.get("name") or obj.get("bind") or path.stem
            for text in [obj.get("text"), *dynamic.pop(name, ())]:
                if text:
                    strings[tier, text] = name
    if dynamic:
        raise ValueError(f"removed or renamed scene labels: {sorted(dynamic)}")
    return strings


class OverlapTests(unittest.TestCase):
    """Where two glyphs' partial edges meet, LVGL and GSP both blend twice."""

    def test_blend_model_bounds(self) -> None:
        levels = [17 * k for k in range(1, 16)]
        single = [gsp_fonts.blend_worst((a,)) for a in levels]
        self.assertEqual(tuple(max(w[c] for w in single) for c in range(3)), (1, 2, 1))
        double = {(a, b): gsp_fonts.blend_worst((a, b)) for a in levels for b in levels}
        self.assertEqual(tuple(max(w[c] for w in double.values()) for c in range(3)), (2, 3, 2))
        # A fully covered layer puts the text colour itself on the pixel: exact.
        for a in levels:
            self.assertEqual(double[(255, a)], (0, 0, 0))
            self.assertEqual(double[(a, 255)], (0, 0, 0))
        self.assertEqual(double[(51, 17)], (2, 3, 2))    # current small/body kerning pair
        self.assertEqual(double[(102, 119)], (2, 2, 2))  # emphasis_20 "ff" in "Off"

    def test_blend_model_matches_the_gates(self) -> None:
        # The gate's numpy models equal the overlap check's tables, the reference's
        # blend and GSP's, pixel for pixel.
        for alpha in (17, 85, 136, 238):
            for bits, shift, mask in ((5, 11, 31), (6, 5, 63)):
                reference, gsp = gsp_fonts._blend_tables(bits, alpha)
                for f in range(0, mask + 1, 3):
                    bg = np.array([b << shift for b in range(mask + 1)], np.uint16)
                    a = np.full(mask + 1, alpha)
                    ours = (grid.reference_blend(f << shift, bg, a) >> shift) & mask
                    theirs = (grid.gsp_blend(f << shift, bg, a) >> shift) & mask
                    self.assertEqual(ours.tolist(), reference[f])
                    self.assertEqual(theirs.tolist(), gsp[f])

    def test_pairs_beyond_the_rule(self) -> None:
        emphasis = font("mosaico_emphasis_20")
        self.assertEqual(gsp_fonts.overlaps_beyond(emphasis, "Kz"), [("Kz", (2, 3, 2))])
        self.assertEqual(gsp_fonts.glyph_overlaps(emphasis, "Off"), {(1, 2): (2, 2, 2)})
        self.assertEqual(gsp_fonts.overlaps_beyond(emphasis, "Off\nKz"), [("Kz", (2, 3, 2))])
        self.assertEqual(gsp_fonts.overlaps_beyond(emphasis, "Offline"), [])
        pairs = gsp_fonts.overlap_pairs(emphasis)
        names = {(emphasis.glyph_id(ord(p[0])), emphasis.glyph_id(ord(p[1]))): p
                 for p in ("Kz", "TX", "YX")}
        self.assertEqual(len(pairs), 30)
        self.assertEqual({pair for pair, worst in pairs.items() if max(worst) > 2}, set(names))
        # (overlapping pairs, pairs beyond 2 levels), as the numpy analysis found.
        for name, counts in (("mosaico_body_24", (12, 1)), ("mosaico_title_36", (11, 1)),
                             ("mosaico_dataValue_64", (0, 0)), ("mosaico_hudValue_104", (0, 0))):
            found = gsp_fonts.overlap_pairs(font(name))
            self.assertEqual((len(found), sum(max(w) > 2 for w in found.values())), counts, name)

    def test_ui_strings_hold_no_pair_beyond_the_rule(self) -> None:
        strings = system_strings()
        legal = set()
        for (tier, text), label in strings.items():
            parsed = font(tier)
            self.assertEqual(gsp_fonts.overlaps_beyond(parsed, text), [],
                             f"{label} ({tier}): {text!r}")
            legal |= {(tier, text[i] + text[j]) for i, j in gsp_fonts.glyph_overlaps(parsed, text)}
        self.assertGreater(len(strings), 2000)
        # Overlaps within the rule do occur in the UI, so the check is not vacuous.
        self.assertEqual(legal, {("mosaico_body_24", "tt"), ("mosaico_emphasis_20", "ff"),
                                 ("mosaico_emphasis_20", "ft")})

    def test_cli_checks_text(self) -> None:
        path = str(GLYPHS / "mosaico_emphasis_20.mgf")
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(gsp_fonts.main(["overlap-pairs", path, "--text", "Offline"]), 0)
            self.assertEqual(gsp_fonts.main(["overlap-pairs", path, "--text", "Kz"]), 1)
        with contextlib.redirect_stdout(io.StringIO()) as printed:
            self.assertEqual(gsp_fonts.main(["overlap-pairs", path, "--charset", "KXYz", "--json"]), 0)
        self.assertEqual({p["pair"]: p["beyond"] for p in json.loads(printed.getvalue())["pairs"]},
                         {"Kz": True, "YX": True, "YY": False})


class GridTests(unittest.TestCase):
    def test_plan_covers_every_glyph_and_kerned_pair(self) -> None:
        body = font("mosaico_body_24")
        frames = grid.plan_font(body)
        static = [label.text for f in frames if f.kind == "static" for label in f.labels]
        runtime = [label for f in frames if f.kind == "runtime" for label in f.labels]
        everything = {chr(cp) for cp in body.codepoints()}
        self.assertEqual(set("".join(static)), everything)
        # The runtime grid opens with LVGL's placeholder between two glyphs.
        self.assertEqual(runtime[0].text[1], grid.MISSING)
        self.assertEqual(sorted("".join(label.text for label in runtime[1:])), sorted(everything))
        runtime = runtime[1:]
        adjacent = {(text[i], text[i + 1]) for text in static for i in range(len(text) - 1)}
        banned = grid.banned_pairs(body)
        self.assertEqual(len(banned), 1)  # "tx", kerned
        for a, b, _ in gsp_fonts.kerned_pairs(body, "".join(sorted(everything))):
            if (body.glyph_id(ord(a)), body.glyph_id(ord(b))) in banned:
                self.assertNotIn((a, b), adjacent)
            else:
                self.assertIn((a, b), adjacent)
        for label in runtime:
            self.assertLessEqual(len(label.text.encode()), grid.RUNTIME_TEXT_BYTES)
            kerned = {a + b for a, b, _ in gsp_fonts.kerned_pairs(body, label.text)}
            pairs = {label.text[i:i + 2] for i in range(len(label.text) - 1)}
            self.assertEqual(kerned & pairs, set(), label.text)
        for f in frames:
            for label in f.labels:
                self.assertEqual(gsp_fonts.overlaps_beyond(body, label.text), [], label.text)
        for f in frames:
            for label in f.labels:
                pen, left, right = grid.layout(body, label.text)
                self.assertGreaterEqual(left, 0)
                self.assertLessEqual(label.x + max(pen, right), grid.WIDTH - grid.MARGIN)
                self.assertLessEqual(label.y + label.h, grid.HEIGHT)

    def test_blend_models(self) -> None:
        white, black = np.array([0xFFFF], np.uint16), np.array([0x0000], np.uint16)
        half = np.array([128])
        # GSP: 8-bit 128 -> 16/32/16; the reference: 16 of 32 steps, floored -> 15/31/15
        # both ways (mosaico_opa_lvgl_mix, which opa_parity holds to LVGL's).
        self.assertEqual(int(grid.gsp_blend(0xFFFF, black, half)[0]), (16 << 11) | (32 << 5) | 16)
        self.assertEqual(int(grid.reference_blend(0xFFFF, black, half)[0]), (15 << 11) | (31 << 5) | 15)
        self.assertEqual(int(grid.reference_blend(0x0000, white, half)[0]), (15 << 11) | (31 << 5) | 15)
        self.assertEqual(int(grid.gsp_blend(0x0000, white, half)[0]), (15 << 11) | (31 << 5) | 15)
        for blend in (grid.gsp_blend, grid.reference_blend):
            self.assertEqual(int(blend(0x1234, black, np.array([255]))[0]), 0x1234)

    def test_comparison_classes(self) -> None:
        shape = (grid.HEIGHT, grid.WIDTH)
        cover = np.zeros(shape, np.uint8)
        cover[0, 1], cover[0, 2], cover[0, 3] = grid.COVER_FULL, grid.COVER_PARTIAL, grid.COVER_OVERLAP
        reference = np.zeros(shape, np.uint16)
        gsp = reference.copy()
        gsp[0, 2] = (1 << 11) | (2 << 5) | 1        # partial within 1/2/1
        result = grid.compare(gsp, gsp, reference, cover)
        self.assertEqual((result["exact_violations"], result["partial_violations"]), (0, 0))
        gsp[0, 3] = (2 << 11) | (2 << 5) | 2        # overlap: beyond 1/2/1, within 2 levels
        result = grid.compare(gsp, gsp, reference, cover)
        self.assertEqual((result["overlap_beyond_single"], result["overlap_violations"]), (1, 0))
        gsp[0, 0] = 1                                # background
        gsp[0, 1] = 1                                # full coverage
        gsp[0, 3] = (2 << 11) | (3 << 5) | 2        # overlap beyond the parity rule
        result = grid.compare(gsp, reference, reference, cover)
        self.assertEqual(result["emulation_pixels"], 4)
        self.assertEqual(result["exact_violations"], 2)
        self.assertEqual((result["overlap_beyond_single"], result["overlap_violations"]), (1, 1))
        wider = grid.compare(gsp, reference, reference, cover, np.array((2, 3, 2)))
        self.assertEqual(wider["overlap_violations"], 0)

    def test_cover_classes_follow_the_layers(self) -> None:
        # Two 'l' one pixel apart: a fully covered layer makes a pixel exact whichever
        # layer comes first; two partial layers and no full one make an overlap.
        body = font("mosaico_body_24")
        labels = [grid.Label(body.name, x, 0, 40, body.line_height, 0xFFFF, "l") for x in (0, 1)]
        _, cover = grid.emulate(grid.Frame("f", body.name, "static", [], labels), {body.name: body})
        dsc = body.glyph_dsc(ord("l"))
        alpha = np.frombuffer(body.coverage(dsc.glyph_id), np.uint8).reshape(dsc.box_h, dsc.box_w)
        layers = np.zeros((2, grid.HEIGHT, grid.WIDTH), np.int32)
        top = body.ascent - dsc.box_h - dsc.ofs_y
        for index, x in enumerate((0, 1)):
            layers[index, top:top + dsc.box_h, x + dsc.ofs_x:x + dsc.ofs_x + dsc.box_w] = alpha
        full = (layers == 255).any(axis=0)
        partial = ((layers > 0) & (layers < 255)).sum(axis=0)
        expected = np.where(full, grid.COVER_FULL, np.where(
            partial >= 2, grid.COVER_OVERLAP,
            np.where(partial == 1, grid.COVER_PARTIAL, grid.COVER_BG)))
        self.assertTrue(np.array_equal(cover, expected))
        self.assertTrue((full & (partial > 0)).any())
        self.assertTrue((expected == grid.COVER_OVERLAP).any())

    def test_pack_checks_fail_loudly(self) -> None:
        manifest = gsp_fonts.read_manifest(gsp_fonts.PROXY_MANIFEST)
        fonts = gsp_fonts.fonts_from_gen_dir(FIXTURE / "gen", manifest)
        _, packs = gsp_fonts.substitute_bundle((FIXTURE / "fixture.gspb").read_bytes(), fonts)
        packs = {gfb.asset_id: gfb for gfb in packs}
        record = {"execution": json.loads((FIXTURE / "gen" / "fixture.execution.json").read_text())}
        proxies = {entry.name: entry.proxy for entry in manifest.values()}
        named = {parsed.name: parsed for parsed in fonts.values()}
        label = grid.Label("mosaico_body_24", 0, 0, 100, 28, 0xFFFF, "AV")
        frame = grid.Frame("f", "mosaico_body_24", "static", [], [label])
        grid.check_packs([frame], [record], proxies, packs, named)
        label.text = "AW"
        with self.assertRaisesRegex(grid.GateError, "atlas lacks U\\+0057"):
            grid.check_packs([frame], [record], proxies, packs, named)
        # At runtime, a codepoint the LVGL font lacks is its placeholder box,
        # which the pack's replacement glyph draws; one it has must be packed.
        label.bind, label.text = "t0", "1" + grid.MISSING + "2"
        grid.check_packs([frame], [record], proxies, packs, named)
        label.text = "13"
        with self.assertRaisesRegex(grid.GateError, "atlas lacks U\\+0033"):
            grid.check_packs([frame], [record], proxies, packs, named)
        label.bind = None
        label.font, label.text = "mosaico_title_36", "A"
        with self.assertRaisesRegex(grid.GateError, "not compiled"):
            grid.check_packs([frame], [record], proxies, packs, named)
        label.font = "mosaico_body_24"
        body_asset = next(a for a, f in fonts.items() if f.name == "mosaico_body_24")
        with self.assertRaisesRegex(grid.GateError, "missing from the bundle"):
            grid.check_packs([frame], [record], proxies,
                             {a: p for a, p in packs.items() if a != body_asset}, named)

    def test_gspc_diagnostics_fail_except_the_added_question_mark(self) -> None:
        def run(diagnostics, code=0):
            result = mock.Mock(returncode=code, stderr="gspc: done\n" + json.dumps(diagnostics))
            with mock.patch.object(grid.subprocess, "run", return_value=result):
                grid.run_gspc(Path("gspc"), [], Path("b"), Path("g"))

        run([{"code": "GSPC-RS-FONT-MISSING",
              "message": "font x.ttf @24px is missing 1 codepoint(s): U+003F"}])
        with self.assertRaisesRegex(grid.GateError, "TEXT-MISSING"):
            run([{"code": "GSPC-RS-TEXT-MISSING", "message": "x.ttf @24px: missing U+0031"}])
        with self.assertRaisesRegex(grid.GateError, "gspc failed"):
            run([{"code": "GSPC-RS-BUNDLE-FONT-LIMIT", "message": "limit"}], code=2)

    def test_runtime_text_waits_for_deferred_scene_activation(self) -> None:
        class DeferredSimulator:
            def __init__(self):
                self.current = None
                self.pending = None
                self.text = {}
                self.closed = False

            def call(self, method, params=None):
                if method == "capabilities":
                    return {"scene_count": 2}
                if method == "goto_scene":
                    self.pending = params["scene"]
                elif method == "wait":
                    if params["frames"] > 0 and self.pending is not None:
                        self.current, self.pending = self.pending, None
                elif method == "set_text":
                    # The simulator acknowledges queued gotos before the next
                    # frame; bind ids are local to whichever scene is active.
                    if self.pending is not None or self.current is None:
                        raise AssertionError("runtime text written before scene activation")
                    self.text[self.current, params["bind_id"]] = params["text"]
                    return {"result_code": 0}
                else:
                    raise AssertionError(method)

            def screenshot(self, path):
                return np.full((grid.HEIGHT, grid.WIDTH), self.current, np.uint16)

            def close(self):
                self.closed = True

        simulator = DeferredSimulator()
        frames = [grid.Frame(f"frame_{index}", "test", "runtime", labels=[
            grid.Label("test", 0, 0, 40, 30, 0xffff, text, "t0")])
                  for index, text in enumerate(("first", "second"))]
        records = [{"api": {"scenes": [{"binds": [{"name": "t0", "bind_id": 0}]}]}}] * 2
        with tempfile.TemporaryDirectory() as directory, \
             mock.patch.object(grid, "Simulator", return_value=simulator):
            images = grid.render_gsp(Path("sim"), Path("bundle"), frames, records, Path(directory))
        self.assertEqual(simulator.text, {(0, 0): "first", (1, 0): "second"})
        self.assertTrue(simulator.closed)
        self.assertEqual(int(images["frame_0"][0, 0]), 0)
        self.assertEqual(int(images["frame_1"][0, 0]), 1)


class GlyphStoreTests(unittest.TestCase):
    """Every glyph and icon mask a GSP bundle build draws comes from the glyph store
    (FONT-SOURCE.md, "The glyph store"), and the store reads back what was written."""

    def test_the_bundle_build_reads_only_the_store(self) -> None:
        manifest = gsp_fonts.read_manifest()
        named = set()
        for entry in manifest.values():
            for path in (entry.source, entry.fallback):
                if path is not None:
                    self.assertEqual((path.parent, path.suffix), (gsp_fonts.GLYPH_DIR, ".mgf"),
                                     entry.name)
                    named.add(path.name)
        # Seven system tiers and the conversation font; nothing else is in the store.
        self.assertEqual(sorted(named), sorted(path.name for path in GLYPHS.iterdir()))
        self.assertEqual(len(named), 8)
        self.assertEqual([path.name for path in gsp_fonts.tier_fonts()],
                         [f"{Path(t['output']).stem}.mgf" for t in json.loads(
                             (GLYPHS.parent / "font_manifest.json").read_text(encoding="utf-8"))["tiers"]])
        masks = icon_font.MASK_SOURCES[0]
        icons = json.loads((icon_font.OUT_DIR / icon_font.MANIFEST_NAME).read_text(encoding="utf-8"))
        self.assertEqual(sorted(icons["icons"]), sorted(path.stem for path in masks.glob("*.pgm")))
        for name, entry in icons["icons"].items():
            self.assertEqual(entry["source"], f"components/mosaico_core/assets/icons/masks/{name}.pgm")

    def test_store_files_read_back_byte_for_byte(self) -> None:
        for path in sorted(GLYPHS.glob("*.mgf")):
            data = path.read_bytes()
            self.assertEqual(glyph_store.encode_font(glyph_store.decode_font(data, path.name)), data,
                             path.name)
        for path in sorted(icon_font.MASK_SOURCES[0].glob("*.pgm")):
            data = path.read_bytes()
            self.assertEqual(glyph_store.encode_mask(*glyph_store.decode_mask(data, path.name)), data,
                             path.name)

    def test_the_store_refuses_what_the_format_does_not_allow(self) -> None:
        data = (GLYPHS / "mosaico_unitNumber_24.mgf").read_bytes()
        stored = glyph_store.decode_font(data)
        padded, offset = None, 4
        while offset < len(data):  # the first chunk with padding: set its first pad byte
            length = struct.unpack_from("<I", data, offset + 4)[0]
            if length % 4 and padded is None:
                pad = offset + 8 + length
                padded = data[:pad] + b"\x01" + data[pad + 1:]
            offset += 8 + length + (-length % 4)
        self.assertIsNotNone(padded)
        cases = {
            "not a glyph store": b"MGF0" + data[4:],
            "unexpected chunk": data[:4] + b"XXXX" + data[8:],
            "runs past": data[:-8],
            "padded with zeros": padded,
        }
        for message, damaged in cases.items():
            with self.assertRaisesRegex(glyph_store.StoreError, message):
                glyph_store.decode_font(damaged)
        broken = copy.deepcopy(stored)
        broken.cmap[0x41] = len(broken.glyphs)
        with self.assertRaisesRegex(glyph_store.StoreError, "past the glyphs"):
            glyph_store.encode_font(broken)
        with self.assertRaisesRegex(glyph_store.StoreError, "not an 8-bit binary PGM"):
            glyph_store.decode_mask(b"P5\n2 2\n15\n\0\0\0\0")
        with self.assertRaisesRegex(glyph_store.StoreError, "bytes for"):
            glyph_store.decode_mask(b"P5\n2 2\n255\n\0\0\0")

    def test_the_store_is_documented(self) -> None:
        text = (ROOT / "components" / "mosaico_fonts" / "FONT-SOURCE.md").read_text(encoding="utf-8")
        section = text[text.index("## Glyph store and proxy fonts"):]
        section = section[: section.index("\n## ")]
        for needed in ("glyphs/", ".mgf", "components/mosaico_core/assets/icons/masks/", "font_import.py",
                       "glyph_store.py"):
            self.assertIn(needed, section)


if __name__ == "__main__":
    unittest.main()
