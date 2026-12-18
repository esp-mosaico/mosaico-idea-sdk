#!/usr/bin/env python3
"""The glyph store's fonts on ESP-GSP: proxy fonts, substituted GFB atlases, kerned pairs.

The framework's text fonts are bitmap fonts in the glyph store
(components/mosaico_fonts/glyphs/*.mgf, glyph_store.py): 4 bpp coverage,
whole-pixel boxes, advances in 1/16 px and integer kerning. gspc cannot draw
these glyphs itself, because it rasterises outline fonts. This tool bridges
the two (components/mosaico_fonts/FONT-SOURCE.md):

- `proxy` writes a TrueType "proxy" of one store font: every glyph is a
  rectangle equal to the store's glyph box, with its integer advance and its
  effective integer kerning as GPOS pair adjustments, and no GSUB. gspc lays
  static text out with it exactly where the store's metrics put it. `proxies`
  regenerates or verifies every proxy in components/mosaico_fonts/gsp/ and its
  manifest.
- `substitute` rewrites every GFB member of a gspc-compiled bundle with the
  store's glyph records and coverage (4 bpp level k becomes k*17). What it
  knows of gspc's containers and records is in gspc_format.py.
- `kerned-pairs` lists the ordered pairs of a charset kerned by at least one
  pixel, the input of decision O2's check on runtime strings.
- `overlap-pairs` lists the ordered pairs whose partial edges overlap, with the
  worst difference from the parity reference over every colour. Pairs beyond
  the parity rule's 2 levels are kept out of UI text; `overlaps_beyond()` finds
  them in a string.

The text arithmetic is the parity reference's, derived from LVGL 9.5
(src/font/fmt_txt/lv_font_fmt_txt.c and src/font/lv_font.c; MIT, see
THIRD_PARTY_NOTICES.md), with the configuration the reference was captured
with: a placeholder box for a missing codepoint and no fallback fonts.

- Advance: `(adv_w + kv + 8) >> 4`, with `kv = (kern * kern_scale) >> 4`,
  computed in 32-bit unsigned arithmetic and stored in 16 bits. Kerning applies
  only when both glyphs exist, between a letter and the next letter of the text.
- A codepoint the font lacks is drawn as a placeholder: a one-pixel rectangle
  outline in the text colour, `line_height / 2 + 2` px wide and `line_height`
  px high from the top of the line, which advances by that width; nothing kerns
  against it. The tools follow it: missing codepoints get these metrics and
  never kern, the proxy's .notdef has the box's advance, and the GFB
  replacement glyph that GSP's runtime draws for a codepoint outside its pack
  becomes that box (see `substitute_gfb`). In *static* text gspc resolves a
  missing codepoint at compile time to the pack's '?', which is the store's '?'
  in a font that has one; gspc reports it (GSPC-RS-TEXT-MISSING), and static
  text must use only codepoints the font has (`missing_codepoints`).

Only the proxy writer needs fontTools; everything else is standard library so
that `substitute` runs in the ESP-IDF Python at build time.
"""

from __future__ import annotations

import argparse
import dataclasses
import functools
import hashlib
import json
import os
import re
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import glyph_store  # noqa: E402
import gspc_format  # noqa: E402
from gspc_format import Gfb  # noqa: E402

ROOT = Path(__file__).resolve().parents[3]
GLYPH_DIR = ROOT / "components" / "mosaico_fonts" / "glyphs"
PROXY_DIR = ROOT / "components" / "mosaico_fonts" / "gsp"
PROXY_MANIFEST = PROXY_DIR / "proxy_manifest.json"
GENERATOR = "components/mosaico_fonts/tools/gsp_fonts.py"
# Proxy font units per pixel. gspc renders `font_size` as the ppem, so a
# proxy with unitsPerEm = size * UNITS_PER_PX puts every pixel of a glyph box
# on a whole number of font units.
UNITS_PER_PX = 64
# A coverage sample of b bits is expanded to 8 bits linearly: the 4 bpp level
# k is k * 17 (the reference's A4 opacity table); 2 bpp and 1 bpp follow it.
OPA_TABLES = {1: (0, 255), 2: (0, 85, 170, 255), 4: tuple(k * 17 for k in range(16)),
              8: tuple(range(256))}
