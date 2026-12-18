#!/usr/bin/env python3
"""The framework's glyph store: bitmap fonts and icon masks, in files of our own.

Every glyph and icon the GSP bundle draws comes from here (FONT-SOURCE.md,
"The glyph store"). Build-time tools read these files; nothing reads the
rasteriser's output any more, which only regeneration produces
(font_import.py writes it into this store through a temporary directory).

Fonts: one `.mgf` file per font (components/mosaico_fonts/glyphs/), little
endian, stdlib-only to read and write:

    "MGF1" then chunks: tag (4 ASCII bytes), u32 length, payload, zero bytes
    to the next multiple of 4. The chunks come in this order:

    HEAD  20 bytes: u16 size_px (the pixel size the glyphs were rasterised
          at), u8 bpp (bits per coverage sample: 1, 2, 4 or 8), u8 0,
          u16 line_height, i16 base_line (px from the bottom of the line box up
          to the baseline; the ascent is line_height - base_line),
          i8 underline_position, i8 underline_thickness, u16 kern_scale,
          u32 glyph_count, u32 codepoint_count
    META  UTF-8 JSON: "name" (the font's name), "origin" ({"file", "sha256"}:
          the rasteriser output the glyphs were imported from, which the GSP
          proxies name), "sourceFonts" (the outline fonts it rasterised) and
          "generator" (how)
    GLYF  glyph_count records of 16 bytes: u32 advance in 1/16 px, u32 offset
          of the glyph's samples in COVR, u16 width, u16 height, i16 x offset
          (pen to the box's left), i16 y offset (baseline up to the box's
          bottom). Glyph 0 is empty and never drawn.
    CMAP  codepoint_count records of 8 bytes: u32 codepoint, u32 glyph;
          codepoints ascending, glyphs 1 .. glyph_count - 1. A codepoint that
          is not listed is not in the font.
    KCLS  (class kerning, optional) u16 left classes L, u16 right classes R,
          glyph_count u8 left classes, glyph_count u8 right classes, L * R i8
          values, row by left class. Class 0 does not kern.
    KPRS  (pair kerning, optional) u32 n, n pairs of u16 glyphs (ascending),
          n i8 values.
          A kerning value k moves the next glyph by (k * kern_scale) >> 4
          sixteenths of a pixel.
    COVR  the coverage samples: a glyph's width * height samples row by row,
          bpp bits each, most significant bits first, rows not padded; sample
          s of b bits is coverage s * 255 / (2**b - 1).

Icon masks: one binary PGM per mask ("P5 <width> <height> 255", then width *
height bytes of 8-bit coverage, rows not padded) under
components/mosaico_core/assets/icons/masks/, described by that directory's
manifest.json (the mask generator's record: size, row stride, bytes and the
SHA-256 of the rows padded to the stride with zeros).
"""

from __future__ import annotations

import json
import re
import struct
from dataclasses import dataclass, field

MAGIC = b"MGF1"
HEAD = struct.Struct("<HBBHhbbHII")
GLYPH = struct.Struct("<IIHHhh")
CMAP_ENTRY = struct.Struct("<II")
ORDER = ("HEAD", "META", "GLYF", "CMAP", "KCLS", "KPRS", "COVR")
REQUIRED = ("HEAD", "META", "GLYF", "CMAP", "COVR")
BPPS = (1, 2, 4, 8)


class StoreError(ValueError):
    """A store file that does not follow the format."""


@dataclass
class StoredFont:
    """One `.mgf` file's content, as the tools use it."""
    name: str
    size_px: int
    bpp: int
    line_height: int
    base_line: int
    underline_position: int
    underline_thickness: int
    kern_scale: int
    # (advance in 1/16 px, coverage offset, width, height, x offset, y offset)
    glyphs: list[tuple[int, int, int, int, int, int]]
    cmap: dict[int, int]
    coverage: bytes
    kern_classes: tuple[tuple[int, ...], tuple[int, ...], tuple[int, ...], int, int] | None = None
    kern_pairs: tuple[tuple[tuple[int, int], ...], tuple[int, ...]] | None = None
    origin_file: str = ""
    origin_sha256: str = ""
    source_fonts: tuple[str, ...] = ()
    generator: str = ""
    extra: dict = field(default_factory=dict)


def _chunk(tag: str, payload: bytes) -> bytes:
    return tag.encode("ascii") + struct.pack("<I", len(payload)) + payload + bytes(-len(payload) % 4)


