#!/usr/bin/env python3
"""Tests of the GSP port's icon font.

components/mosaico_fonts/tools/icon_font.py: the masks of the glyph store and
their check against the icon manifest, the icon font's glyphs, codepoints and metrics, the
placement rule, the committed proxy and manifest, the substitution of an icon
pack; and the pure parts of tools/gsp_icon_grid.py. The gspc and simulator runs
are the gate itself (the fast test icon_grid_quick); fades are
sim/test_icon_fade.c (icon_fade_parity).
"""

from __future__ import annotations

import contextlib
import copy
import dataclasses
import io
import hashlib
import json
import re
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "components" / "mosaico_fonts" / "tools"))
sys.path.insert(0, str(ROOT / "tools"))

import glyph_store  # noqa: E402
import gsp_font_grid as grid  # noqa: E402
import gsp_fonts  # noqa: E402
import gspc_format  # noqa: E402
import gsp_icon_grid as icon_grid  # noqa: E402
import icon_font  # noqa: E402

try:
    import fontTools  # noqa: F401
    HAVE_FONTTOOLS = True
except ImportError:
    HAVE_FONTTOOLS = False

_ICONS: list[icon_font.IconSet] = []


def icons() -> icon_font.IconSet:
    if not _ICONS:
        _ICONS.append(icon_font.build_icon_set(icon_font.read_masks()))
    return _ICONS[0]


def synthetic_mask(name: str, width: int, height: int, ink=(1, 1, 2, 2)) -> icon_font.IconMask:
    stride = (width + 3) // 4 * 4
    pixels = bytearray(stride * height)
    x, y, w, h = ink
    for row in range(y, y + h):
        for column in range(x, x + w):
            pixels[row * stride + column] = 17 * ((row + column) % 15 + 1)
    return icon_font.IconMask(name, width, height, stride, bytes(pixels), Path(f"{name}.pgm"))


def gsp_draw_position(icon_set: icon_font.IconSet, name: str, box) -> tuple[int, int]:
    """Where GSP draws the glyph's box for a left-aligned label `box` (x, y, w, h):
    the line top at y + floor((h - line_height) / 2), measured in the GSP 1.4.0
    simulator; the glyph at the pen plus its bearing and below the line top by
    ascent - (top above the baseline)."""
    x, y, _, h = box
    glyph = icon_set.font.glyphs[icon_set.codepoints[name] - icon_font.FIRST_CODEPOINT + 1]
    line_top = y + (h - icon_set.line_height) // 2
    return x + glyph.ofs_x, line_top + icon_set.font.ascent - (glyph.ofs_y + glyph.box_h)


