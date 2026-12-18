#!/usr/bin/env python3
"""Import the rasteriser's output into the glyph store (regeneration only).

The framework's fonts are rasterised by lv_font_conv, an external tool pinned
in font_manifest.json (1.5.3, `--format lvgl --bpp 4 --no-compress`) and in
conversation_font_manifest.json (the conversation font's CBIN pipeline). Its
output is read only here, when a font is regenerated: generate_fonts.mjs and
generate_conversation_font.mjs run the converter into a temporary directory
and this tool writes (or, with --verify, compares) the glyph store's `.mgf`
file. No build reads the converter's output.

Two input forms:

- `c`: the C source lv_font_conv writes with `--format lvgl`, read as the
  converter emits it (its preprocessor branches for the version below, the
  glyph descriptors, the codepoint maps, the class or pair kerning and the
  packed bitmap);
- `cbin`: the conversation font's CBIN, the same tables serialised with 32-bit
  offsets in place of pointers.

A codepoint map entry is resolved as the fonts' reader resolves it (the first
map whose range holds the codepoint decides, and a sparse lookup that misses
there ends the search), so the store's flat codepoint table gives every
codepoint the glyph it had. The pixel data, metrics and kerning are copied
unchanged; the proxies name the imported file (`origin`).

Derived from lv_font_conv's output format and LVGL 9.5's reader of it
(src/font/fmt_txt/lv_font_fmt_txt.c), MIT licence, Copyright (c) 2025 LVGL Kft
(see THIRD_PARTY_NOTICES.md).
"""

from __future__ import annotations

import argparse
import hashlib
import re
import struct
import sys
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import glyph_store  # noqa: E402

# The converter output's version branches follow this reader version.
READER_VERSION = (9, 5, 0)
# The CBIN's 32-bit serialisation: font header, descriptor, codepoint map and
# glyph record sizes.
CBIN_FONT32_SIZE, CBIN_DSC32_SIZE, CBIN_CMAP32_SIZE = 36, 24, 20
CBIN_GLYPH_SIZE = 16
BPPS = (1, 2, 4, 8)

CMAP_FORMAT0_FULL, CMAP_SPARSE_FULL, CMAP_FORMAT0_TINY, CMAP_SPARSE_TINY = range(4)
CMAP_TYPES = {
    "LV_FONT_FMT_TXT_CMAP_FORMAT0_FULL": CMAP_FORMAT0_FULL,
    "LV_FONT_FMT_TXT_CMAP_SPARSE_FULL": CMAP_SPARSE_FULL,
    "LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY": CMAP_FORMAT0_TINY,
    "LV_FONT_FMT_TXT_CMAP_SPARSE_TINY": CMAP_SPARSE_TINY,
}


class FontImportError(ValueError):
    """Converter output the importer refuses."""


# --- the C source -------------------------------------------------------------------

def _preprocess(text: str, version: tuple[int, int, int]) -> str:
    """Resolve the preprocessor conditionals the converter emits for one reader version."""
    defines = {"LVGL_VERSION_MAJOR": version[0], "LVGL_VERSION_MINOR": version[1],
               "LVGL_VERSION_PATCH": version[2], "LV_LVGL_H_INCLUDE_SIMPLE": 1}

    def evaluate(expression: str) -> bool:
        expression = re.sub(r"/\*.*?\*/", " ", expression)
        expression = re.sub(
            r"LV_VERSION_CHECK\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)",
            lambda m: "1" if version >= tuple(int(v) for v in m.groups()) else "0",
            expression)
        expression = re.sub(r"defined\s*\(?\s*(\w+)\s*\)?",
                            lambda m: "1" if m.group(1) in defines else "0", expression)
        expression = re.sub(r"[A-Za-z_]\w*", lambda m: str(int(defines.get(m.group(0), 0))),
                            expression)
        expression = (expression.replace("&&", " and ").replace("||", " or ")
                      .replace("!=", " __ne__ ").replace("!", " not ").replace(" __ne__ ", "!="))
        if not re.fullmatch(r"[\d\s()<>=!andortn]*", expression):
            raise FontImportError(f"unsupported preprocessor expression: {expression!r}")
        return bool(eval(expression, {"__builtins__": {}}, {}))  # noqa: S307 - digits and operators only

    output, stack = [], []  # stack of (taking, any_branch_taken)
    for line in text.splitlines():
        stripped = line.strip()
        if not stripped.startswith("#"):
            if all(taking for taking, _ in stack):
                output.append(line)
            continue
        directive, _, rest = stripped[1:].strip().partition(" ")
        rest = re.sub(r"/\*.*?\*/", "", rest).strip()
        active = all(taking for taking, _ in stack)
        if directive in ("if", "ifdef", "ifndef"):
            if directive == "if":
                value = evaluate(rest)
            else:
                value = (rest in defines) == (directive == "ifdef")
            stack.append((value, value))
        elif directive == "elif":
            _, taken = stack.pop()
            value = not taken and evaluate(rest)
            stack.append((value, taken or value))
        elif directive == "else":
            _, taken = stack.pop()
            stack.append((not taken, True))
        elif directive == "endif":
            stack.pop()
        elif directive == "define" and active:
            name, _, value = rest.partition(" ")
            defines[name] = int(value, 0) if value.strip().lstrip("-").isdigit() else 1
    if stack:
        raise FontImportError("unbalanced preprocessor conditionals")
    return "\n".join(output)


