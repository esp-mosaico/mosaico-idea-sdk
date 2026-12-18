#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Trim a split GSPB font catalog to only codepoints missing from a dynamic OTF/TTF.

Used when MOSAICO_GSP_DYNAMIC_FONT=ON: the subsetted outline font lives in the
`font` partition while the tiny fallback catalog (ASCII + missing non-CJK glyphs)
stays embedded in the application image so every codepoint of the conversation
font remains covered and ESP-GSP still resolves its external font asset id.

Standard library only: runs inside ESP-IDF Python at build time.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]
                       / "components" / "mosaico_fonts" / "tools"))

import gspc_format  # noqa: E402


SFNT_MAGICS = (b"OTTO", b"\x00\x01\x00\x00", b"true")


def read_sfnt_codepoints(data: bytes) -> set[int]:
    """Return every Unicode codepoint mapped to a non-zero GID by an OTF/TTF cmap."""
    if len(data) < 12 or data[:4] not in SFNT_MAGICS:
        raise ValueError("not an OpenType/TrueType SFNT font")
    num_tables = struct.unpack_from(">H", data, 4)[0]
    if 12 + num_tables * 16 > len(data):
        raise ValueError("truncated SFNT table directory")
    cmap_off = cmap_len = 0
    for i in range(num_tables):
        tag, _chk, off, length = struct.unpack_from(">4sIII", data, 12 + i * 16)
        if off + length > len(data):
            raise ValueError(f"SFNT table {tag!r} out of bounds")
        if tag == b"cmap":
            cmap_off, cmap_len = off, length
    if cmap_len < 4:
        raise ValueError("SFNT font has no cmap table")

    num_sub = struct.unpack_from(">H", data, cmap_off + 2)[0]
    if 4 + num_sub * 8 > cmap_len:
        raise ValueError("truncated cmap subtable index")

    cps: set[int] = set()
    for i in range(num_sub):
        pid, eid, rel_off = struct.unpack_from(">HHI", data, cmap_off + 4 + i * 8)
        # Accept Unicode platform (0) or Windows BMP/UCS-4 (3, eid 1 or 10).
        if pid != 0 and not (pid == 3 and eid in (1, 10)):
            continue
        sub = cmap_off + rel_off
        if sub + 4 > cmap_off + cmap_len:
            continue
        fmt = struct.unpack_from(">H", data, sub)[0]
        if fmt == 4:
            sub_len = struct.unpack_from(">H", data, sub + 2)[0]
            if sub_len < 16 or sub + sub_len > cmap_off + cmap_len:
                continue
            seg_count = struct.unpack_from(">H", data, sub + 6)[0] // 2
            end_off = sub + 14
            start_off = end_off + 2 * seg_count + 2
            delta_off = start_off + 2 * seg_count
            range_off = delta_off + 2 * seg_count
            if range_off + 2 * seg_count > sub + sub_len:
                continue
            ends = struct.unpack_from(f">{seg_count}H", data, end_off)
            starts = struct.unpack_from(f">{seg_count}H", data, start_off)
            deltas = struct.unpack_from(f">{seg_count}h", data, delta_off)
            ranges = struct.unpack_from(f">{seg_count}H", data, range_off)
            for idx, (s, e, delta, roff) in enumerate(zip(starts, ends, deltas, ranges)):
                if s == 0xFFFF and e == 0xFFFF:
                    continue
                for cp in range(s, e + 1):
                    if roff == 0:
                        gid = (cp + delta) & 0xFFFF
                    else:
                        addr = range_off + idx * 2 + roff + (cp - s) * 2
                        if addr + 2 > sub + sub_len:
                            gid = 0
                        else:
                            gid = struct.unpack_from(">H", data, addr)[0]
                            if gid != 0:
                                gid = (gid + delta) & 0xFFFF
                    if gid != 0:
                        cps.add(cp)
        elif fmt == 12:
            if sub + 16 > cmap_off + cmap_len:
                continue
            sub_len = struct.unpack_from(">I", data, sub + 4)[0]
            num_groups = struct.unpack_from(">I", data, sub + 12)[0]
            if sub + sub_len > cmap_off + cmap_len or 16 + num_groups * 12 > sub_len:
                continue
            for g in range(num_groups):
                sc, ec, sg = struct.unpack_from(">III", data, sub + 16 + g * 12)
                for cp in range(sc, ec + 1):
                    if sg + (cp - sc) != 0:
                        cps.add(cp)
    return cps