class MaskTests(unittest.TestCase):
    def test_masks_are_the_icon_manifests(self) -> None:
        masks = icon_font.read_masks()
        manifest = json.loads(icon_font.ICON_MANIFEST.read_text(encoding="utf-8"))["assets"]
        self.assertEqual([m.name for m in masks], [a["name"] for a in manifest])
        self.assertEqual(len(masks), 33)
        for mask, asset in zip(masks, manifest):
            self.assertEqual((mask.width, mask.height, mask.stride, mask.sha256),
                             (asset["size"], asset["size"], asset["stride"], asset["sha256"]))
            # Row padding holds no coverage, so the stride never shows.
            for row in range(mask.height):
                self.assertFalse(any(mask.pixels[row * mask.stride + mask.width:(row + 1) * mask.stride]))
        self.assertEqual({(m.width, m.stride) for m in masks if m.stride != m.width},
                         {(26, 28), (34, 36), (22, 24)})
        self.assertEqual(sorted({m.height for m in masks}), [16, 22, 26, 28, 32, 34, 60, 72])

    def test_the_ui_draws_every_mask(self) -> None:
        # The system scene draws 32 masks. battery_28 has no caller (the status
        # bar uses battery_32), so it remains only as a product-facing fallback;
        # gspc packs only the glyphs a scene uses.
        names = {mask.name for mask in icons().masks}
        drawn = set()
        for fragment in (ROOT / "components/mosaico_core/ui").rglob("*.json"):
            drawn |= set(re.findall(r'"icon":\s*"(\w+)"', fragment.read_text(encoding="utf-8")))
        kept = {"mosaico_icon_battery_28"}
        self.assertEqual(len(drawn), 32)
        self.assertEqual(drawn | kept, names)
        self.assertFalse(drawn & kept)

    def test_the_reader_refuses_what_it_cannot_prove(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory, "icon_a.pgm")
            path.write_bytes(glyph_store.encode_mask(2, 2, bytes([0, 255, 17, 34])))
            name, width, height, pixels = icon_font.read_mask_file(path)
            self.assertEqual((name, width, height, pixels), ("icon_a", 2, 2, bytes([0, 255, 17, 34])))
            cases = {
                "not an 8-bit binary PGM": b"P2\n2 2\n255\n0 0 0 0",
                "bytes for 2x2": b"P5\n2 2\n255\n\0\0\0",
                "at most 255 px": glyph_store.encode_mask(256, 1, bytes(256)),
            }
            for message, data in cases.items():
                path.write_bytes(data)
                with self.assertRaisesRegex(icon_font.IconError, message):
                    icon_font.read_mask_file(path)

    def test_masks_must_match_the_icon_manifest(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory, "masks")
            source.mkdir()
            (source / "icon_a.pgm").write_bytes(glyph_store.encode_mask(2, 2, bytes([0, 255, 17, 34])))
            pixels = bytes([0, 255, 0, 0, 17, 34, 0, 0])   # padded to the stride
            entry = {"name": "icon_a", "size": 2, "stride": 4, "bytes": 8,
                     "sha256": hashlib.sha256(pixels).hexdigest()}
            manifest = Path(directory, "manifest.json")
            manifest.write_text(json.dumps({"assets": [entry]}), encoding="utf-8")
            masks = icon_font.read_masks([source], manifest)
            self.assertEqual((len(masks), masks[0].pixels, masks[0].ink_box()), (1, pixels, (0, 0, 2, 2)))
            for change, message in ((dict(sha256="0" * 64), "differ from"), (dict(name="icon_b"), "no mask source"),
                                    (dict(stride=1), "narrower")):
                manifest.write_text(json.dumps({"assets": [{**entry, **change}]}), encoding="utf-8")
                with self.assertRaisesRegex(icon_font.IconError, message):
                    icon_font.read_masks([source], manifest)