def _integers(body: str) -> list[int]:
    return [int(token, 0) for token in re.findall(r"-?(?:0[xX][0-9a-fA-F]+|\d+)", body)]


def _designated(body: str) -> dict[str, str]:
    return {key: value.strip() for key, value in re.findall(r"\.(\w+)\s*=\s*([^,}]+)", body)}


@dataclass(frozen=True)
class Cmap:
    range_start: int
    range_length: int
    glyph_id_start: int
    unicode_list: tuple[int, ...] | None
    glyph_id_ofs_list: tuple[int, ...] | None
    list_length: int
    type: int


def _bsearch(key, items, compare) -> int:
    """The reader's binary search: the index it returns, or -1."""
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


def resolve(cmaps: list[Cmap], letter: int) -> int:
    """The glyph a codepoint map list gives a codepoint, 0 when none: the first map
    whose range holds it decides, and a sparse lookup that misses there ends the search."""
    if letter == 0:
        return 0
    for cmap in cmaps:
        rcp = (letter - cmap.range_start) & 0xFFFFFFFF
        if rcp >= cmap.range_length:
            continue
        if cmap.type == CMAP_FORMAT0_TINY:
            return (cmap.glyph_id_start + rcp) & 0xFFFFFFFF
        if cmap.type == CMAP_FORMAT0_FULL:
            offset = cmap.glyph_id_ofs_list[rcp]
            if offset == 0 and letter != cmap.range_start:
                continue
            return cmap.glyph_id_start + offset
        key = rcp & 0xFFFF  # the search key is 16 bits
        index = _bsearch(key, cmap.unicode_list, lambda a, b: a - b)
        if index < 0:
            return 0
        if cmap.type == CMAP_SPARSE_TINY:
            return cmap.glyph_id_start + index
        return cmap.glyph_id_start + cmap.glyph_id_ofs_list[index]
    return 0


def flat_cmap(cmaps: list[Cmap]) -> dict[int, int]:
    """Every codepoint the maps resolve to a glyph, with its glyph, ascending."""
    candidates = set()
    for cmap in cmaps:
        if cmap.unicode_list is None:
            candidates.update(range(cmap.range_start, cmap.range_start + cmap.range_length))
        else:
            candidates.update(cmap.range_start + rcp for rcp in cmap.unicode_list[:cmap.list_length])
    resolved = {cp: resolve(cmaps, cp) for cp in sorted(candidates)}
    return {cp: gid for cp, gid in resolved.items() if gid}


def _checked(font: glyph_store.StoredFont, cmaps: list[Cmap]) -> glyph_store.StoredFont:
    if not font.glyphs or tuple(font.glyphs[0]) != (0, 0, 0, 0, 0, 0):
        raise FontImportError("glyph 0 must be the reserved empty glyph")
    for gid, (_adv, offset, width, height, _x, _y) in enumerate(font.glyphs[1:], 1):
        if offset + (width * height * font.bpp + 7) // 8 > len(font.coverage):
            raise FontImportError(f"glyph {gid} bitmap runs past the bitmap")
    if font.kern_classes:
        left, right, values, left_count, right_count = font.kern_classes
        if len(values) != left_count * right_count:
            raise FontImportError("kern class values do not match the class counts")
        if len(left) < len(font.glyphs) or len(right) < len(font.glyphs):
            raise FontImportError("kern class mappings do not cover every glyph")
        if any(left[len(font.glyphs):]) or any(right[len(font.glyphs):]):
            raise FontImportError("kern class mappings name glyphs the font lacks")
        font.kern_classes = (left[:len(font.glyphs)], right[:len(font.glyphs)], values,
                             left_count, right_count)
    if font.kern_pairs:
        pairs, values = font.kern_pairs
        if len(pairs) != len(values):
            raise FontImportError("kern pair values do not match the pairs")
        if list(pairs) != sorted(pairs):
            raise FontImportError("kern pairs are not sorted; the reader searches them")
    font.cmap = flat_cmap(cmaps)
    stray = [cp for cp, gid in font.cmap.items() if gid >= len(font.glyphs)]
    if stray:
        raise FontImportError(f"codepoints map past the glyph descriptors: {stray[:4]}")
    return font