# bytes.translate tables: the levels packed in a byte, most significant first,
# and the opacity of a level.
_UNPACK = {bpp: [bytes((b >> (8 - bpp * (slot + 1))) & ((1 << bpp) - 1) for b in range(256))
                 for slot in range(8 // bpp)] for bpp in (1, 2, 4)}
_OPACITY = {bpp: bytes(table[v] if v < len(table) else 0 for v in range(256))
            for bpp, table in OPA_TABLES.items()}


class FontError(ValueError):
    """A font, bundle or charset that the tools refuse to convert."""


# --- the store's fonts ---------------------------------------------------------

@dataclass(frozen=True)
class Glyph:
    """One glyph of a store font: adv_w in 1/16 px, the box in px, and where its
    packed samples start in the font's bitmap."""
    bitmap_index: int
    adv_w: int
    box_w: int
    box_h: int
    ofs_x: int
    ofs_y: int


@dataclass(frozen=True)
class GlyphDsc:
    """A glyph as the text arithmetic places it: an advance in whole pixels."""
    found: bool
    glyph_id: int
    adv: int
    box_w: int
    box_h: int
    ofs_x: int
    ofs_y: int


def _bsearch(key, items, compare) -> int:
    """The reference's binary search over sorted kerning pairs: the index, or -1."""
    base, n = 0, len(items)
    while n:
        middle = base + n // 2
        c = compare(key, items[middle])
        if c > 0:
            n = n // 2 - (1 if n % 2 == 0 else 0)
            base = middle + 1
        elif c < 0:
            n //= 2
        else:
            return middle
    return -1


@dataclass
class GlyphFont:
    """A font of the glyph store, with the text arithmetic of the parity reference."""
    name: str
    size_px: int
    bpp: int
    line_height: int
    base_line: int
    underline_position: int
    underline_thickness: int
    glyphs: list[Glyph]
    bitmap: bytes
    cmap: dict[int, int]  # codepoint -> glyph id, ascending; absent codepoints are missing
    kern_scale: int
    kern_classes: tuple[tuple[int, ...], tuple[int, ...], tuple[int, ...], int, int] | None = None
    kern_pairs: tuple[tuple[tuple[int, int], ...], tuple[int, ...]] | None = None
    # The rasteriser output the glyphs were imported from (the store's origin),
    # which a proxy's name table identifies.
    source_sha256: str = ""
    source_name: str = ""
    source_fonts: tuple[str, ...] = ()  # the outline fonts it rasterised
    store_path: Path | None = None      # the `.mgf` file and its SHA-256, which the
    store_sha256: str = ""              # proxy manifest pins
    _codepoints: dict[int, int] | None = field(default=None, repr=False, compare=False)

    @classmethod
    def from_file(cls, path: Path | str) -> "GlyphFont":
        """A glyph store font (`.mgf`)."""
        path = Path(path)
        data = path.read_bytes()
        try:
            stored = glyph_store.decode_font(data, path.name)
        except glyph_store.StoreError as exc:
            raise FontError(str(exc)) from None
        font = cls.from_stored(stored)
        font.store_path, font.store_sha256 = path, hashlib.sha256(data).hexdigest()
        return font

    @classmethod
    def from_stored(cls, stored: glyph_store.StoredFont) -> "GlyphFont":
        font = cls(
            name=stored.name, size_px=stored.size_px, bpp=stored.bpp,
            line_height=stored.line_height, base_line=stored.base_line,
            underline_position=stored.underline_position,
            underline_thickness=stored.underline_thickness,
            glyphs=[Glyph(offset, adv, width, height, x, y)
                    for adv, offset, width, height, x, y in stored.glyphs],
            bitmap=bytes(stored.coverage), cmap=dict(sorted(stored.cmap.items())),
            kern_scale=stored.kern_scale, kern_classes=stored.kern_classes,
            kern_pairs=stored.kern_pairs, source_sha256=stored.origin_sha256,
            source_name=stored.origin_file, source_fonts=tuple(stored.source_fonts))
        font._validate()
        return font

    def to_stored(self, generator: str = "") -> glyph_store.StoredFont:
        return glyph_store.StoredFont(
            name=self.name, size_px=self.size_px, bpp=self.bpp, line_height=self.line_height,
            base_line=self.base_line, underline_position=self.underline_position,
            underline_thickness=self.underline_thickness, kern_scale=self.kern_scale,
            glyphs=[(g.adv_w, g.bitmap_index, g.box_w, g.box_h, g.ofs_x, g.ofs_y)
                    for g in self.glyphs],
            cmap=dict(self.cmap), coverage=self.bitmap, kern_classes=self.kern_classes,
            kern_pairs=self.kern_pairs, origin_file=self.source_name,
            origin_sha256=self.source_sha256, source_fonts=self.source_fonts,
            generator=generator)

    def _validate(self) -> None:
        if not self.glyphs or self.glyphs[0] != Glyph(0, 0, 0, 0, 0, 0):
            raise FontError("glyph 0 must be the reserved empty glyph")
        for gid, glyph in enumerate(self.glyphs[1:], 1):
            bits = glyph.box_w * glyph.box_h * self.bpp
            if glyph.bitmap_index + (bits + 7) // 8 > len(self.bitmap):
                raise FontError(f"glyph {gid} bitmap runs past the font's bitmap")
        if self.kern_classes:
            left, right, values, left_count, right_count = self.kern_classes
            if len(values) != left_count * right_count:
                raise FontError("kern class values do not match the class counts")
            if len(left) < len(self.glyphs) or len(right) < len(self.glyphs):
                raise FontError("kern class mappings do not cover every glyph")
        if self.kern_pairs and len(self.kern_pairs[0]) != len(self.kern_pairs[1]):
            raise FontError("kern pair values do not match the pairs")
        stray = [cp for cp, gid in self.cmap.items() if not 0 < gid < len(self.glyphs)]
        if stray:
            raise FontError(f"codepoints map past the glyphs: {stray[:4]}")

    # -- the text arithmetic ------------------------------------------------

    @property
    def ascent(self) -> int:
        """Pixels from the top of the line to the baseline."""
        return self.line_height - self.base_line

    def glyph_id(self, letter: int) -> int:
        """The glyph of a codepoint, 0 when the font lacks it."""
        return self.cmap.get(letter, 0) if letter else 0

    def kern_value(self, left: int, right: int) -> int:
        """get_kern_value(): the raw int8 kerning of two glyph ids."""
        if self.kern_classes:
            left_map, right_map, values, _, right_count = self.kern_classes
            lc, rc = left_map[left], right_map[right]
            return values[(lc - 1) * right_count + (rc - 1)] if lc > 0 and rc > 0 else 0
        if self.kern_pairs:
            pairs, values = self.kern_pairs
            index = _bsearch((left, right), pairs,
                             lambda a, b: a[0] - b[0] if a[0] != b[0] else a[1] - b[1])
            return values[index] if index >= 0 else 0
        return 0

    def has_kerning(self) -> bool:
        return bool(self.kern_classes or self.kern_pairs)

    def glyph_dsc(self, letter: int, letter_next: int = 0) -> GlyphDsc:
        """The glyph's metrics for this font alone, placeholder included."""
        is_tab = letter == 0x09
        if is_tab:
            letter = 0x20
        gid = self.glyph_id(letter)
        if gid == 0:
            box_w = self.line_height // 2
            return GlyphDsc(False, 0, box_w + 2, box_w, self.line_height, 0, 0)
        kern = 0
        if self.has_kerning():
            gid_next = self.glyph_id(letter_next)
            if gid_next:
                kern = self.kern_value(gid, gid_next)
        glyph = self.glyphs[gid]
        kv = (kern * self.kern_scale) >> 4
        adv_w = glyph.adv_w * (2 if is_tab else 1)
        adv = ((((adv_w + kv) & 0xFFFFFFFF) + 8) & 0xFFFFFFFF) >> 4 & 0xFFFF
        return GlyphDsc(True, gid, adv, glyph.box_w * (2 if is_tab else 1), glyph.box_h,
                        glyph.ofs_x, glyph.ofs_y)

    def advance(self, letter: int, letter_next: int = 0) -> int:
        """The advance a letter takes; markers are zero wide."""
        return 0 if is_marker(letter) else self.glyph_dsc(letter, letter_next).adv

    def codepoints(self) -> dict[int, int]:
        """Every codepoint of the font, with its glyph id, ascending."""
        return self._codepoints if self._codepoints is not None else self.cmap

    def raw_levels(self, gid: int) -> bytes:
        """The glyph's stored levels (0 .. 2**bpp - 1), row by row.

        The store packs a glyph's pixels without row padding, most
        significant bits first, from the byte at bitmap_index.
        """
        glyph = self.glyphs[gid]
        count, bpp = glyph.box_w * glyph.box_h, self.bpp
        data = self.bitmap[glyph.bitmap_index:glyph.bitmap_index + (count * bpp + 7) // 8]
        if bpp == 8:
            return data[:count]
        tables = _UNPACK[bpp]
        out = bytearray(len(data) * len(tables))
        for slot, table in enumerate(tables):
            out[slot::len(tables)] = data.translate(table)
        return bytes(out[:count])

    def coverage(self, gid: int) -> bytes:
        """The glyph's 8-bit coverage, row by row (OPA_TABLES)."""
        return self.raw_levels(gid).translate(_OPACITY[self.bpp])

    def placeholder(self) -> tuple[GlyphDsc, bytes]:
        """The placeholder box for a missing codepoint as a glyph: its metrics and
        8-bit coverage.

        A 1 px border of the letter's area, `adv` wide and `line_height` high from
        the top of the line; the box sits on the line's top, `ascent` above the
        baseline (the reference's lv_draw_sw_letter.c draws it with
        lv_draw_sw_border).
        """
        width, height = self.line_height // 2 + 2, self.line_height
        rows = []
        for y in range(height):
            if y in (0, height - 1):
                rows.append(b"\xff" * width)
            else:
                rows.append(b"\xff" + b"\x00" * max(width - 2, 0) + (b"\xff" if width > 1 else b""))
        box = GlyphDsc(False, 0, width, width, height, 0, self.ascent - height)
        return box, b"".join(rows)

    def effective_kerning(self, left: int, right: int) -> int:
        """Whole pixels by which kerning moves `right` when it follows `left`."""
        return self.advance(left, right) - self.advance(left)

    def baseline_shift(self) -> int:
        """Pixels by which the GSP baseline sits below the store's.

        A GFB stores a glyph's top above the baseline in a byte
        (gspc_format.BEARING_RANGE) and gspc clamps it, so fonts whose glyphs
        (or placeholder) reach higher get a lower baseline: every top and the
        ascent drop by the same amount, and GSP's label layout, which only uses
        the line box and the ascent, puts every pixel where it was. Only the
        180 px clock font needs it (tops at 135).
        """
        low, high = gspc_format.BEARING_RANGE
        tops = [g.ofs_y + g.box_h for g in self.glyphs[1:] if g.box_w and g.box_h]
        shift = max(0, max(tops + [self.ascent]) - high)
        lowest = min(tops + [self.ascent], default=0) - shift
        if lowest < low:
            raise FontError(f"{self.name}: glyph tops span more than a GFB's int8 bearing")
        return shift

    def missing_codepoints(self, text: str) -> list[int]:
        """Codepoints of `text` that would draw as placeholders."""
        return sorted({ord(ch) for ch in text if not is_marker(ord(ch)) and not self.glyph_id(ord(ch))})


def fallback_codepoints(font: "GlyphFont", fallback: "GlyphFont") -> list[int]:
    """Codepoints drawn only through `fallback` (the reference's fallback chain)."""
    return sorted(cp for cp in fallback.codepoints() if not font.glyph_id(cp))


def merge_fallback(font: "GlyphFont", fallback: "GlyphFont",
                   codepoints: list[int] | None = None) -> "GlyphFont":
    """`font` with `fallback`'s glyphs for the codepoints it lacks, as the reference draws them.

    The reference's glyph lookup walks the fallback chain and returns the
    fallback's box, bearings and advance, but places the glyph with the
    *primary* font's line box: `pos.y + (line_height - base_line) - box_h -
    ofs_y`. Copying the glyph record and its coverage into the primary font
    therefore reproduces it pixel for pixel, and a GSP pack built from the
    result needs no fallback of its own (GSP has none).

    The merged glyphs are appended, in codepoint order, and given no kerning
    class, which is what the reference does too: refused when the fallback would
    kern one of them, because the copy could not follow.
    """
    codepoints = sorted(set(codepoints if codepoints is not None
                            else fallback_codepoints(font, fallback)))
    if not codepoints:
        return font
    present = [cp for cp in codepoints if font.glyph_id(cp)]
    if present:
        raise FontError(f"{font.name} already has {_cps(present)}")
    absent = [cp for cp in codepoints if not fallback.glyph_id(cp)]
    if absent:
        raise FontError(f"{fallback.name} lacks {_cps(absent)}")
    if font.bpp != fallback.bpp:
        raise FontError(f"{font.name} is {font.bpp} bpp and {fallback.name} is {fallback.bpp} bpp")
    kerned = [cp for cp in codepoints if fallback.has_kerning() and any(
        fallback.kern_value(fallback.glyph_id(cp), other) or
        fallback.kern_value(other, fallback.glyph_id(cp))
        for other in range(1, len(fallback.glyphs)))]
    if kerned:
        raise FontError(f"{fallback.name} kerns {_cps(kerned)}; a merged glyph cannot kern")
    glyphs, bitmap, cmap = list(font.glyphs), bytearray(font.bitmap), dict(font.cmap)
    for cp in codepoints:
        gid = fallback.glyph_id(cp)
        source = fallback.glyphs[gid]
        levels = fallback.raw_levels(gid)
        packed = bytearray()
        if font.bpp == 8:
            packed += levels
        else:
            per_byte = 8 // font.bpp
            for start in range(0, len(levels), per_byte):
                byte = 0
                for slot in range(per_byte):
                    value = levels[start + slot] if start + slot < len(levels) else 0
                    byte |= value << (8 - font.bpp * (slot + 1))
                packed.append(byte)
        cmap[cp] = len(glyphs)
        glyphs.append(Glyph(len(bitmap), source.adv_w, source.box_w, source.box_h,
                            source.ofs_x, source.ofs_y))
        bitmap += packed
    classes = font.kern_classes
    if classes:
        left, right, values, left_count, right_count = classes
        pad = len(glyphs) - len(left)
        classes = (left + (0,) * pad, right + (0,) * pad, values, left_count, right_count)
    merged = GlyphFont(
        name=font.name, size_px=font.size_px, bpp=font.bpp, line_height=font.line_height,
        base_line=font.base_line, underline_position=font.underline_position,
        underline_thickness=font.underline_thickness, glyphs=glyphs, bitmap=bytes(bitmap),
        cmap=dict(sorted(cmap.items())), kern_scale=font.kern_scale, kern_classes=classes,
        kern_pairs=font.kern_pairs, source_sha256=font.source_sha256,
        source_name=font.source_name, source_fonts=font.source_fonts,
        store_path=font.store_path, store_sha256=font.store_sha256)
    merged._validate()
    for cp in codepoints:
        wanted = dataclasses.replace(fallback.glyph_dsc(cp), glyph_id=merged.glyph_id(cp))
        if merged.glyph_dsc(cp) != wanted or merged.coverage(merged.glyph_id(cp)) != \
                fallback.coverage(fallback.glyph_id(cp)):
            raise FontError(f"merging U+{cp:04X} changed its metrics or coverage")
    return merged


def is_marker(letter: int) -> bool:
    """Control characters and invisible marks: never drawn (the reference's lv_text_is_marker())."""
    return (letter < 0x20 or letter in (0x061C, 0x115F, 0x1160, 0xFEFF, 0xF8FF)
            or 0x180B <= letter <= 0x180E or 0x200B <= letter <= 0x200F
            or 0x2028 <= letter <= 0x202F or 0x205F <= letter <= 0x206F)


# --- kerning as whole pixels ----------------------------------------------

def kerned_glyph_pairs(font: GlyphFont) -> dict[tuple[int, int], int]:
    """Every ordered glyph pair that kerning moves by at least one pixel, with the shift.

    The shift is `adv(left, right) - adv(left)` in whole pixels: the kerned
    advance is rounded, so the same raw kerning can move one pair and not another.
    """
    gids = sorted(set(font.codepoints().values()))
    if font.kern_classes:
        # kern_value() for every pair, grouped by right class for speed.
        left_map, right_map, _, _, _ = font.kern_classes
        by_class: dict[int, list[int]] = {}
        for gid in gids:
            if right_map[gid]:
                by_class.setdefault(right_map[gid], []).append(gid)
        candidates = [(left, group[0], group) for left in gids if left_map[left]
                      for group in by_class.values()]
    elif font.kern_pairs:
        reachable = set(gids)
        candidates = [(left, right, [right]) for left, right in dict.fromkeys(font.kern_pairs[0])
                      if left in reachable and right in reachable]
    else:
        return {}
    shifts = {}
    for left, probe, rights in candidates:
        kern = font.kern_value(left, probe)
        if not kern:
            continue
        adv_w = font.glyphs[left].adv_w
        kv = (kern * font.kern_scale) >> 4
        if adv_w + kv < 0:
            raise FontError(f"glyphs {left},{probe}: kerning makes the advance negative, "
                            "which the text arithmetic wraps to 65535 px")
        shift = ((adv_w + kv + 8) >> 4) - ((adv_w + 8) >> 4)
        if shift:
            shifts.update({(left, right): shift for right in rights})
    return dict(sorted(shifts.items()))


def kerned_pairs(font: GlyphFont, charset: str) -> list[tuple[str, str, int]]:
    """Ordered pairs of `charset` that kerning moves by at least one pixel."""
    chars = sorted({ch for ch in charset if not is_marker(ord(ch))})
    by_gid = kerned_glyph_pairs(font)
    out = []
    for a in chars:
        ga = font.glyph_id(ord(a))
        if not ga:
            continue
        for b in chars:
            shift = by_gid.get((ga, font.glyph_id(ord(b))))
            if shift:
                out.append((a, b, shift))
    return out


# --- overlapping glyph edges -------------------------------------------------
#
# The parity reference (the LVGL UI the corpus was captured from, parity/) and
# GSP both blend a label's glyphs one after another. With the same coverage one
# blend differs by at most 1/2/1 levels (R/G/B); where the partial edges of two
# glyphs meet, the second blend starts from the first one's different result
# and the difference grows to at most 2/3/2. A fully covered layer puts the text
# colour itself on the pixel, so the pixel is exact. The parity rule allows
# anti-aliased and text-edge pixels 2 levels per channel: pairs that can go
# beyond it are kept out of UI text (the scene linker's check).

OVERLAP_LIMIT = 2  # levels per RGB565 channel, the parity rule for text edges


@functools.lru_cache(maxsize=None)
def _blend_tables(bits: int, alpha: int) -> tuple[list[list[int]], list[list[int]]]:
    """[text level][background level] -> blended level, for the reference and for GSP.

    The reference (LVGL 9.5's lv_color_16_16_mix): (alpha + 4) >> 3 of 32 steps,
    floored, per channel. GSP: bit-replicated 8-bit channels,
    (f*a + b*(255-a) + 127) / 255, rounded back to RGB565.
    """
    top = (1 << bits) - 1
    expand = (lambda v: (v << 3) | (v >> 2)) if bits == 5 else (lambda v: (v << 2) | (v >> 4))
    steps = (alpha + 4) >> 3
    reference = [[f if alpha == 255 else b if alpha == 0 else b + ((f - b) * steps) // 32
                  for b in range(top + 1)] for f in range(top + 1)]
    gsp = [[((expand(f) * alpha + expand(b) * (255 - alpha) + 127) // 255 * top + 127) // 255
            for b in range(top + 1)] for f in range(top + 1)]
    return reference, gsp


@functools.lru_cache(maxsize=None)
def blend_worst(alphas: tuple[int, ...]) -> tuple[int, int, int]:
    """Largest |reference - GSP| per RGB565 channel after blending the text colour with
    these coverages in turn, over every text and background colour (every
    bit-replicated colour is an RGB565 value, and the channels are independent)."""
    worst = []
    for bits in (5, 6):
        tables = [_blend_tables(bits, alpha) for alpha in alphas]
        largest = 0
        for f in range(1 << bits):
            rows = [(reference[f], gsp[f]) for reference, gsp in tables]
            for b in range(1 << bits):
                ours = theirs = b
                for reference_row, gsp_row in rows:
                    ours, theirs = reference_row[ours], gsp_row[theirs]
                largest = max(largest, abs(ours - theirs))
        worst.append(largest)
    return worst[0], worst[1], worst[0]


def _glyph_boxes(font: GlyphFont, line: str) -> list[tuple[int, int, int, int, int, bytes]]:
    """(character index, x, y from the line top, width, height, coverage) of every
    inked glyph of one line, placed by the text arithmetic (kerning included)."""
    boxes, pen = [], 0
    for index, char in enumerate(line):
        letter = ord(char)
        if is_marker(letter):
            continue
        following = ord(line[index + 1]) if index + 1 < len(line) else 0
        dsc = font.glyph_dsc(letter, following)
        if dsc.found and dsc.box_w and dsc.box_h:
            boxes.append((index, pen + dsc.ofs_x, font.ascent - dsc.box_h - dsc.ofs_y,
                          dsc.box_w, dsc.box_h, font.coverage(dsc.glyph_id)))
        pen += dsc.adv
    return boxes


def glyph_overlaps(font: GlyphFont, text: str) -> dict[tuple[int, int], tuple[int, int, int]]:
    """Pairs of character indices of `text` whose partial coverage meets on some pixel
    with no fully covered layer, with the worst |reference - GSP| per channel there
    over every colour. Each line of `text` is laid out as a label's line."""
    found: dict[tuple[int, int], tuple[int, int, int]] = {}
    start = 0
    for line in text.split("\n"):
        boxes = _glyph_boxes(font, line)
        seen = set()
        for first, a in enumerate(boxes):
            for b in boxes[first + 1:]:
                x0, x1 = max(a[1], b[1]), min(a[1] + a[3], b[1] + b[3])
                y0, y1 = max(a[2], b[2]), min(a[2] + a[4], b[2] + b[4])
                for y in range(y0, y1):
                    for x in range(x0, x1):
                        if (x, y) in seen:
                            continue
                        seen.add((x, y))
                        layers = [(box[0], box[5][(y - box[2]) * box[3] + x - box[1]]) for box in boxes
                                  if box[1] <= x < box[1] + box[3] and box[2] <= y < box[2] + box[4]]
                        layers = [(index, alpha) for index, alpha in layers if alpha]
                        if len(layers) < 2 or any(alpha == 255 for _, alpha in layers):
                            continue
                        worst = blend_worst(tuple(alpha for _, alpha in layers))
                        for i, (left, _) in enumerate(layers):
                            for right, _ in layers[i + 1:]:
                                key = (start + left, start + right)
                                found[key] = tuple(max(p, q) for p, q in
                                                   zip(found.get(key, (0, 0, 0)), worst))
        start += len(line) + 1
    return dict(sorted(found.items()))


def overlaps_beyond(font: GlyphFont, text: str, limit: int = OVERLAP_LIMIT
                    ) -> list[tuple[str, tuple[int, int, int]]]:
    """The glyph pairs of `text` whose overlapping edges can differ between the
    reference and GSP by more than `limit` levels in a channel: what UI text must
    not contain."""
    return [(text[i] + text[j], worst) for (i, j), worst in glyph_overlaps(font, text).items()
            if max(worst) > limit]


def overlap_pairs(font: GlyphFont) -> dict[tuple[int, int], tuple[int, int, int]]:
    """Every ordered glyph pair whose partial coverage overlaps where the text
    arithmetic puts the second glyph after the first (kerning included), with the
    worst case over every
    colour. No framework font overlaps a glyph with the one after the next."""
    first_cp: dict[int, int] = {}
    for cp, gid in font.codepoints().items():
        first_cp.setdefault(gid, cp)
    inked = [gid for gid in sorted(first_cp) if font.glyphs[gid].box_w and font.glyphs[gid].box_h]
    kern = kerned_glyph_pairs(font)
    tops = {gid: font.ascent - font.glyphs[gid].box_h - font.glyphs[gid].ofs_y for gid in inked}
    out = {}
    for a in inked:
        ga = font.glyphs[a]
        advance = (ga.adv_w + 8) >> 4
        for b in inked:
            gb = font.glyphs[b]
            x = advance + kern.get((a, b), 0) + gb.ofs_x
            if x < ga.ofs_x + ga.box_w and x + gb.box_w > ga.ofs_x \
                    and tops[b] < tops[a] + ga.box_h and tops[b] + gb.box_h > tops[a]:
                pair = chr(first_cp[a]) + chr(first_cp[b])
                worst = glyph_overlaps(font, pair).get((0, 1))
                if worst:
                    out[(a, b)] = worst
    return out


# --- proxy font --------------------------------------------------------------

# The committed proxies' family and PostScript names. Proxies are generated
# from the store and pinned by their manifest, so a different name here would
# change every proxy's bytes; the names date from the GSP port's first proxies.
PROXY_FAMILY = "Mosaico LVGL proxy"
PROXY_PS_PREFIX = "MosaicoLvglProxy-"
# Notices of the outline fonts the rasteriser read (the store's sourceFonts);
# a proxy's metrics derive from them (THIRD_PARTY_NOTICES.md).
SOURCE_NOTICES = {
    "SourceHanSansSC-Normal.otf": (
        "Source Han Sans: Copyright 2014-2025 Adobe, with Reserved Font Name 'Source'.",
        "This Font Software is licensed under the SIL Open Font License, Version 1.1."),
}
# head.created/modified, fixed so the file carries no build time: 2026-09-22
# 00:00 UTC in seconds since 1904-01-01.
PROXY_TIMESTAMP = 3872880000


def build_proxy(font: GlyphFont) -> bytes:
    """The TrueType proxy of `font`, byte for byte reproducible."""
    import io

    from fontTools.feaLib.builder import addOpenTypeFeaturesFromString
    from fontTools.fontBuilder import FontBuilder
    from fontTools.pens.ttGlyphPen import TTGlyphPen

    if not 1 <= font.size_px <= 255:
        raise FontError(f"{font.name}: GSP font sizes are 1..255 px, not {font.size_px}")
    unit, shift = UNITS_PER_PX, font.baseline_shift()

    def rectangle(x0: int, y0: int, x1: int, y1: int):
        pen = TTGlyphPen(None)
        if x1 > x0 and y1 > y0:
            # Clockwise, as TrueType fills outer contours.
            y0, y1 = y0 - shift, y1 - shift
            pen.moveTo((x0 * unit, y0 * unit))
            pen.lineTo((x0 * unit, y1 * unit))
            pen.lineTo((x1 * unit, y1 * unit))
            pen.lineTo((x1 * unit, y0 * unit))
            pen.closePath()
        return pen.glyph()

    gids = sorted(set(font.codepoints().values()))
    names = {gid: f"g{gid:05d}" for gid in gids}
    builder = FontBuilder(font.size_px * unit, isTTF=True)
    builder.font.recalcTimestamp = False
    builder.setupGlyphOrder([".notdef"] + [names[gid] for gid in gids])
    builder.setupCharacterMap({cp: names[gid] for cp, gid in font.codepoints().items()})
    glyphs, metrics = {}, {}
    # .notdef is the placeholder box: gspc advances static text past a
    # missing codepoint by its width (and draws the pack's replacement glyph).
    box, _ = font.placeholder()
    glyphs[".notdef"] = rectangle(0, box.ofs_y, box.box_w, box.ofs_y + box.box_h)
    metrics[".notdef"] = (box.adv * unit, 0)
    for gid in gids:
        glyph = font.glyphs[gid]
        glyphs[names[gid]] = rectangle(glyph.ofs_x, glyph.ofs_y, glyph.ofs_x + glyph.box_w,
                                       glyph.ofs_y + glyph.box_h)
        empty = not (glyph.box_w and glyph.box_h)
        metrics[names[gid]] = (((glyph.adv_w + 8) >> 4) * unit, 0 if empty else glyph.ofs_x * unit)
    builder.setupGlyf(glyphs)
    builder.setupHorizontalMetrics(metrics)
    ascent, descent = (font.ascent - shift) * unit, -(font.base_line + shift) * unit
    builder.setupHorizontalHeader(ascent=ascent, descent=descent, lineGap=0)
    identity = f"{font.source_name} sha256 {font.source_sha256}"
    # The metrics derive from the outline fonts the rasteriser read: keep their notices
    # and licence (OFL-1.1 for Source Han Sans; the proxy does not use the
    # Reserved Font Name).
    notices = [SOURCE_NOTICES.get(name, (f"{name}: see its copyright notice.", "")) for name in
               font.source_fonts] or [("Source font unknown.", "")]
    licences = sorted({licence for _, licence in notices if licence})
    builder.setupNameTable({
        "copyright": "Glyph boxes, advances and kerning derived from "
                     + " ".join(notice for notice, _ in notices),
        **({"licenseDescription": " ".join(licences),
            "licenseInfoURL": "https://openfontlicense.org"} if licences else {}),
        "familyName": PROXY_FAMILY, "styleName": "Regular",
        "uniqueFontIdentifier": f"{font.name}; {identity}",
        "fullName": f"{PROXY_FAMILY} {font.name}",
        "psName": PROXY_PS_PREFIX + re.sub(r"[^A-Za-z0-9]", "", font.name),
        "version": "Version 1.000; " + identity,
    }, mac=False)
    builder.setupOS2(version=4, sTypoAscender=ascent, sTypoDescender=descent, sTypoLineGap=0,
                     usWinAscent=max(ascent, 0), usWinDescent=max(-descent, 0),
                     fsSelection=0x00C0, achVendID="NONE", fsType=0)
    builder.setupPost(keepGlyphNames=False)
    head = builder.font["head"]
    head.created = head.modified = PROXY_TIMESTAMP
    pairs = kerned_glyph_pairs(font)
    if pairs:
        rules = "\n".join(f"  pos {names[a]} {names[b]} {shift * unit};"
                          for (a, b), shift in sorted(pairs.items()))
        addOpenTypeFeaturesFromString(
            builder.font, f"languagesystem DFLT dflt;\nfeature kern {{\n{rules}\n}} kern;\n")
    stream = io.BytesIO()
    builder.save(stream)
    return stream.getvalue()


# --- substitution --------------------------------------------------------------

def store_glyph(font: GlyphFont, codepoint: int | None,
                coverage_scale: int = 17) -> tuple[list[int], bytes]:
    """A GFB record (no atlas place yet) and coverage for a codepoint, or the placeholder."""
    shift = font.baseline_shift()
    gid = font.glyph_id(codepoint) if codepoint is not None else 0
    if gid:
        glyph = font.glyphs[gid]
        advance = (glyph.adv_w + 8) >> 4
        if not (glyph.box_w and glyph.box_h):  # nothing is drawn, as for a space
            return gspc_format.glyph_record(0, 0, 0, 0, advance), b""
        coverage = font.coverage(gid)
        if coverage_scale != 17 and font.bpp == 4:
            coverage = bytes(level * coverage_scale for level in font.raw_levels(gid))
        return (gspc_format.glyph_record(glyph.box_w, glyph.box_h, glyph.ofs_x,
                                         glyph.ofs_y + glyph.box_h - shift, advance), coverage)
    box, coverage = font.placeholder()
    return gspc_format.glyph_record(box.box_w, box.box_h, 0, font.ascent - shift, box.adv), coverage


def substitute_gfb(gfb: Gfb, font: GlyphFont, *, check_records: bool = True,
                   coverage_scale: int = 17) -> Gfb:
    """`gfb` with the store's metrics, glyph records and coverage; same ids and glyph order.

    Every glyph must be one store glyph. With `check_records`, gspc's records
    must already equal the store's (they do when gspc compiled the matching
    proxy), so static text laid out by gspc and the atlas agree.

    GSP's runtime draws the replacement glyph for a codepoint outside the pack,
    where the reference draws its placeholder box. gspc makes '?' the
    replacement (its own box when the font lacks '?'); that glyph becomes the
    store's '?' or, without one, the placeholder. When the font has '?', the
    placeholder is appended as a new last glyph and made the replacement, so a
    runtime string outside the charset shows the box too. Static text resolved
    a missing codepoint at compile time and still shows '?' then; gspc reports
    it (GSPC-RS-TEXT-MISSING). `coverage_scale` exists for the gate's
    deliberate-bug check; the 4 bpp level k is k * 17. The pack's layout is
    gspc_format's.
    """
    name = f"GFB 0x{gfb.asset_id:08x} ({font.name})"
    if gfb.px_size != font.size_px:
        raise FontError(f"{name}: compiled at {gfb.px_size} px, the store font is {font.size_px} px")
    question = gspc_format.REPLACEMENT_CODEPOINT
    codepoints = gfb.glyph_codepoints()
    has_question = bool(font.glyph_id(question))
    glyphs, problems = [], []
    for index, old in enumerate(gfb.records):
        cps = codepoints.get(index, [])
        if index == gfb.replacement:
            source = question if has_question else None
            stray = [cp for cp in cps if cp != question]
            if stray:
                problems.append(f"codepoints mapped to the replacement glyph: {_cps(stray)}")
        else:
            gids = {font.glyph_id(cp) for cp in cps}
            if not cps or 0 in gids or len(gids) != 1:
                problems.append(f"glyph {index} ({_cps(cps)}) is not one glyph of the store font")
                continue
            source = cps[0]
        record, coverage = store_glyph(font, source, coverage_scale)
        compiled, stored = old[gspc_format.RECORD_METRICS], record[gspc_format.RECORD_METRICS]
        if check_records and index != gfb.replacement and compiled != stored:
            problems.append(f"glyph {index} ({_cps(cps)}): gspc compiled {compiled}, "
                            f"the store has {stored} (w, h, bearing x, top, advance); "
                            "was the scene built with this font's proxy?")
        record[gspc_format.RECORD_KEPT] = old[gspc_format.RECORD_KEPT]
        glyphs.append((record, coverage))
    replacement = gfb.replacement
    if has_question:
        glyphs.append(store_glyph(font, None, coverage_scale))
        replacement = len(glyphs) - 1
    for index, (record, _) in enumerate(glyphs):
        if not gspc_format.record_fits(record):
            problems.append(f"glyph {index} exceeds the GFB record limits: "
                            f"{record[gspc_format.RECORD_METRICS]}")
    if len(glyphs) > gspc_format.MAX_GLYPHS:
        problems.append(f"{len(glyphs)} glyphs; a GFB holds at most {gspc_format.MAX_GLYPHS}")
    if problems:
        raise FontError(f"{name}: " + "; ".join(problems[:8])
                        + (f"; and {len(problems) - 8} more" if len(problems) > 8 else ""))
    shift = font.baseline_shift()
    return gfb.with_glyphs(glyphs, replacement=replacement, ascent=font.ascent - shift,
                           descent=-(font.base_line + shift), line_height=font.line_height)


def _cps(codepoints) -> str:
    return " ".join(f"U+{cp:04X}" for cp in codepoints) or "no codepoint"


def substitute_bundle(bundle: bytes, fonts_by_asset: dict[int, GlyphFont], *,
                      check_records: bool = True, coverage_scale: int = 17) -> tuple[bytes, list[Gfb]]:
    """Rewrite every GFB member of a bundle; each must have a store font.

    Every other member and the member table (kinds, ids, name hashes) stay as
    gspc wrote them; offsets, sizes and the bundle CRC are recomputed.
    """
    try:
        parsed = gspc_format.Gspb.parse(bundle)
        rewritten, missing = [], []
        for member in parsed.font_packs():
            gfb = Gfb.parse(member.data)
            if gfb.asset_id != member.member_id:
                raise FontError(f"GSPB member 0x{member.member_id:08x} holds GFB 0x{gfb.asset_id:08x}")
            font = fonts_by_asset.get(gfb.asset_id)
            if font is None:
                missing.append(f"0x{gfb.asset_id:08x}")
                continue
            new = substitute_gfb(gfb, font, check_records=check_records, coverage_scale=coverage_scale)
            member.data = new.to_bytes()
            rewritten.append(new)
        if missing:
            raise FontError("GFB members without a store font: " + ", ".join(missing))
        return parsed.to_bytes(), rewritten
    except gspc_format.FormatError as exc:
        raise FontError(str(exc)) from None


@dataclass(frozen=True)
class ProxyEntry:
    name: str
    source: Path
    source_sha256: str
    proxy: Path
    proxy_sha256: str
    fallback: Path | None = None
    fallback_sha256: str = ""


def load_source(entry: ProxyEntry) -> GlyphFont:
    """The store font a proxy stands for, with its fallback's glyphs merged in.

    A font with a fallback (the conversation font falls back to
    `mosaico_body_24`) draws some codepoints through it; GSP has no fallback, so
    those glyphs are merged into the pack (`merge_fallback`). Both store files
    are pinned, because either one changes the glyphs GSP must show.
    """
    font = GlyphFont.from_file(entry.source)
    if font.store_sha256 != entry.source_sha256:
        raise FontError(f"{entry.source.name} changed since its proxy was generated; "
                        "regenerate the proxies")
    if entry.fallback is not None:
        fallback = GlyphFont.from_file(entry.fallback)
        if fallback.store_sha256 != entry.fallback_sha256:
            raise FontError(f"{entry.fallback.name} changed since {entry.name}'s proxy was "
                            "generated; regenerate the proxies")
        font = merge_fallback(font, fallback)
    font.name = entry.name
    return font


def read_manifest(path: Path = PROXY_MANIFEST) -> dict[str, ProxyEntry]:
    """Proxy file name -> its store font, from a proxy manifest."""
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    base = Path(path).parent
    out = {}
    for name, entry in data["fonts"].items():
        proxy = (base / entry["proxy"]).resolve()
        fallback = entry.get("fallback")
        out[proxy.name] = ProxyEntry(name, (base / entry["source"]).resolve(), entry["sourceSha256"],
                                     proxy, entry["proxySha256"],
                                     (base / fallback["source"]).resolve() if fallback else None,
                                     fallback["sourceSha256"] if fallback else "")
    return out


def fonts_from_gen_dir(gen_dir: Path, manifest: dict[str, ProxyEntry],
                       overrides: dict[str, GlyphFont] | None = None) -> dict[int, GlyphFont]:
    """Map every GFB asset gspc compiled to its store font through gspc's own records.

    gspc's execution records (gspc_format.compiled_fonts) name the asset id,
    the font file it rasterised, the pixel size, the charset and the glyph
    count of every pack. The font file must be a proxy from the manifest, and
    the store file must still have the manifest's hash. `overrides` (by font
    name) replaces sources, for the gate's deliberate-bug checks.
    """
    try:
        compiled = gspc_format.compiled_fonts(gen_dir)
    except gspc_format.FormatError as exc:
        raise FontError(str(exc)) from None
    fonts: dict[int, GlyphFont] = {}
    loaded: dict[str, GlyphFont] = dict(overrides or {})
    seen: dict[int, tuple] = {}
    for entry in compiled:
        asset = entry.asset_id
        key = (entry.source, entry.size_px, entry.charset, entry.glyph_count)
        if seen.setdefault(asset, key) != key:
            raise FontError(f"asset 0x{asset:08x} is recorded differently in {entry.record}")
        if asset in fonts:
            continue  # a linked bundle lists its shared packs in every scene
        proxy = manifest.get(Path(entry.source).name)
        if proxy is None:
            raise FontError(f"asset 0x{asset:08x}: {entry.source} is not a proxy in the manifest")
        if proxy.name not in loaded:
            loaded[proxy.name] = load_source(proxy)
        font = loaded[proxy.name]
        if entry.size_px != font.size_px:
            raise FontError(f"asset 0x{asset:08x}: {proxy.proxy.name} used at {entry.size_px} px; "
                            f"a proxy is only valid at {font.size_px} px")
        lacking = font.missing_codepoints("".join(ch for ch in entry.charset if ch != "?"))
        if lacking:
            raise FontError(f"asset 0x{asset:08x}: {font.name} lacks {_cps(lacking)}, which the "
                            "scene uses; it would draw placeholder boxes")
        fonts[asset] = font
    return fonts


# --- reading a proxy back without fontTools ------------------------------------

def read_truetype(data: bytes) -> dict:
    """What a proxy is judged by: units, vertical metrics, cmap, advances, boxes, pair kerning.

    Glyph pairs come from GPOS pair adjustments in format 1 (as feaLib writes
    `pos a b N;`), directly or through extension lookups.
    """
    tables = {}
    for index in range(struct.unpack_from(">H", data, 4)[0]):
        tag, _, offset, length = struct.unpack_from(">4sIII", data, 12 + 16 * index)
        tables[tag.decode("latin-1")] = data[offset:offset + length]
    head, hhea, maxp = tables["head"], tables["hhea"], tables["maxp"]
    upm, loca_format = struct.unpack_from(">H", head, 18)[0], struct.unpack_from(">h", head, 50)[0]
    ascender, descender = struct.unpack_from(">hh", hhea, 4)
    metric_count = struct.unpack_from(">H", hhea, 34)[0]
    glyph_count = struct.unpack_from(">H", maxp, 4)[0]
    advances = [struct.unpack_from(">H", tables["hmtx"], 4 * min(i, metric_count - 1))[0]
                for i in range(glyph_count)]
    if loca_format:
        loca = struct.unpack_from(f">{glyph_count + 1}I", tables["loca"])
    else:
        loca = [2 * v for v in struct.unpack_from(f">{glyph_count + 1}H", tables["loca"])]
    boxes = [None if loca[i] == loca[i + 1] else struct.unpack_from(">hhhh", tables["glyf"], loca[i] + 2)
             for i in range(glyph_count)]
    cmap_table = tables["cmap"]
    subtables = {struct.unpack_from(">HH", cmap_table, 4 + 8 * i):
                 struct.unpack_from(">I", cmap_table, 8 + 8 * i)[0]
                 for i in range(struct.unpack_from(">H", cmap_table, 2)[0])}
    cmap = {}
    if (3, 10) in subtables:
        offset = subtables[(3, 10)]
        for group in range(struct.unpack_from(">I", cmap_table, offset + 12)[0]):
            start, end, first = struct.unpack_from(">III", cmap_table, offset + 16 + 12 * group)
            cmap.update({cp: first + cp - start for cp in range(start, end + 1)})
    else:
        offset = subtables[(3, 1)]
        segments = struct.unpack_from(">H", cmap_table, offset + 6)[0] // 2
        ends = struct.unpack_from(f">{segments}H", cmap_table, offset + 14)
        starts = struct.unpack_from(f">{segments}H", cmap_table, offset + 16 + 2 * segments)
        deltas = struct.unpack_from(f">{segments}h", cmap_table, offset + 16 + 4 * segments)
        range_base = offset + 16 + 6 * segments
        for seg in range(segments):
            range_offset = struct.unpack_from(">H", cmap_table, range_base + 2 * seg)[0]
            for cp in range(starts[seg], ends[seg] + 1):
                if cp == 0xFFFF:
                    continue
                if range_offset:
                    glyph = struct.unpack_from(">H", cmap_table, range_base + 2 * seg + range_offset
                                               + 2 * (cp - starts[seg]))[0]
                    glyph = (glyph + deltas[seg]) & 0xFFFF if glyph else 0
                else:
                    glyph = (cp + deltas[seg]) & 0xFFFF
                if glyph:
                    cmap[cp] = glyph
    names = {}
    name_table = tables["name"]
    count, strings = struct.unpack_from(">HH", name_table, 2)
    for index in range(count):
        platform, _, _, name_id, length, offset = struct.unpack_from(">HHHHHH", name_table, 6 + 12 * index)
        if platform == 3:
            names[name_id] = name_table[strings + offset:strings + offset + length].decode("utf-16-be")
    return {"upm": upm, "ascender": ascender, "descender": descender, "advances": advances,
            "boxes": boxes, "cmap": cmap, "names": names, "gsub": "GSUB" in tables,
            "kerning": _gpos_pairs(tables.get("GPOS"))}


def _coverage(table: bytes, offset: int) -> list[int]:
    fmt, count = struct.unpack_from(">HH", table, offset)
    if fmt == 1:
        return list(struct.unpack_from(f">{count}H", table, offset + 4))
    glyphs = []
    for index in range(count):
        start, end, _ = struct.unpack_from(">HHH", table, offset + 4 + 6 * index)
        glyphs.extend(range(start, end + 1))
    return glyphs


def _gpos_pairs(gpos: bytes | None) -> dict[tuple[int, int], int]:
    pairs: dict[tuple[int, int], int] = {}
    if not gpos:
        return pairs
    lookup_list = struct.unpack_from(">H", gpos, 8)[0]
    for index in range(struct.unpack_from(">H", gpos, lookup_list)[0]):
        lookup = lookup_list + struct.unpack_from(">H", gpos, lookup_list + 2 + 2 * index)[0]
        kind, _, count = struct.unpack_from(">HHH", gpos, lookup)
        for sub in range(count):
            table = lookup + struct.unpack_from(">H", gpos, lookup + 6 + 2 * sub)[0]
            sub_kind = kind
            if kind == 9:  # extension
                sub_kind = struct.unpack_from(">H", gpos, table + 2)[0]
                table += struct.unpack_from(">I", gpos, table + 4)[0]
            if sub_kind != 2 or struct.unpack_from(">H", gpos, table)[0] != 1:
                raise FontError("proxy GPOS holds something other than format 1 pair kerning")
            coverage, format1, format2, set_count = struct.unpack_from(">HHHH", gpos, table + 2)
            if format1 != 4 or format2 != 0:
                raise FontError("proxy GPOS pairs adjust more than the first advance")
            for first, glyph in zip(range(set_count), _coverage(gpos, table + coverage)):
                pair_set = table + struct.unpack_from(">H", gpos, table + 10 + 2 * first)[0]
                for record in range(struct.unpack_from(">H", gpos, pair_set)[0]):
                    second, value = struct.unpack_from(">Hh", gpos, pair_set + 2 + 4 * record)
                    pairs.setdefault((glyph, second), value)
    return pairs


def check_proxy(font: GlyphFont, data: bytes) -> list[str]:
    """Differences between a proxy and what `build_proxy` promises for `font`."""
    unit, shift = UNITS_PER_PX, font.baseline_shift()
    got = read_truetype(data)
    problems = []

    def expect(what, actual, wanted):
        if actual != wanted:
            problems.append(f"{what}: {actual!r}, expected {wanted!r}")

    gids = sorted(set(font.codepoints().values()))
    index_of = {gid: index for index, gid in enumerate(gids, 1)}
    expect("unitsPerEm", got["upm"], font.size_px * unit)
    expect("ascender", got["ascender"], (font.ascent - shift) * unit)
    expect("descender", got["descender"], -(font.base_line + shift) * unit)
    expect("glyph count", len(got["advances"]), len(gids) + 1)
    expect("cmap", got["cmap"], {cp: index_of[gid] for cp, gid in font.codepoints().items()})
    expect("GSUB present", got["gsub"], False)
    source = f"{font.source_name} sha256 {font.source_sha256}"
    expect("source in name ID 3", source in got["names"].get(3, ""), True)
    box, _ = font.placeholder()
    wanted = [(box.adv * unit, (0, (box.ofs_y - shift) * unit, box.box_w * unit,
                                (box.ofs_y + box.box_h - shift) * unit))]
    for gid in gids:
        glyph = font.glyphs[gid]
        rect = None
        if glyph.box_w and glyph.box_h:
            rect = (glyph.ofs_x * unit, (glyph.ofs_y - shift) * unit,
                    (glyph.ofs_x + glyph.box_w) * unit, (glyph.ofs_y + glyph.box_h - shift) * unit)
        wanted.append((((glyph.adv_w + 8) >> 4) * unit, rect))
    for index, (advance, rect) in enumerate(wanted[:len(got["advances"])]):
        expect(f"glyph {index} advance", got["advances"][index], advance)
        expect(f"glyph {index} box", got["boxes"][index], rect)
    expect("kerning", got["kerning"], {(index_of[a], index_of[b]): pixels * unit
                                        for (a, b), pixels in kerned_glyph_pairs(font).items()})
    return problems[:20]


# --- the committed proxies -----------------------------------------------------

FONT_MANIFEST = ROOT / "components" / "mosaico_fonts" / "font_manifest.json"
CONVERSATION_MANIFEST = (ROOT / "components" / "mosaico_fonts"
                         / "conversation_font_manifest.json")
# The conversation font is not a tier font: its glyphs come from the Noto
# conversation font, and two of its codepoints from `mosaico_body_24`, its
# fallback (decision O13). GSP has no fallback, so the proxy and the pack are
# built from the merged font under this name, and the pack goes to the `font`
# partition's catalog.
CONVERSATION_PROXY_NAME = "mosaico_conversation_24"


def conversation_source(manifest: Path = CONVERSATION_MANIFEST) -> tuple[Path, Path]:
    """The conversation font's store file and the store font it falls back to."""
    data = json.loads(manifest.read_text(encoding="utf-8"))
    return manifest.parent / data["store"], GLYPH_DIR / "mosaico_body_24.mgf"


def conversation_font(manifest: Path = CONVERSATION_MANIFEST) -> GlyphFont:
    """The conversation font as GSP must show it: its glyphs plus its fallback's."""
    asset, fallback = conversation_source(manifest)
    font = merge_fallback(GlyphFont.from_file(asset), GlyphFont.from_file(fallback))
    font.name = CONVERSATION_PROXY_NAME
    return font


def tier_fonts(font_manifest: Path = FONT_MANIFEST) -> list[Path]:
    """The store files of a font manifest's tiers, in its order: `glyphs/<name>.mgf`
    next to the manifest, <name> being the stem of the tier's rasteriser output."""
    tiers = json.loads(font_manifest.read_text(encoding="utf-8"))["tiers"]
    return [font_manifest.parent / "glyphs" / f"{Path(tier['output']).stem}.mgf"
            for tier in tiers]


def generator_id() -> str:
    try:
        import fontTools
        return f"{GENERATOR} proxy (fontTools {fontTools.version}, {UNITS_PER_PX} units/px)"
    except ImportError:
        return f"{GENERATOR} proxy (fontTools unavailable)"


def manifest_text(entries: dict[str, dict]) -> str:
    return json.dumps({
        "format": 1,
        "note": "TrueType proxies of the glyph store's fonts for gspc (route B). "
                "Regenerate or verify with gsp_fonts.py proxies; see FONT-SOURCE.md.",
        "fonts": entries,
    }, indent=2, ensure_ascii=False) + "\n"


def proxies(out_dir: Path = PROXY_DIR, sources: list[Path] | None = None, *,
            verify: bool = False, check: bool = False) -> list[str]:
    """Write every proxy and the manifest; or `verify` them by regenerating in memory
    (needs fontTools); or `check` them against the store fonts without fontTools."""
    sources = sources or tier_fonts()
    manifest_path = out_dir / PROXY_MANIFEST.name
    committed = {}
    if verify or check:
        if not manifest_path.is_file():
            return [f"{manifest_path} is missing"]
        committed = json.loads(manifest_path.read_text(encoding="utf-8"))["fonts"]
    entries, problems = {}, []
    # The conversation font comes last and carries its fallback (see above).
    conversation, conversation_fallback = conversation_source()
    for source in [*sources, conversation]:
        fallback_path = conversation_fallback if source == conversation else None
        font = GlyphFont.from_file(source)
        fallback = None
        if fallback_path is not None:
            fallback = GlyphFont.from_file(fallback_path)
            font = merge_fallback(font, fallback)
            font.name = CONVERSATION_PROXY_NAME
        proxy_path = out_dir / f"{font.name}.ttf"
        entry = committed.get(font.name, {})
        if check:
            if not proxy_path.is_file():
                problems.append(f"{proxy_path.name}: missing")
                continue
            data = proxy_path.read_bytes()
            problems += [f"{proxy_path.name}: {problem}" for problem in check_proxy(font, data)]
        else:
            data = build_proxy(font)
        entries[font.name] = {
            "source": Path(os.path.relpath(source.resolve(), out_dir.resolve())).as_posix(),
            "sourceSha256": font.store_sha256,
            "proxy": proxy_path.name,
            "proxySha256": hashlib.sha256(data).hexdigest(),
            "generator": entry.get("generator", "") if check else generator_id(),
            "sizePx": font.size_px,
            "glyphs": len(font.codepoints()),
            "kernedPairs": len(kerned_glyph_pairs(font)),
            "baselineShift": font.baseline_shift(),
        }
        if fallback is not None:
            entries[font.name]["fallback"] = {
                "source": Path(os.path.relpath(fallback_path.resolve(),
                                               out_dir.resolve())).as_posix(),
                "sourceSha256": fallback.store_sha256,
                "codepoints": [f"U+{cp:04X}" for cp in
                               fallback_codepoints(GlyphFont.from_file(source), fallback)],
            }
        if verify or check:
            if entries[font.name] != entry:
                problems.append(f"{font.name}: manifest entry {entry} should be {entries[font.name]}")
            if verify and (not proxy_path.is_file() or proxy_path.read_bytes() != data):
                problems.append(f"{proxy_path.name}: regenerated bytes differ from the committed proxy")
        else:
            out_dir.mkdir(parents=True, exist_ok=True)
            proxy_path.write_bytes(data)
    if verify or check:
        stray = sorted(set(committed) - set(entries))
        stray += sorted(path.name for path in out_dir.glob("*.ttf") if path.stem not in entries)
        problems += [f"{name}: not generated from a tier font or the conversation font"
                     for name in stray]
        if not problems and manifest_path.read_text(encoding="utf-8") != manifest_text(entries):
            problems.append(f"{manifest_path.name}: not in canonical form")
    else:
        manifest_path.write_text(manifest_text(entries), encoding="utf-8")
    return problems


# --- command line ----------------------------------------------------------------

def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    proxy = commands.add_parser("proxy", help="write the proxy font of one store font")
    proxy.add_argument("font", type=Path)
    proxy.add_argument("-o", "--output", type=Path, required=True)
    every = commands.add_parser("proxies", help="regenerate every proxy and the manifest")
    mode = every.add_mutually_exclusive_group()
    mode.add_argument("--verify", action="store_true",
                      help="regenerate in memory and fail on any difference (needs fontTools)")
    mode.add_argument("--check", action="store_true",
                      help="check the committed proxies against the store fonts, without fontTools")
    every.add_argument("--out-dir", type=Path, default=PROXY_DIR)
    every.add_argument("--font-manifest", type=Path, default=FONT_MANIFEST,
                       help="the font manifest whose tiers list the fonts (a product's own)")
    substitute = commands.add_parser("substitute", help="rewrite a bundle's GFB members with the store's glyphs")
    substitute.add_argument("bundle", type=Path)
    substitute.add_argument("--gen-dir", type=Path, required=True,
                            help="gspc's --gen-dir of that bundle (its *.execution.json records)")
    substitute.add_argument("--manifest", type=Path, default=PROXY_MANIFEST)
    substitute.add_argument("-o", "--output", type=Path, required=True)
    substitute.add_argument("--api-json", type=Path,
                            help="gspc's bundle API sidecar, updated to the new size and CRC")
    pairs = commands.add_parser("kerned-pairs", help="list the pairs kerned by at least 1 px")
    pairs.add_argument("font", type=Path)
    group = pairs.add_mutually_exclusive_group()
    group.add_argument("--charset", help="characters to pair (default: every glyph of the font)")
    group.add_argument("--charset-file", type=Path)
    pairs.add_argument("--json", action="store_true")
    overlaps = commands.add_parser(
        "overlap-pairs", help="list the pairs whose partial coverage overlaps, with the worst "
                              "reference/GSP difference over all colours")
    overlaps.add_argument("font", type=Path)
    group = overlaps.add_mutually_exclusive_group()
    group.add_argument("--charset", help="only pairs of these characters")
    group.add_argument("--charset-file", type=Path)
    overlaps.add_argument("--text", help="check this text instead; exit 1 if a pair exceeds "
                                         f"{OVERLAP_LIMIT} levels")
    overlaps.add_argument("--json", action="store_true")
    args = parser.parse_args(argv)
    try:
        if args.command == "proxy":
            args.output.write_bytes(build_proxy(GlyphFont.from_file(args.font)))
        elif args.command == "proxies":
            sources = tier_fonts(args.font_manifest)
            problems = proxies(args.out_dir, sources, verify=args.verify, check=args.check)
            for problem in problems:
                print(f"PROXY: {problem}", file=sys.stderr)
            if problems:
                return 1
            done = "verified" if args.verify else "checked" if args.check else "written"
            print(f"proxies {done}: {len(sources)} fonts in {args.out_dir}")
        elif args.command == "substitute":
            fonts = fonts_from_gen_dir(args.gen_dir, read_manifest(args.manifest))
            data, rewritten = substitute_bundle(args.bundle.read_bytes(), fonts)
            args.output.write_bytes(data)
            if args.api_json:
                gspc_format.update_api_record(args.api_json, data)
            for gfb in rewritten:
                print(f"GFB 0x{gfb.asset_id:08x}: {fonts[gfb.asset_id].name}, {len(gfb.records)} glyphs")
        elif args.command == "overlap-pairs":
            font = GlyphFont.from_file(args.font)
            if args.text is not None:
                found = [(args.text[i] + args.text[j], worst)
                         for (i, j), worst in glyph_overlaps(font, args.text).items()]
            else:
                chars = None
                if args.charset_file or args.charset is not None:
                    chars = set(args.charset_file.read_text(encoding="utf-8") if args.charset_file
                                else args.charset)
                first: dict[int, str] = {}
                for cp, gid in font.codepoints().items():
                    first.setdefault(gid, chr(cp))
                found = []
                for (a, b), worst in overlap_pairs(font).items():
                    if chars is None:
                        found.append((first[a] + first[b], worst))
                    else:  # every character of the charset that maps to these glyphs
                        found += [(x + y, worst) for x in sorted(chars) if font.glyph_id(ord(x)) == a
                                  for y in sorted(chars) if font.glyph_id(ord(y)) == b]
            beyond = [pair for pair, worst in found if max(worst) > OVERLAP_LIMIT]
            if args.json:
                print(json.dumps({"font": font.name, "limit": OVERLAP_LIMIT, "pairs": [
                    {"pair": pair, "worst": list(worst), "beyond": max(worst) > OVERLAP_LIMIT}
                    for pair, worst in found]}, ensure_ascii=False, indent=1))
            else:
                for pair, worst in found:
                    print(f"{pair}\t{'/'.join(map(str, worst))}"
                          + ("\tbeyond the rule" if max(worst) > OVERLAP_LIMIT else ""))
                print(f"{font.name}: {len(found)} overlapping pairs, {len(beyond)} beyond "
                      f"{OVERLAP_LIMIT} levels", file=sys.stderr)
            if args.text is not None and beyond:
                return 1
        else:
            font = GlyphFont.from_file(args.font)
            if args.charset_file:
                charset = args.charset_file.read_text(encoding="utf-8")
            else:
                charset = args.charset if args.charset is not None else "".join(
                    chr(cp) for cp in font.codepoints())
            found = kerned_pairs(font, charset)
            missing = font.missing_codepoints(charset)
            if args.json:
                print(json.dumps({"font": font.name, "pairs": [
                    {"left": a, "right": b, "shift": shift} for a, b, shift in found],
                    "missing": [f"U+{cp:04X}" for cp in missing]}, ensure_ascii=False, indent=1))
            else:
                for a, b, shift in found:
                    print(f"{a}{b}\t{shift:+d}")
                print(f"{font.name}: {len(found)} kerned pairs"
                      + (f"; not in the font: {_cps(missing)}" if missing else ""), file=sys.stderr)
    except (FontError, OSError) as exc:
        print(f"gsp_fonts: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