def encode_font(font: StoredFont) -> bytes:
    """The `.mgf` bytes of a font; the same font always gives the same bytes."""
    if font.bpp not in BPPS:
        raise StoreError(f"{font.name}: bpp {font.bpp}")
    if not font.glyphs or tuple(font.glyphs[0]) != (0, 0, 0, 0, 0, 0):
        raise StoreError(f"{font.name}: glyph 0 must be empty")
    codepoints = sorted(font.cmap)
    if any(not 0 < gid < len(font.glyphs) for gid in font.cmap.values()):
        raise StoreError(f"{font.name}: a codepoint maps past the glyphs")
    meta = {"name": font.name, "origin": {"file": font.origin_file, "sha256": font.origin_sha256},
            "sourceFonts": list(font.source_fonts), "generator": font.generator, **font.extra}
    chunks = [
        _chunk("HEAD", HEAD.pack(font.size_px, font.bpp, 0, font.line_height, font.base_line,
                                 font.underline_position, font.underline_thickness, font.kern_scale,
                                 len(font.glyphs), len(codepoints))),
        _chunk("META", json.dumps(meta, sort_keys=True, ensure_ascii=False,
                                  separators=(",", ":")).encode("utf-8")),
        _chunk("GLYF", b"".join(GLYPH.pack(*glyph) for glyph in font.glyphs)),
        _chunk("CMAP", b"".join(CMAP_ENTRY.pack(cp, font.cmap[cp]) for cp in codepoints)),
    ]
    if font.kern_classes and font.kern_pairs:
        raise StoreError(f"{font.name}: class and pair kerning at once")
    if font.kern_classes:
        left, right, values, left_count, right_count = font.kern_classes
        if len(left) != len(font.glyphs) or len(right) != len(font.glyphs):
            raise StoreError(f"{font.name}: kerning classes must cover every glyph once")
        if len(values) != left_count * right_count:
            raise StoreError(f"{font.name}: {len(values)} class values for {left_count}x{right_count}")
        chunks.append(_chunk("KCLS", struct.pack("<HH", left_count, right_count) + bytes(left)
                             + bytes(right) + struct.pack(f"<{len(values)}b", *values)))
    if font.kern_pairs:
        pairs, values = font.kern_pairs
        if len(pairs) != len(values) or list(pairs) != sorted(pairs):
            raise StoreError(f"{font.name}: kerning pairs must be sorted, one value each")
        chunks.append(_chunk("KPRS", struct.pack("<I", len(pairs))
                             + b"".join(struct.pack("<HH", a, b) for a, b in pairs)
                             + struct.pack(f"<{len(values)}b", *values)))
    chunks.append(_chunk("COVR", bytes(font.coverage)))
    return MAGIC + b"".join(chunks)