def from_c_source(text: str, version=READER_VERSION) -> glyph_store.StoredFont:
    """A `--format lvgl --no-compress` C source, as the store holds it."""
    size = re.search(r"^\s*\*\s*Size:\s*(\d+)\s*px", text, re.M)
    if not size:
        raise FontImportError("no `Size: N px` header; not converter output")
    code = re.sub(r"/\*.*?\*/|//[^\n]*", " ", _preprocess(text, version), flags=re.S)
    arrays = {name: body for name, body in re.findall(
        r"\b(\w+)\s*\[\s*\]\s*=\s*\{(.*?)\}\s*;", code, re.S)}
    structs = {name: body for name, body in re.findall(
        r"\b(?:lv_font_fmt_txt_\w+_t|lv_font_t)\s+(\w+)\s*=\s*\{(.*?)\}\s*;", code, re.S)}
    try:
        dsc = _designated(structs["font_dsc"])
        public = [(name, body) for name, body in structs.items()
                  if name not in ("font_dsc", "kern_classes", "kern_pairs")]
        if len(public) != 1:
            raise FontImportError(f"expected one font, found {[n for n, _ in public]}")
        name, public_body = public[0]
        fields = _designated(public_body)
        glyphs = []
        for body in re.findall(r"\{([^{}]*)\}", arrays["glyph_dsc"]):
            g = {key: int(value, 0) for key, value in _designated(body).items()}
            glyphs.append((g["adv_w"], g["bitmap_index"], g["box_w"], g["box_h"], g["ofs_x"], g["ofs_y"]))
        cmaps = []
        for body in re.findall(r"\{([^{}]*)\}", arrays["cmaps"]):
            c = _designated(body)
            length = int(c["list_length"], 0) & 0xFFFF  # 16 bits in the reader
            lists = {}
            for key in ("unicode_list", "glyph_id_ofs_list"):
                lists[key] = None if c[key] == "NULL" else tuple(_integers(arrays[c[key]]))
            if lists["unicode_list"] is not None:
                lists["unicode_list"] = lists["unicode_list"][:length]
            cmaps.append(Cmap(
                int(c["range_start"], 0), int(c["range_length"], 0) & 0xFFFF,
                int(c["glyph_id_start"], 0) & 0xFFFF, lists["unicode_list"],
                lists["glyph_id_ofs_list"], length, CMAP_TYPES[c["type"]]))
    except KeyError as exc:
        raise FontImportError(f"not converter output: missing {exc}") from None
    if int(dsc.get("bitmap_format", "0"), 0) != 0:
        raise FontImportError("compressed bitmaps are not supported; generate with --no-compress")
    if int(dsc.get("stride", "0"), 0) != 0:
        raise FontImportError("row-aligned bitmaps (stride) are not supported")
    if fields.get("subpx", "LV_FONT_SUBPX_NONE") != "LV_FONT_SUBPX_NONE":
        raise FontImportError("subpixel fonts are not supported")
    if int(fields.get("static_bitmap", "0"), 0):
        raise FontImportError("static-bitmap fonts are not supported")
    if fields.get("fallback", "NULL") != "NULL":
        raise FontImportError("fonts with a fallback are not supported")
    if fields.get("kerning", "LV_FONT_KERNING_NORMAL") not in ("LV_FONT_KERNING_NORMAL", "0"):
        raise FontImportError("fonts with kerning switched off are not supported")
    if int(dsc["cmap_num"], 0) != len(cmaps):
        raise FontImportError(f"cmap_num {dsc['cmap_num']} does not match {len(cmaps)} maps")
    bpp = int(dsc["bpp"], 0)
    if bpp not in BPPS:
        raise FontImportError(f"unsupported bpp {bpp}")
    opts = re.search(r"^\s*\*\s*Opts:(.*)$", text, re.M)
    font = glyph_store.StoredFont(
        name=name, size_px=int(size.group(1)), bpp=bpp,
        line_height=int(fields["line_height"], 0), base_line=int(fields["base_line"], 0),
        underline_position=int(fields.get("underline_position", "0"), 0),
        underline_thickness=int(fields.get("underline_thickness", "0"), 0),
        kern_scale=int(dsc["kern_scale"], 0) & 0xFFFF, glyphs=glyphs, cmap={},
        coverage=bytes(_integers(arrays["glyph_bitmap"])),
        source_fonts=tuple(Path(n).name for n in re.findall(r"--font\s+(\S+)", opts.group(1) if opts else "")))
    kern_dsc = dsc["kern_dsc"]
    if kern_dsc != "NULL":
        target = _designated(structs[kern_dsc.lstrip("&")])
        if int(dsc["kern_classes"], 0):
            font.kern_classes = (
                tuple(_integers(arrays[target["left_class_mapping"]])),
                tuple(_integers(arrays[target["right_class_mapping"]])),
                tuple(_integers(arrays[target["class_pair_values"]])),
                int(target["left_class_cnt"], 0), int(target["right_class_cnt"], 0))
        else:
            if int(target["glyph_ids_size"], 0) not in (0, 1):
                raise FontImportError("invalid kern pair glyph_ids_size")
            ids = _integers(arrays[target["glyph_ids"]])
            count = int(target["pair_cnt"], 0)
            font.kern_pairs = (tuple(zip(ids[0:2 * count:2], ids[1:2 * count:2])),
                               tuple(_integers(arrays[target["values"]]))[:count])
    return _checked(font, cmaps)


