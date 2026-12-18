#!/usr/bin/env python3
"""What the font tools know about gspc's output, and nothing else.

gspc (the version tools/gsp_tools.lock.json pins) compiles a scene into a GSPB
bundle whose font members are GFB1 font packs, and records what it compiled in
`<scene>.execution.json` and `<scene>.api.json`. Neither container is
documented. The glyph store (glyph_store.py) and
the substitution (gsp_fonts.py) are written against this module only - its
classes, field names and helpers - so a gspc that changes a layout, a record
or its replacement glyph is followed here and in this module's tests
(tools/test_gsp_fonts.py, GspcFormatTests).

- GFB1: one font at one pixel size. A header, then four sections: metrics,
  glyph records, a codepoint map (a direct table for U+0020..U+007E, then
  (codepoint, glyph) pairs) and an 8-bit atlas of pages. gspc makes '?' the
  replacement glyph a runtime string draws for a codepoint outside the pack.
- GSPB: a bundle of members, each with a kind, an id and a name hash; members
  are 64-byte aligned in their original order.
- Both carry a CRC-32 of the whole file computed with the CRC field (offset 12)
  zeroed.

Standard library only: the substitution runs in the ESP-IDF Python at build
time.
"""

from __future__ import annotations

import json
import struct
import zlib
from dataclasses import dataclass
from pathlib import Path


class FormatError(ValueError):
    """A gspc container or record the tools cannot read, or a pack they cannot write."""


SEC_METRICS, SEC_GLYPHS, SEC_CMAP, SEC_ATLAS = 0x0201, 0x0202, 0x0203, 0x0204
MEMBER_GFB = 3  # low half of a GSPB member kind; the high half numbers the fonts
GFB_VERSION = (1, 2)
# page, atlas x, atlas y, width, height, bearing x, top above the baseline,
# advance, reserved
GLYPH_RECORD = struct.Struct("<HHHBBbbHI")
# A record's atlas place, its glyph metrics (width, height, bearing x, top,
# advance) and the field gspc fills that a rewritten record keeps.
RECORD_PLACE = slice(0, 3)
RECORD_METRICS = slice(3, 8)
RECORD_KEPT = 8
# The limits of a record's metrics: u8 box, int8 bearing and top, u16 advance.
BOX_MAX, BEARING_RANGE, ADVANCE_MAX = 255, (-128, 127), 0xFFFF
MAX_GLYPHS = 0xFFFF
# px size, ascent, descent (negative), line height, baseline (the ascent),
# two fields gspc sets to 0 and 1, glyph count, replacement glyph, reserved
METRICS = struct.Struct("<HhhHhHHHHHHH")
M_PX_SIZE, M_GLYPH_COUNT, M_REPLACEMENT = 0, 7, 8
M_LINE = slice(1, 5)  # ascent, descent, line height, baseline
DIRECT_FIRST = 0x20
ASCII_DIRECT = 95  # the codepoint map starts with glyphs for U+0020..U+007E
REPLACEMENT_CODEPOINT = 0x3F  # gspc's replacement glyph is the pack's '?'
PAGE_HEADER = 64
ALIGN = 64
ATLAS_MIN_WIDTH = 64


def _align(value: int, to: int) -> int:
    return (value + to - 1) // to * to


def _with_crc(data: bytearray) -> bytes:
    data[12:16] = b"\0\0\0\0"
    struct.pack_into("<I", data, 12, zlib.crc32(data))
    return bytes(data)


def _check_crc(data: bytes, what: str) -> None:
    zeroed = bytearray(data)
    zeroed[12:16] = b"\0\0\0\0"
    if zlib.crc32(zeroed) != struct.unpack_from("<I", data, 12)[0]:
        raise FormatError(f"{what}: CRC mismatch")


def glyph_record(width: int, height: int, bearing_x: int, top: int, advance: int) -> list[int]:
    """A glyph record without an atlas place yet."""
    return [0, 0, 0, width, height, bearing_x, top, advance, 0]