def trim_gfb(gfb: gspc_format.Gfb, covered: set[int], *, keep_ascii: bool = True) -> gspc_format.Gfb:
    """Keep replacement glyph, optional ASCII direct slots, and uncovered extended codepoints."""
    kept: list[int] = [gfb.replacement]
    remap: dict[int, int] = {gfb.replacement: 0}

    def add_glyph(old_idx: int) -> int:
        if old_idx not in remap:
            remap[old_idx] = len(kept)
            kept.append(old_idx)
        return remap[old_idx]

    new_direct: list[int] = []
    for slot, old_idx in enumerate(gfb.direct):
        cp = gspc_format.DIRECT_FIRST + slot
        if old_idx == gfb.replacement and cp != gspc_format.REPLACEMENT_CODEPOINT:
            new_direct.append(0)
        elif keep_ascii or cp not in covered or cp == gspc_format.REPLACEMENT_CODEPOINT:
            new_direct.append(add_glyph(old_idx))
        else:
            new_direct.append(0)

    new_extended: list[tuple[int, int]] = []
    for cp, old_idx in gfb.extended:
        if old_idx == gfb.replacement:
            continue
        if cp not in covered:
            new_extended.append((cp, add_glyph(old_idx)))

    glyphs = [(gfb.records[gi], gfb.glyph_bitmap(gi)) for gi in kept]
    ascent, descent, line_height, _baseline = gfb.metrics[gspc_format.M_LINE]
    stub = gspc_format.Gfb(
        gfb.version,
        gfb.profile_id,
        gfb.asset_id,
        gfb.reserved,
        list(gfb.metrics),
        [],
        new_direct,
        new_extended,
        [(gspc_format.ATLAS_MIN_WIDTH, 1, b"\x00" * gspc_format.ATLAS_MIN_WIDTH)],
        dict(gfb.section_flags),
    )
    trimmed = stub.with_glyphs(
        glyphs, replacement=0, ascent=ascent, descent=descent, line_height=line_height
    )
    if len(trimmed.records) > 32768:
        raise ValueError(f"trimmed GFB exceeds 32768 glyphs ({len(trimmed.records)})")
    return trimmed


def trim_catalog_bytes(
    catalog_data: bytes, font_data: bytes, *, keep_ascii: bool = True
) -> tuple[bytes, dict]:
    covered = read_sfnt_codepoints(font_data)
    if not covered:
        raise ValueError("dynamic font contains no Unicode cmap entries")
    gspb = gspc_format.Gspb.parse(catalog_data)
    new_members: list[gspc_format.GspbMember] = []
    pack_reports: dict[str, dict] = {}
    for member in gspb.members:
        if not member.is_font_pack:
            new_members.append(member)
            continue
        orig = gspc_format.Gfb.parse(member.data)
        orig_ext = {cp for cp, gi in orig.extended if gi != orig.replacement}
        trimmed = trim_gfb(orig, covered, keep_ascii=keep_ascii)
        out_gfb_bytes = trimmed.to_bytes()
        reparsed = gspc_format.Gfb.parse(out_gfb_bytes)
        kept_ext = {cp for cp, _ in reparsed.extended}
        if not orig_ext.issubset(kept_ext | covered):
            raise RuntimeError(f"GFB 0x{member.member_id:08x}: trimmed union lost codepoints")
        new_members.append(
            gspc_format.GspbMember(
                member.kind, member.member_id, member.name_hash, member.reserved, out_gfb_bytes
            )
        )
        pack_reports[f"0x{member.member_id:08x}"] = {
            "origGlyphs": len(orig.records),
            "keptGlyphs": len(reparsed.records),
            "origExtended": len(orig_ext),
            "keptExtended": len(kept_ext),
            "bytes": len(out_gfb_bytes),
        }
    out_bytes = gspc_format.Gspb(
        gspb.version, gspb.profile_id, gspb.content_id, gspb.reserved, new_members
    ).to_bytes()
    gspc_format.Gspb.parse(out_bytes)
    report = {
        "format": 1,
        "fontBytes": len(font_data),
        "fontCodepoints": len(covered),
        "fontSha256": hashlib.sha256(font_data).hexdigest(),
        "catalogOrigBytes": len(catalog_data),
        "catalogFallbackBytes": len(out_bytes),
        "catalogFallbackSha256": hashlib.sha256(out_bytes).hexdigest(),
        "packs": pack_reports,
    }
    return out_bytes, report


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("catalog", type=Path, help="full split GSPB font catalog")
    parser.add_argument("--font", type=Path, required=True, help="subsetted OTF/TTF file")
    parser.add_argument("-o", "--output", type=Path, required=True, help="trimmed fallback GSPB")
    parser.add_argument("--drop-ascii", action="store_true", help="omit ASCII covered by font")
    parser.add_argument("--report", type=Path, help="optional JSON report path")
    args = parser.parse_args(argv)

    out_bytes, report = trim_catalog_bytes(
        args.catalog.read_bytes(), args.font.read_bytes(), keep_ascii=not args.drop_ascii
    )
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(out_bytes)
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(report, indent=1) + "\n", encoding="utf-8")
    print(
        f"trimmed fallback catalog: {report['catalogOrigBytes']} -> "
        f"{report['catalogFallbackBytes']} bytes (font covers {report['fontCodepoints']} codepoints)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