def from_cbin(data: bytes, name: str, size_px: int) -> glyph_store.StoredFont:
    """The conversation font's CBIN, as the store holds it. The glyph count is not
    stored: it is the highest glyph the codepoint maps resolve to, plus one."""
    if len(data) < CBIN_FONT32_SIZE:
        raise FontImportError(f"{name}: {len(data)} bytes is shorter than a CBIN header")
    line_height, base_line = struct.unpack_from("<II", data, 12)
    flags, underline_position, underline_thickness = struct.unpack_from("<Bbb", data, 20)
    dsc_offset = struct.unpack_from("<I", data, 24)[0]
    if not 0 < line_height <= 128 or base_line > line_height:
        raise FontImportError(f"{name}: line height {line_height}, base line {base_line}")
    if flags & 0x03:
        raise FontImportError(f"{name}: subpixel fonts are not supported")
    if flags & 0x04:
        raise FontImportError(f"{name}: fonts with kerning switched off are not supported")
    if flags & 0x08:
        raise FontImportError(f"{name}: static-bitmap fonts are not supported")
    if dsc_offset + CBIN_DSC32_SIZE > len(data):
        raise FontImportError(f"{name}: the font descriptor is out of bounds")
    base = data[dsc_offset:]
    bitmap_offset, glyph_offset, cmaps_offset, kern_offset = struct.unpack_from("<IIII", base, 0)
    kern_scale, packed = struct.unpack_from("<HH", base, 16)
    stride = base[20]
    cmap_num, bpp = packed & 0x01FF, (packed >> 9) & 0x0F
    kern_classes, bitmap_format = (packed >> 13) & 0x01, (packed >> 14) & 0x03
    if bitmap_format:
        raise FontImportError(f"{name}: compressed bitmaps are not supported")
    if stride:
        raise FontImportError(f"{name}: row-aligned bitmaps (stride) are not supported")
    if bpp not in BPPS:
        raise FontImportError(f"{name}: unsupported bpp {bpp}")
    if not cmap_num or cmaps_offset + CBIN_CMAP32_SIZE * cmap_num > len(base):
        raise FontImportError(f"{name}: {cmap_num} codepoint maps are out of bounds")
    maps = base[cmaps_offset:]
    cmaps = []
    for index in range(cmap_num):
        entry = maps[CBIN_CMAP32_SIZE * index:CBIN_CMAP32_SIZE * (index + 1)]
        range_start, range_length, glyph_id_start = struct.unpack_from("<IHH", entry, 0)
        unicode_offset, glyph_id_offset = struct.unpack_from("<II", entry, 8)
        list_length, kind = struct.unpack_from("<H", entry, 16)[0], entry[18]
        if kind > CMAP_SPARSE_TINY:
            raise FontImportError(f"{name}: codepoint map {index} has type {kind}")
        unicode_list = None
        if unicode_offset:
            unicode_list = struct.unpack_from(f"<{list_length}H", maps, unicode_offset)
        glyph_ids = None
        if glyph_id_offset:
            if kind == CMAP_FORMAT0_FULL:
                glyph_ids = tuple(maps[glyph_id_offset:glyph_id_offset + range_length])
            else:
                glyph_ids = struct.unpack_from(f"<{list_length}H", maps, glyph_id_offset)
        cmaps.append(Cmap(range_start, range_length, glyph_id_start, unicode_list,
                          glyph_ids, list_length, kind))
    count = max((gid for gid in flat_cmap(cmaps).values()), default=0) + 1
    if glyph_offset + CBIN_GLYPH_SIZE * count > len(base):
        raise FontImportError(f"{name}: {count} glyph descriptors are out of bounds")
    glyphs = []
    for gid in range(count):
        offset, adv_w, box_w, box_h, ofs_x, ofs_y = struct.unpack_from(
            "<IIHHhh", base, glyph_offset + CBIN_GLYPH_SIZE * gid)
        glyphs.append((adv_w, offset, box_w, box_h, ofs_x, ofs_y))
    font = glyph_store.StoredFont(
        name=name, size_px=size_px, bpp=bpp, line_height=line_height, base_line=base_line,
        underline_position=underline_position, underline_thickness=underline_thickness,
        kern_scale=kern_scale, glyphs=glyphs, cmap={}, coverage=bytes(base[bitmap_offset:]))
    if kern_offset:
        kern = base[kern_offset:]
        if kern_classes:
            pairs_offset, left_offset, right_offset = struct.unpack_from("<III", kern, 0)
            left_count, right_count = kern[12], kern[13]
            font.kern_classes = (
                tuple(kern[left_offset:left_offset + count]),
                tuple(kern[right_offset:right_offset + count]),
                tuple(struct.unpack_from(f"<{left_count * right_count}b", kern, pairs_offset)),
                left_count, right_count)
        else:
            ids_offset, values_offset, packed_pairs = struct.unpack_from("<III", kern, 0)
            pair_count, wide = packed_pairs & 0x3FFFFFFF, packed_pairs >> 30
            ids = struct.unpack_from(f"<{2 * pair_count}{'H' if wide else 'B'}", kern, ids_offset)
            font.kern_pairs = (tuple(zip(ids[0::2], ids[1::2])),
                               struct.unpack_from(f"<{pair_count}b", kern, values_offset))
    return _checked(font, cmaps)