class FontTests(unittest.TestCase):
    def test_every_mask_is_a_glyph_with_its_coverage(self) -> None:
        icon_set = icons()
        font = icon_set.font
        self.assertEqual((font.bpp, font.size_px, font.line_height, font.base_line), (8, 72, 72, 0))
        self.assertEqual(font.codepoints(), {icon_font.FIRST_CODEPOINT + i: i + 1
                                             for i in range(len(icon_set.masks))})
        for index, mask in enumerate(icon_set.masks):
            codepoint = icon_set.codepoints[mask.name]
            self.assertEqual(codepoint, 0xE000 + index)
            self.assertFalse(gsp_fonts.is_marker(codepoint))
            dsc = font.glyph_dsc(codepoint)
            self.assertEqual((dsc.adv, dsc.glyph_id), (mask.width, index + 1))
            # The glyph, placed as a label places it, is the whole mask: its ink
            # box with the mask's coverage values, and nothing outside it.
            image = np.zeros((mask.height, mask.width), np.uint8)
            left, top = dsc.ofs_x, icon_font.glyph_offset(font.line_height, mask.height)
            top = font.ascent - dsc.box_h - dsc.ofs_y - top
            image[top:top + dsc.box_h, left:left + dsc.box_w] = np.frombuffer(
                font.coverage(dsc.glyph_id), np.uint8).reshape(dsc.box_h, dsc.box_w)
            self.assertEqual(image.tobytes(), mask.coverage(), mask.name)
            self.assertEqual(icon_set.name_of(codepoint), mask.name)
        # All icons share one pack; the atlas holds only the ink boxes.
        self.assertEqual(len(font.bitmap), sum(m.ink_box()[2] * m.ink_box()[3] for m in icon_set.masks))
        self.assertLess(len(font.bitmap), sum(m.width * m.height for m in icon_set.masks))

    def test_placement_rule(self) -> None:
        # A label whose box is the image's box draws the ink where the image has it,
        # for every mask of the font and for masks of every height and parity.
        icon_set = icons()
        for mask in icon_set.masks:
            for x, y in ((0, 0), (5, 7), (100, 333)):
                box = icon_set.label_box(mask.name, x, y)
                self.assertEqual(box, (x, y, mask.width, mask.height))
                ink_x, ink_y, _, _ = mask.ink_box()
                self.assertEqual(gsp_draw_position(icon_set, mask.name, box), (x + ink_x, y + ink_y))
        for tallest in (104, 105):
            masks = [synthetic_mask(f"m{h}", 8, h, (1, 1, 2, h - 2)) for h in range(3, tallest + 1)]
            masks.append(synthetic_mask("tall", 8, tallest))
            synthetic = icon_font.build_icon_set(masks)
            self.assertEqual(synthetic.line_height, tallest)
            for mask in masks:
                box = synthetic.label_box(mask.name, 10, 20)
                self.assertEqual(gsp_draw_position(synthetic, mask.name, box), (11, 21), mask.name)
        # The measured rule itself: for h - line_height = -79 GSP puts the line 40 px up.
        self.assertEqual(icon_font.glyph_offset(104, 25), 40)
        self.assertEqual(icon_font.glyph_offset(104, 26), 39)
        self.assertEqual(icon_font.glyph_offset(104, 104), 0)

    def test_the_font_fits_a_gfb(self) -> None:
        font = icons().font
        for glyph in font.glyphs[1:]:
            self.assertLessEqual(max(glyph.box_w, glyph.box_h), 255)
            self.assertLessEqual(glyph.ofs_y + glyph.box_h, 127)
            self.assertGreaterEqual(glyph.ofs_y, -128)
        self.assertEqual(font.baseline_shift(), 0)
        name = "mosaico_icon_moon_28"
        record, coverage = gsp_fonts.store_glyph(font, icons().codepoints[name])
        mask = icons().mask(name)
        self.assertEqual(coverage, mask.ink())
        ink_x, ink_y, ink_w, ink_h = mask.ink_box()
        expected_top = icons().font.ascent - icon_font.glyph_offset(
            icons().font.line_height, mask.height
        ) - ink_y
        self.assertEqual(record[3:8], [ink_w, ink_h, ink_x, expected_top, mask.width])
        with self.assertRaisesRegex(icon_font.IconError, "Private Use Area"):
            icon_font.build_icon_set(icons().masks, first=0xF8FF - 10)
        empty = icon_font.build_icon_set([synthetic_mask("blank", 4, 4, (0, 0, 0, 0))])
        self.assertEqual(empty.font.glyph_dsc(0xE000).box_w, 0)

    def test_committed_proxy_and_manifest(self) -> None:
        self.assertEqual(icon_font.proxy(check=True), [])
        committed, proxy = icon_font.load_committed()
        self.assertEqual(committed.codepoints, icons().codepoints)
        manifest = json.loads((icon_font.OUT_DIR / icon_font.MANIFEST_NAME).read_text(encoding="utf-8"))
        self.assertEqual(manifest["font"]["proxySha256"], hashlib.sha256(proxy.read_bytes()).hexdigest())
        for mask in icons().masks:
            entry = manifest["icons"][mask.name]
            self.assertEqual(entry["codepoint"], f"U+{icons().codepoints[mask.name]:04X}")
            self.assertEqual(bytes.fromhex(entry["utf8"]).decode(), icons().text(mask.name))
            self.assertEqual((entry["width"], entry["height"], entry["sha256"], entry["ink"]),
                             (mask.width, mask.height, mask.sha256, list(mask.ink_box())))
            self.assertTrue((ROOT / entry["source"]).samefile(mask.source))

    def test_check_catches_a_stale_proxy_or_manifest(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory, "icons")
            shutil.copytree(icon_font.OUT_DIR, out)
            self.assertEqual(icon_font.proxy(out, check=True), [])
            manifest = out / icon_font.MANIFEST_NAME
            text = manifest.read_text(encoding="utf-8")
            manifest.write_text(text.replace('"U+E001"', '"U+E041"'), encoding="utf-8")
            self.assertTrue(any("regenerate" in p for p in icon_font.proxy(out, check=True)))
            with self.assertRaisesRegex(icon_font.IconError, "codepoints"):
                icon_font.load_committed(out)
            manifest.write_text(text, encoding="utf-8")
            Path(out, "stray.ttf").write_bytes(b"")
            self.assertTrue(any("stray.ttf" in p for p in icon_font.proxy(out, check=True)))
        # The stdlib check reads the proxy's boxes back: a glyph one pixel off fails.
        moved = copy.deepcopy(icons())
        glyph = moved.font.glyphs[1]
        moved.font.glyphs[1] = dataclasses.replace(glyph, ofs_y=glyph.ofs_y + 1)
        problems = gsp_fonts.check_proxy(moved.font, (icon_font.OUT_DIR / icon_font.PROXY_NAME).read_bytes())
        self.assertTrue(any("glyph 1 box" in p for p in problems), problems)

    @unittest.skipUnless(HAVE_FONTTOOLS, "fontTools is needed to regenerate the proxy")
    def test_proxy_regenerates_byte_for_byte(self) -> None:
        self.assertEqual(icon_font.proxy(verify=True), [])