def decode_font(data: bytes, what: str = "font") -> StoredFont:
    """A `.mgf` file's content; refuses anything the format does not allow."""
    if data[:4] != MAGIC:
        raise StoreError(f"{what}: not a glyph store font (MGF1)")
    chunks: dict[str, bytes] = {}
    offset = 4
    while offset < len(data):
        if offset + 8 > len(data):
            raise StoreError(f"{what}: truncated chunk header")
        tag = data[offset:offset + 4].decode("ascii", "replace")
        length = struct.unpack_from("<I", data, offset + 4)[0]
        start, end = offset + 8, offset + 8 + length
        if end > len(data):
            raise StoreError(f"{what}: chunk {tag} runs past the file")
        if tag not in ORDER or tag in chunks or \
                any(ORDER.index(seen) > ORDER.index(tag) for seen in chunks):
            raise StoreError(f"{what}: unexpected chunk {tag}")
        chunks[tag] = data[start:end]
        padding = data[end:end + (-length % 4)]
        if len(padding) != -length % 4 or any(padding):
            raise StoreError(f"{what}: chunk {tag} is not padded with zeros")
        offset = end + len(padding)
    missing = [tag for tag in REQUIRED if tag not in chunks]
    if missing:
        raise StoreError(f"{what}: missing chunks {missing}")
    if len(chunks["HEAD"]) != HEAD.size:
        raise StoreError(f"{what}: HEAD is {len(chunks['HEAD'])} bytes")
    (size_px, bpp, reserved, line_height, base_line, underline_position, underline_thickness,
     kern_scale, glyph_count, codepoint_count) = HEAD.unpack(chunks["HEAD"])
    if bpp not in BPPS or reserved:
        raise StoreError(f"{what}: bpp {bpp}, reserved {reserved}")
    meta = json.loads(chunks["META"].decode("utf-8"))
    if len(chunks["GLYF"]) != GLYPH.size * glyph_count or glyph_count < 1:
        raise StoreError(f"{what}: GLYF holds {len(chunks['GLYF'])} bytes for {glyph_count} glyphs")
    glyphs = [GLYPH.unpack_from(chunks["GLYF"], GLYPH.size * index) for index in range(glyph_count)]
    if len(chunks["CMAP"]) != CMAP_ENTRY.size * codepoint_count:
        raise StoreError(f"{what}: CMAP holds {len(chunks['CMAP'])} bytes for {codepoint_count} codepoints")
    entries = [CMAP_ENTRY.unpack_from(chunks["CMAP"], CMAP_ENTRY.size * index)
               for index in range(codepoint_count)]
    if any(a[0] >= b[0] for a, b in zip(entries, entries[1:])) or \
            any(not 0 < gid < glyph_count for _, gid in entries):
        raise StoreError(f"{what}: CMAP is not ascending or maps past the glyphs")
    coverage = chunks["COVR"]
    for index, (adv, offset, width, height, _x, _y) in enumerate(glyphs):
        if offset + (width * height * bpp + 7) // 8 > len(coverage):
            raise StoreError(f"{what}: glyph {index} runs past COVR")
    font = StoredFont(
        name=meta.pop("name"), size_px=size_px, bpp=bpp, line_height=line_height,
        base_line=base_line, underline_position=underline_position,
        underline_thickness=underline_thickness, kern_scale=kern_scale, glyphs=glyphs,
        cmap=dict(entries), coverage=coverage)
    origin = meta.pop("origin", {}) or {}
    font.origin_file, font.origin_sha256 = origin.get("file", ""), origin.get("sha256", "")
    font.source_fonts = tuple(meta.pop("sourceFonts", ()))
    font.generator = meta.pop("generator", "")
    font.extra = meta
    if "KCLS" in chunks:
        block = chunks["KCLS"]
        left_count, right_count = struct.unpack_from("<HH", block, 0)
        size = 4 + 2 * glyph_count + left_count * right_count
        if len(block) != size:
            raise StoreError(f"{what}: KCLS is {len(block)} bytes, {size} expected")
        left = tuple(block[4:4 + glyph_count])
        right = tuple(block[4 + glyph_count:4 + 2 * glyph_count])
        values = struct.unpack_from(f"<{left_count * right_count}b", block, 4 + 2 * glyph_count)
        if max(left + (0,)) > left_count or max(right + (0,)) > right_count:
            raise StoreError(f"{what}: a kerning class beyond the class counts")
        font.kern_classes = (left, right, tuple(values), left_count, right_count)
    if "KPRS" in chunks:
        block = chunks["KPRS"]
        count = struct.unpack_from("<I", block, 0)[0]
        if len(block) != 4 + 5 * count:
            raise StoreError(f"{what}: KPRS is {len(block)} bytes for {count} pairs")
        ids = struct.unpack_from(f"<{2 * count}H", block, 4)
        pairs = tuple(zip(ids[0::2], ids[1::2]))
        if list(pairs) != sorted(pairs):
            raise StoreError(f"{what}: KPRS pairs are not ascending")
        font.kern_pairs = (pairs, struct.unpack_from(f"<{count}b", block, 4 + 4 * count))
    return font


# --- icon masks ------------------------------------------------------------------

_PGM = re.compile(rb"P5\s+(\d+)\s+(\d+)\s+(\d+)\s")


def encode_mask(width: int, height: int, pixels: bytes) -> bytes:
    """A binary PGM of an 8-bit coverage mask, rows not padded."""
    if len(pixels) != width * height:
        raise StoreError(f"{width}x{height} mask with {len(pixels)} bytes")
    return f"P5\n{width} {height}\n255\n".encode("ascii") + bytes(pixels)


def decode_mask(data: bytes, what: str = "mask") -> tuple[int, int, bytes]:
    """(width, height, pixels) of a binary PGM mask written by encode_mask()."""
    match = _PGM.match(data)
    if not match or int(match.group(3)) != 255:
        raise StoreError(f"{what}: not an 8-bit binary PGM")
    width, height = int(match.group(1)), int(match.group(2))
    pixels = data[match.end():]
    if len(pixels) != width * height:
        raise StoreError(f"{what}: {len(pixels)} bytes for {width}x{height}")
    return width, height, pixels