def record_fits(record: list[int]) -> bool:
    """Whether a record's metrics fit the GFB record's fields."""
    width, height, bearing_x, top, advance = record[RECORD_METRICS]
    low, high = BEARING_RANGE
    return (0 <= width <= BOX_MAX and 0 <= height <= BOX_MAX and low <= bearing_x <= high
            and low <= top <= high and 0 <= advance <= ADVANCE_MAX)


def pack_atlas(boxes: dict[int, tuple[int, int]],
               min_width: int) -> tuple[int, int, dict[int, tuple[int, int]]]:
    """Shelf-pack glyph boxes into one page, 1 px apart as gspc does."""
    width = ATLAS_MIN_WIDTH
    while width < max([min_width] + [w + 1 for w, _ in boxes.values()]):
        width *= 2
    x = y = shelf = 0
    places = {}
    for index in sorted(boxes, key=lambda i: (-boxes[i][1], -boxes[i][0], i)):
        w, h = boxes[index]
        if x + w > width:
            x, y, shelf = 0, y + shelf + 1, 0
        places[index] = (x, y)
        x += w + 1
        shelf = max(shelf, h)
    return width, y + shelf, places


@dataclass
class Gfb:
    """A gspc font pack: one (font, size) with its glyph records and A8 atlas."""
    version: tuple[int, int]
    profile_id: int
    asset_id: int
    reserved: int
    metrics: list[int]
    records: list[list[int]]
    direct: list[int]
    extended: list[tuple[int, int]]
    pages: list[tuple[int, int, bytes]]
    section_flags: dict[int, int]

    @classmethod
    def parse(cls, data: bytes) -> "Gfb":
        if data[:4] != b"GFB1" or len(data) < 0x20:
            raise FormatError("not a GFB1 font pack")
        major, minor, size, _, count, profile, asset, reserved = struct.unpack_from("<HHIIIIII", data, 4)
        if (major, minor) != GFB_VERSION or size != len(data):
            raise FormatError(f"GFB 0x{asset:08x}: unsupported version {major}.{minor} or size")
        _check_crc(data, f"GFB 0x{asset:08x}")
        sections = {}
        for index in range(count):
            kind, flags, offset, length, items = struct.unpack_from("<HHIII", data, 0x20 + 16 * index)
            if offset + length > len(data):
                raise FormatError(f"GFB 0x{asset:08x}: section 0x{kind:04x} out of bounds")
            sections[kind] = (flags, offset, length, items)
        if set(sections) != {SEC_METRICS, SEC_GLYPHS, SEC_CMAP, SEC_ATLAS}:
            raise FormatError(f"GFB 0x{asset:08x}: unexpected sections {sorted(sections)}")
        _, offset, length, _ = sections[SEC_METRICS]
        metrics = list(METRICS.unpack_from(data, offset))
        _, offset, length, glyph_count = sections[SEC_GLYPHS]
        records = [list(GLYPH_RECORD.unpack_from(data, offset + 16 * k)) for k in range(glyph_count)]
        _, offset, length, _ = sections[SEC_CMAP]
        if length < 2 * ASCII_DIRECT or (length - 2 * ASCII_DIRECT) % 6:
            raise FormatError(f"GFB 0x{asset:08x}: malformed codepoint map")
        direct = list(struct.unpack_from(f"<{ASCII_DIRECT}H", data, offset))
        extended = [struct.unpack_from("<IH", data, offset + 2 * ASCII_DIRECT + 6 * k)
                    for k in range((length - 2 * ASCII_DIRECT) // 6)]
        _, offset, length, page_count = sections[SEC_ATLAS]
        pages, cursor = [], offset
        for _ in range(page_count):
            data_offset, width, height = struct.unpack_from("<IHH", data, cursor)
            if data_offset != PAGE_HEADER or any(data[cursor + 8:cursor + PAGE_HEADER]):
                raise FormatError(f"GFB 0x{asset:08x}: unknown atlas page header")
            start = cursor + PAGE_HEADER
            pages.append((width, height, data[start:start + width * height]))
            cursor = start + width * (height + 1)  # gspc keeps one spare zero row
        if cursor != offset + length:
            raise FormatError(f"GFB 0x{asset:08x}: unknown atlas page layout")
        gfb = cls((major, minor), profile, asset, reserved, metrics, records, direct,
                  [tuple(entry) for entry in extended],
                  pages, {kind: flags for kind, (flags, *_rest) in sections.items()})
        if metrics[M_GLYPH_COUNT] != glyph_count or metrics[M_REPLACEMENT] >= max(glyph_count, 1):
            raise FormatError(f"GFB 0x{asset:08x}: glyph count or replacement glyph out of range")
        return gfb

    @property
    def px_size(self) -> int:
        return self.metrics[M_PX_SIZE]

    @property
    def replacement(self) -> int:
        return self.metrics[M_REPLACEMENT]

    def glyph_codepoints(self) -> dict[int, list[int]]:
        """The codepoints of every glyph; direct slots pointing at the replacement are misses."""
        out: dict[int, list[int]] = {}
        for index, glyph in enumerate(self.direct):
            if glyph != self.replacement or DIRECT_FIRST + index == REPLACEMENT_CODEPOINT:
                out.setdefault(glyph, []).append(DIRECT_FIRST + index)
        for codepoint, glyph in self.extended:
            out.setdefault(glyph, []).append(codepoint)
        return out

    def glyph_bitmap(self, index: int) -> bytes:
        page, x, y, w, h = self.records[index][:5]
        width, _, pixels = self.pages[page]
        return b"".join(pixels[(y + row) * width + x:(y + row) * width + x + w] for row in range(h))

    def with_glyphs(self, glyphs: list[tuple[list[int], bytes]], *, replacement: int,
                    ascent: int, descent: int, line_height: int) -> "Gfb":
        """This pack with other glyphs: `glyphs` are (record, coverage) in glyph order,
        records without an atlas place; the atlas is packed again into one page.

        The codepoint map keeps its glyph numbers, except that direct slots which
        showed the old replacement (a miss) show `replacement`; `ascent` and
        `descent` (negative) are relative to the pack's baseline.
        """
        drawn = {index: (record[3], record[4]) for index, (record, _) in enumerate(glyphs)
                 if record[3] and record[4]}
        width, height, places = pack_atlas(drawn, self.pages[0][0] if self.pages else ATLAS_MIN_WIDTH)
        atlas = bytearray(width * height)
        records = []
        for index, (record, coverage) in enumerate(glyphs):
            record = list(record)
            if index in drawn:
                (x, y), (w, h) = places[index], drawn[index]
                record[RECORD_PLACE] = [0, x, y]
                for row in range(h):
                    atlas[(y + row) * width + x:(y + row) * width + x + w] = coverage[row * w:(row + 1) * w]
            records.append(record)
        direct = list(self.direct)
        if replacement != self.replacement:
            direct = [replacement if glyph == self.replacement
                      and DIRECT_FIRST + slot != REPLACEMENT_CODEPOINT else glyph
                      for slot, glyph in enumerate(direct)]
        metrics = list(self.metrics)
        metrics[M_LINE] = [ascent, descent, line_height, ascent]
        metrics[M_GLYPH_COUNT] = len(records)
        metrics[M_REPLACEMENT] = replacement
        return Gfb(self.version, self.profile_id, self.asset_id, self.reserved, metrics, records,
                   direct, list(self.extended), [(width, height, bytes(atlas))],
                   dict(self.section_flags))

    def to_bytes(self) -> bytes:
        metrics = METRICS.pack(*self.metrics)
        records = b"".join(GLYPH_RECORD.pack(*record) for record in self.records)
        cmap = struct.pack(f"<{ASCII_DIRECT}H", *self.direct) + b"".join(
            struct.pack("<IH", cp, glyph) for cp, glyph in self.extended)
        atlas = b"".join(struct.pack("<IHH", PAGE_HEADER, width, height) + bytes(PAGE_HEADER - 8)
                         + pixels + bytes(width) for width, height, pixels in self.pages)
        header_end = 0x20 + 16 * 4
        layout, cursor = [], header_end
        for kind, blob, items in ((SEC_METRICS, metrics, 0), (SEC_GLYPHS, records, len(self.records)),
                                  (SEC_CMAP, cmap, 0), (SEC_ATLAS, atlas, len(self.pages))):
            cursor = _align(cursor, ALIGN if kind == SEC_ATLAS else 8)
            layout.append((kind, cursor, blob, items))
            cursor += len(blob)
        size = _align(cursor, ALIGN)
        out = bytearray(size)
        struct.pack_into("<4sHHIIIIII", out, 0, b"GFB1", *self.version, size, 0, 4,
                         self.profile_id, self.asset_id, self.reserved)
        for index, (kind, offset, blob, items) in enumerate(layout):
            struct.pack_into("<HHIII", out, 0x20 + 16 * index, kind, self.section_flags.get(kind, 0),
                             offset, len(blob), items)
            out[offset:offset + len(blob)] = blob
        return _with_crc(out)


@dataclass
class GspbMember:
    kind: int
    member_id: int
    name_hash: int
    reserved: int
    data: bytes

    @property
    def is_font_pack(self) -> bool:
        return self.kind & 0xFFFF == MEMBER_GFB


@dataclass
class Gspb:
    """A GSPB bundle. Members keep their kind, id and name hash when rewritten."""
    version: tuple[int, int]
    profile_id: int
    content_id: int
    reserved: int
    members: list[GspbMember]

    @classmethod
    def parse(cls, data: bytes) -> "Gspb":
        if data[:4] != b"GSPB" or len(data) < 0x20:
            raise FormatError("not a GSPB bundle")
        major, minor, size, _, count, profile, content, reserved = struct.unpack_from("<HHIIIIII", data, 4)
        if size != len(data):
            raise FormatError("GSPB size field does not match the file")
        _check_crc(data, "GSPB")
        members = []
        for index in range(count):
            kind, offset, length, member_id, name_hash, member_reserved = struct.unpack_from(
                "<IIIIII", data, 0x20 + 24 * index)
            if offset % ALIGN or offset + length > len(data):
                raise FormatError(f"GSPB member {index} out of bounds")
            members.append(GspbMember(kind, member_id, name_hash, member_reserved,
                                      data[offset:offset + length]))
        return cls((major, minor), profile, content, reserved, members)

    def font_packs(self) -> list[GspbMember]:
        return [member for member in self.members if member.is_font_pack]

    def to_bytes(self) -> bytes:
        """Members 64-byte aligned in their original order, as gspc lays them out."""
        out = bytearray(_align(0x20 + 24 * len(self.members), ALIGN))
        for index, member in enumerate(self.members):
            offset = _align(len(out), ALIGN)
            out += bytes(offset - len(out))
            struct.pack_into("<IIIIII", out, 0x20 + 24 * index, member.kind, offset,
                             len(member.data), member.member_id, member.name_hash, member.reserved)
            out += member.data
        struct.pack_into("<4sHHIIIIII", out, 0, b"GSPB", *self.version, len(out), 0,
                         len(self.members), self.profile_id, self.content_id, self.reserved)
        return _with_crc(out)


# --- gspc's records ----------------------------------------------------------------

@dataclass(frozen=True)
class CompiledFont:
    """One font pack as a scene's `<scene>.execution.json` lists it."""
    record: str      # the execution record's file name
    asset_id: int
    source: str      # the font file gspc rasterised
    size_px: int
    charset: str
    glyph_count: int


def compiled_fonts(gen_dir: Path) -> list[CompiledFont]:
    """Every font pack of every execution record gspc wrote under `gen_dir`, in
    record order; a linked bundle lists its shared packs in every scene."""
    records = sorted(Path(gen_dir).rglob("*.execution.json"))
    if not records:
        raise FormatError(f"{gen_dir}: no gspc *.execution.json records")
    return [CompiledFont(record.name, int(entry["asset_id"], 16), entry["source"], entry["size_px"],
                         entry["charset"], entry["glyph_count"])
            for record in records
            for entry in json.loads(record.read_text(encoding="utf-8")).get("fonts", [])]


def update_api_record(path: Path, bundle: bytes) -> None:
    """Point a scene's `<scene>.api.json` at a rewritten bundle: its size and CRC-32."""
    record = json.loads(path.read_text(encoding="utf-8"))
    record["artifact"].update(bytes=len(bundle), crc32=f"0x{zlib.crc32(bundle):08x}")
    path.write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