class SubstitutionTests(unittest.TestCase):
    def test_an_icon_pack_takes_the_masks(self) -> None:
        # A pack as gspc compiles it from the proxy: the store's records (atlas
        # positions aside) and gspc's own replacement glyph, for five icons.
        icon_set = icons()
        font = icon_set.font
        chosen = ["mosaico_icon_wifi_26", "mosaico_icon_power_16", "mosaico_icon_check_22",
                  "mosaico_icon_up_60", "mosaico_icon_moon_28"]
        records = [gspc_format.glyph_record(10, 20, 0, 20, 12)]  # gspc's '?' box, the replacement
        extended = []
        for name in chosen:
            record, _ = gsp_fonts.store_glyph(font, icon_set.codepoints[name])
            extended.append((icon_set.codepoints[name], len(records)))
            records.append(record)
        gfb = gspc_format.Gfb(gspc_format.GFB_VERSION, 0, 0x1234, 0,
                              [72, 72, 0, 72, 72, 0, 1, len(records), 0, 0, 0, 0], records,
                              [0] * gspc_format.ASCII_DIRECT, extended, [(64, 1, bytes(64))], {})
        gfb.direct[0x3F - 0x20] = 0
        gfb = gspc_format.Gfb.parse(gfb.to_bytes())
        new = gsp_fonts.substitute_gfb(gfb, font)
        self.assertEqual(gspc_format.Gfb.parse(new.to_bytes()).records, new.records)
        for (codepoint, index), name in zip(extended, chosen):
            self.assertEqual(new.glyph_bitmap(index), icon_set.mask(name).ink(), name)
        # No '?' in the icon font: gspc's replacement becomes the placeholder box.
        box, outline = font.placeholder()
        self.assertEqual(new.glyph_bitmap(new.replacement), outline)
        wrong = copy.deepcopy(records)
        wrong[1][5] += 1
        gfb.records = wrong
        with self.assertRaisesRegex(gsp_fonts.FontError, "gspc compiled"):
            gsp_fonts.substitute_gfb(gfb, font)

    def test_bundle_fonts_map_text_and_icon_packs(self) -> None:
        icon_set, proxy = icon_font.load_committed()
        text_proxy = next(iter(gsp_fonts.read_manifest(gsp_fonts.PROXY_MANIFEST).values()))
        text_font = gsp_fonts.load_source(text_proxy)
        with tempfile.TemporaryDirectory() as directory:
            record = {"fonts": [
                {"asset_id": "0x00000001", "source": str(proxy), "size_px": 72,
                 "charset": "?", "glyph_count": 3},
                {"asset_id": "0x00000002", "source": str(text_proxy.proxy), "size_px": text_font.size_px,
                 "charset": "12?", "glyph_count": 3}]}
            Path(directory, "s.execution.json").write_text(json.dumps(record), encoding="utf-8")
            fonts = icon_font.bundle_fonts(Path(directory), icon_set, proxy)
            self.assertEqual({asset: font.name for asset, font in fonts.items()},
                             {1: icon_font.FONT_NAME, 2: text_proxy.name})
            record["fonts"][0]["size_px"] = 28
            Path(directory, "s.execution.json").write_text(json.dumps(record), encoding="utf-8")
            with self.assertRaisesRegex(gsp_fonts.FontError, "only valid at 72 px"):
                icon_font.bundle_fonts(Path(directory), icon_set, proxy)