def import_file(path: Path, *, generator: str, name: str | None = None,
                size_px: int | None = None) -> glyph_store.StoredFont:
    """A converter output file (`.c` or a CBIN `.bin`) as a store font; the store
    records the file's name and SHA-256 as the font's origin."""
    path = Path(path)
    data = path.read_bytes()
    if path.suffix == ".bin":
        # A CBIN stores no pixel size; its name carries it (font_<face>_<size>_<bpp>.bin).
        match = re.fullmatch(r".*_(\d+)_(\d+)", path.stem)
        if size_px is None:
            if not match:
                raise FontImportError(f"{path.name}: name a CBIN font_<face>_<size>_<bpp>.bin or pass its size")
            size_px = int(match.group(1))
        font = from_cbin(data, name or path.stem, size_px)
        if match and font.bpp != int(match.group(2)):
            raise FontImportError(f"{path.name}: the asset is {font.bpp} bpp")
    else:
        font = from_c_source(data.decode("utf-8"))
        if name:
            font.name = name
    font.origin_file, font.origin_sha256 = path.name, hashlib.sha256(data).hexdigest()
    font.generator = generator
    return font


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("source", type=Path, help="the converter's output: a `.c` source or a CBIN `.bin`")
    parser.add_argument("-o", "--output", type=Path, required=True, help="the store's `.mgf` file")
    parser.add_argument("--generator", required=True,
                        help="how the source was made (the converter and its options)")
    parser.add_argument("--name", help="the font's name (default: the source's)")
    parser.add_argument("--size", type=int, help="the pixel size of a CBIN")
    parser.add_argument("--verify", action="store_true",
                        help="compare with the committed store file instead of writing it")
    args = parser.parse_args(argv)
    try:
        data = glyph_store.encode_font(import_file(args.source, generator=args.generator,
                                                   name=args.name, size_px=args.size))
    except (FontImportError, glyph_store.StoreError, OSError, UnicodeDecodeError) as exc:
        print(f"font_import: {exc}", file=sys.stderr)
        return 1
    if args.verify:
        if not args.output.is_file() or args.output.read_bytes() != data:
            print(f"font_import: {args.output} differs from {args.source.name} imported again",
                  file=sys.stderr)
            return 1
        print(f"verified {args.output}")
        return 0
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(data)
    print(f"wrote {args.output}: {len(data)} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