class GateTests(unittest.TestCase):
    def setUp(self) -> None:
        icon_set = icons()
        self.setup = icon_grid.Setup(icon_set, icon_set, icon_font.OUT_DIR / icon_font.PROXY_NAME,
                                     [mask.name for mask in icon_set.masks])

    def test_plan_places_every_icon_on_every_pair(self) -> None:
        frames = icon_grid.plan(self.setup)
        seen = {}
        for frame in frames:
            occupied = np.zeros((icon_grid.HEIGHT, icon_grid.WIDTH), bool)
            rows = {y: colour for _, y, _, _, colour in frame.rects}
            for label in frame.labels:
                mask = icons().mask(label.icon)
                self.assertEqual((label.x, label.y, label.w, label.h),
                                 (label.image_x, label.image_y, mask.width, mask.height))
                self.assertEqual(label.text, icons().text(label.icon))
                self.assertEqual(label.bind is not None, frame.kind == "runtime")
                self.assertLessEqual(label.x + label.w, icon_grid.WIDTH - icon_grid.MARGIN)
                self.assertLessEqual(label.y + label.h, icon_grid.HEIGHT - icon_grid.MARGIN)
                box = occupied[label.y:label.y + label.h, label.x:label.x + label.w]
                self.assertFalse(box.any(), "icons overlap")
                box[:] = True
                row_y = max(y for y in rows if y <= label.y)
                key = (frame.kind, label.icon, label.fg, rows[row_y])
                seen[key] = seen.get(key, 0) + 1
        expected = {(kind, name, fg, bg) for kind in ("static", "runtime") for name in self.setup.names
                    for fg, bg in icon_grid.COLOUR_PAIRS}
        self.assertEqual(set(seen), expected)
        self.assertEqual(set(seen.values()), {1})
        parities = {(label.image_x % 2, label.image_y % 2) for frame in frames for label in frame.labels}
        self.assertEqual(parities, {(0, 0), (0, 1), (1, 0), (1, 1)})

    def test_colour_pairs_are_the_runtimes(self) -> None:
        self.assertEqual(icon_grid.hex565(0xAEB5C0), (0xAE >> 3) << 11 | (0xB5 >> 2) << 5 | 0xC0 >> 3)
        self.assertIn((0xFFFF, 0x0000), icon_grid.RUNTIME_PAIRS)
        # sim/test_icon_fade.c holds the same list for the fades.
        fade = (ROOT / "sim/test_icon_fade.c").read_text(encoding="utf-8")
        fade = fade[fade.index("k_runtime_pairs[] = {"):]
        fade = fade[:fade.index("};")]
        pairs = re.findall(r"\{0x([0-9A-F]{6}), 0x([0-9A-F]{6}), \"", fade)
        self.assertEqual(tuple((icon_grid.hex565(int(t, 16)), icon_grid.hex565(int(b, 16))) for t, b in pairs),
                         icon_grid.RUNTIME_PAIRS)

    def test_emulation_blends_each_mask_where_lvgl_draws_it(self) -> None:
        name = "mosaico_icon_power_16"
        mask = icons().mask(name)
        label = icon_grid.IconLabel(icon_font.FONT_NAME, 7, 9, 16, 16, 0x07E0, icons().text(name),
                                    None, name, 7, 9)
        frame = grid.Frame("f", icon_font.FONT_NAME, "static", [(0, 0, 480, 40, 0x2945)], [label])
        image, cover = icon_grid.emulate(frame, icons())
        alpha = np.frombuffer(mask.coverage(), np.uint8).reshape(16, 16)
        region = np.full((16, 16), 0x2945, np.uint16)
        region[alpha > 0] = grid.gsp_blend(0x07E0, region[alpha > 0], alpha[alpha > 0])
        self.assertTrue(np.array_equal(image[9:25, 7:23], region))
        self.assertEqual(int((cover == grid.COVER_FULL).sum()), int((alpha == 255).sum()))
        self.assertEqual(int((cover == grid.COVER_PARTIAL).sum()), int(((alpha > 0) & (alpha < 255)).sum()))
        self.assertTrue((image[40:] == icon_grid.SCREEN_BG).all())

    def test_defects_change_only_what_they_name(self) -> None:
        true = icons()
        gid = true.codepoints[icon_grid.DEFECT_ICON] - icon_font.FIRST_CODEPOINT + 1
        broken = icon_grid.broken_icons(true, icon_grid.DEFECT_ICON, coverage_delta=1)
        changed = [i for i, (a, b) in enumerate(zip(true.font.bitmap, broken.font.bitmap)) if a != b]
        self.assertEqual(len(changed), 1)
        self.assertEqual(broken.font.bitmap[changed[0]] - true.font.bitmap[changed[0]], 1)
        glyph = true.font.glyphs[gid]
        self.assertTrue(glyph.bitmap_index <= changed[0] < glyph.bitmap_index + glyph.box_w * glyph.box_h)
        shifted = icon_grid.broken_icons(true, icon_grid.DEFECT_ICON, ofs_y=glyph.ofs_y + 1)
        self.assertEqual(shifted.font.glyphs[gid].ofs_y, glyph.ofs_y + 1)
        self.assertEqual(true.font.glyphs[gid].ofs_y, glyph.ofs_y)
        self.setup.text_override = {icon_grid.DEFECT_ICON: true.text(icon_grid.WRONG_ICON)}
        self.setup.line_box = True
        labels = [label for frame in icon_grid.plan(self.setup) for label in frame.labels]
        for label in labels:
            self.assertEqual(label.h, true.line_height)
            if label.icon == icon_grid.DEFECT_ICON:
                self.assertEqual(label.text, true.text(icon_grid.WRONG_ICON))
        self.assertEqual([m.height for m in map(true.mask, icon_grid.quick_icons(true))],
                         [26, 28, 72, 32, 16, 34, 60, 22])

    def test_missing_gsp_tools_skip(self) -> None:
        # The fast test icon_grid_quick skips (77) where gspc or the simulator is absent.
        with mock.patch.object(grid, "gsp_tools",
                               side_effect=grid.GateError("SKIP gspc 0.5.0 is not installed")), \
                contextlib.redirect_stderr(io.StringIO()) as printed:
            self.assertEqual(icon_grid.main(["--quick"]), icon_grid.SKIP)
        self.assertIn("skipped", printed.getvalue())

    def test_the_fade_test_holds_every_icon(self) -> None:
        # sim/test_icon_fade.c digests every mask of the icon font, in its order.
        fade = (ROOT / "sim/test_icon_fade.c").read_text(encoding="utf-8")
        listed = fade[fade.index("k_icon_names[] = {"):]
        entries = re.findall(r'"(mosaico_\w+)"', listed[:listed.index("};")])
        self.assertEqual(entries, [mask.name for mask in icons().masks])


if __name__ == "__main__":
    unittest.main()
