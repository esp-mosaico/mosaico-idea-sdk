#!/usr/bin/env python3
"""The GSP port's font gate: every glyph of every store font, drawn by GSP, against the reference.

For each framework font the grid lays out every
glyph in rows of labels, twice:

- static labels, compiled by gspc with the font's proxy, so the store's kerning
  is baked in: every glyph in codepoint order, then chains holding every
  ordered pair kerned by at least one pixel;
- runtime labels set through their binds after start-up: every glyph again, no
  kerned pair inside a string (decision O2), at most 63 bytes each; and one
  string with a codepoint the font lacks, which the reference draws as its
  placeholder box and GSP as the replacement glyph substitution made of that box.

Both keep apart the pairs UI text may not contain: those whose overlapping
edges can differ from the reference by more than 2 levels
(gsp_fonts.overlap_pairs).

Rows cycle through text/background colour pairs authored as bit-replicated
RGB565 (O4). All scenes go into one bundle built by gspc; every GFB member is
substituted with the glyph store's glyphs (components/mosaico_fonts/tools/gsp_fonts.py)
and the GSP simulator renders each frame twice. Each frame is compared with:

a) the emulation "the store's layout + GSP blend": the text arithmetic's
   placement and the store's coverage, blended with GSP's formula. No pixel
   may differ: coverage and positions are exact.
b) the reference, the same layout blended as the LVGL UI blended
   (`reference_blend`, mosaico_opa's model): background and fully covered
   pixels exact, pixels with one partial glyph layer within 1/2/1 levels
   (R/G/B), the single-blend difference measured in section 3, and pixels where
   the partial edges of two glyphs meet within the parity rule's 2 levels per
   channel (both renderers blend twice there). While the LVGL UI was part of the
   framework this gate proved that model equal to real LVGL for every font,
   pixel for pixel; sim/test_text_layout.c holds the layout and the blend to
   what was recorded then.

It fails loudly when gspc fails (a pack limit) or reports a glyph a font lacks,
when a scene's compiled fonts differ from the fonts its labels use, when a
label's codepoint is not in its pack, and when a frame's two screenshots differ.

--quick runs a subset in seconds (the fast test font_grid_quick). --inject runs
the gate with one deliberate defect, which must make it fail; --prove-bugs runs
every defect and passes only when the gate catches each one. The proxy defects
(bearing, advance, kerning) rebuild a proxy and need fontTools.
"""

from __future__ import annotations

import argparse
import copy
import dataclasses
import hashlib
import json
import os
import select
import shutil
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass, field
from pathlib import Path
from unittest import mock

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "components" / "mosaico_fonts" / "tools"))
sys.path.insert(0, str(ROOT / "tools"))

import check_gsp_tools  # noqa: E402
import gsp_fonts  # noqa: E402
import gspc_format  # noqa: E402

WIDTH = HEIGHT = 480
MARGIN = 4
ROW_GAP = 2
SCREEN_BG = 0x1082
# (text, background) RGB565 pairs; every row takes the next one.
COLOUR_PAIRS = ((0xFFFF, 0x2945), (0x0000, 0xFFDF), (0xFD20, 0x18C3),
                (0x07E0, 0xF81F), (0x001F, 0xFFE0))
RUNTIME_TEXT_BYTES = 63
# A codepoint no framework font has: the runtime grid shows the placeholder.
MISSING = "\N{SNOWMAN}"
TOLERANCE = np.array((1, 2, 1))
OVERLAP_TOLERANCE = np.array((gsp_fonts.OVERLAP_LIMIT,) * 3)  # the parity rule for text edges
# Background, full coverage, one partial glyph pixel, overlapping partial glyphs.
COVER_BG, COVER_FULL, COVER_PARTIAL, COVER_OVERLAP = range(4)
QUICK_FONTS = ("mosaico_body_24", "mosaico_title_36", "mosaico_wordmark_56",
               "mosaico_dataValue_64")
DEFECTS = ("bearing", "advance", "kerning", "coverage", "missing-font", "missing-glyph",
           "pack-limit")
DEFECT_FONT = "mosaico_body_24"
SKIP = 77
WORK_MARKER = ".gsp_font_grid"  # only a directory holding it is cleared for reuse


class GateError(RuntimeError):
    """A condition the gate must refuse loudly."""


# --- planning ------------------------------------------------------------------

@dataclass
class Label:
    font: str
    x: int
    y: int
    w: int
    h: int
    fg: int
    text: str
    bind: str | None = None


@dataclass
class Frame:
    name: str
    font: str
    kind: str
    rects: list[tuple[int, int, int, int, int]] = field(default_factory=list)
    labels: list[Label] = field(default_factory=list)


def rgb_hex(value: int) -> str:
    """An RGB565 value as bit-replicated #RRGGBB, which gspc keeps exact (O4)."""
    r, g, b = value >> 11, (value >> 5) & 0x3F, value & 0x1F
    return f"#{(r << 3) | (r >> 2):02X}{(g << 2) | (g >> 4):02X}{(b << 3) | (b >> 2):02X}"


def layout(font: gsp_fonts.GlyphFont, text: str) -> tuple[int, int, int]:
    """The single-line layout of `text`: pen width, leftmost and rightmost ink."""
    pen, left, right = 0, 0, 0
    for index, char in enumerate(text):
        letter = ord(char)
        if gsp_fonts.is_marker(letter):
            continue
        following = ord(text[index + 1]) if index + 1 < len(text) else 0
        dsc = font.glyph_dsc(letter, following)
        if dsc.found and dsc.box_w and dsc.box_h:
            left = min(left, pen + dsc.ofs_x)
            right = max(right, pen + dsc.ofs_x + dsc.box_w)
        elif not dsc.found:
            right = max(right, pen + dsc.adv)
        pen += dsc.adv
    return pen, left, right


def banned_pairs(font: gsp_fonts.GlyphFont) -> set[tuple[int, int]]:
    """Glyph pairs UI text may not contain: their overlapping edges can differ from
    the reference by more than the parity rule's 2 levels (gsp_fonts.overlap_pairs).

    A font may carry its own per-channel bound in `overlap_limits`: conversation
    text is held to decision O14's 2/3/2 (register entry D17) rather than to
    O2's ban, because its text is whatever a person or the assistant says
    (tools/gsp_conversation_font.py).
    """
    cache = font.__dict__.setdefault("_banned", {})
    if "pairs" not in cache:
        limits = getattr(font, "overlap_limits", (gsp_fonts.OVERLAP_LIMIT,) * 3)
        cache["pairs"] = {pair for pair, worst in gsp_fonts.overlap_pairs(font).items()
                          if any(value > limit for value, limit in zip(worst, limits))}
    return cache["pairs"]


def kerned_chains(font: gsp_fonts.GlyphFont) -> list[str]:
    """Strings in which every kerned pair occurs, chained to save space; pairs
    UI text may not contain are left out."""
    first_cp: dict[int, int] = {}
    for cp, gid in font.codepoints().items():
        first_cp.setdefault(gid, cp)
    followers: dict[int, list[int]] = {}
    banned = banned_pairs(font)
    for a, b in gsp_fonts.kerned_glyph_pairs(font):
        if (a, b) not in banned:
            followers.setdefault(first_cp[a], []).append(first_cp[b])
    chains = []
    for start in sorted(followers):
        while followers[start]:
            chain, current = [start], start
            while followers.get(current):
                current = followers[current].pop(0)
                chain.append(current)
            chains.append("".join(map(chr, chain)))
    return chains


def fill_static_rows(font: gsp_fonts.GlyphFont, units: list[str], width: int) -> list[str]:
    """Rows at most `width` px wide with no ink left of the label box. A chain split
    across rows repeats its last character, so every pair stays adjacent somewhere.
    A pair UI text may not contain is split by a space, or by a new row."""
    space = " " if font.glyph_id(0x20) else ""
    banned = banned_pairs(font)

    def begin(text: str) -> str:
        return space + text if font.glyph_dsc(ord(text[0])).ofs_x < 0 else text

    def fits(text: str) -> bool:
        pen, left, right = layout(font, text)
        return max(pen, right) <= width and left >= 0

    rows, row = [], ""
    for number, unit in enumerate(units):
        previous = None
        for char in unit:
            if row and (font.glyph_id(ord(row[-1])), font.glyph_id(ord(char))) in banned:
                if space:
                    row += space
                else:
                    rows.append(row)
                    row = ""
            candidate = row + char if row else begin(char)
            if not fits(candidate):
                if row.strip():
                    rows.append(row)
                # Chains (every unit after the first) keep their pairs adjacent.
                candidate = begin((previous if number and previous else "") + char)
                if not fits(candidate):
                    raise GateError(f"{font.name}: {candidate!r} does not fit in a row")
            row, previous = candidate, char
    if row.strip():
        rows.append(row)
    return rows


def runtime_rows(font: gsp_fonts.GlyphFont, width: int) -> list[list[str]]:
    """Rows of runtime strings holding every glyph once: no kerned pair and no pair UI
    text may not contain inside a string, no string over 63 bytes, none starting with
    ink left of its box."""
    kerned = set(gsp_fonts.kerned_glyph_pairs(font)) | banned_pairs(font)
    metrics = {}
    for cp, gid in font.codepoints().items():
        if gsp_fonts.is_marker(cp):
            continue   # never drawn or advanced (the conversation font has two)
        dsc = font.glyph_dsc(cp)
        ink = dsc.ofs_x + dsc.box_w if dsc.box_w and dsc.box_h else 0
        metrics[chr(cp)] = (gid, dsc.adv, dsc.ofs_x, ink, len(chr(cp).encode()))
    pool = list(metrics)
    rows = []
    while pool:
        row, x = [], 0
        text, pen, right, size, last = "", 0, 0, 0, 0
        while pool:
            pick = None
            for char in pool:
                gid, advance, ofs_x, ink, length = metrics[char]
                if (text and (last, gid) in kerned) or (not text and ofs_x < 0) \
                        or size + length > RUNTIME_TEXT_BYTES \
                        or x + max(pen + advance, right, pen + ink) > width:
                    continue
                pick = char
                break
            if pick is None:
                if not text:
                    break
                row.append(text)
                x += pen
                text, pen, right, size, last = "", 0, 0, 0, 0
                continue
            gid, advance, _, ink, length = metrics[pick]
            pool.remove(pick)
            text, right, size, last = text + pick, max(right, pen + ink), size + length, gid
            pen += advance
        if text:
            row.append(text)
        if not row:
            raise GateError(f"{font.name}: cannot place {pool[:3]} in a runtime label")
        rows.append(row)
    return rows


def placeholder_row(font: gsp_fonts.GlyphFont) -> list[str]:
    """A runtime string with a codepoint the font lacks between two glyphs: the reference
    draws its placeholder box there, and GSP the replacement glyph substitution made of it."""
    if font.glyph_id(ord(MISSING)):
        raise GateError(f"{font.name} has U+{ord(MISSING):04X}; pick another missing codepoint")
    inked = [chr(cp) for cp in font.codepoints()
             if font.glyph_dsc(cp).box_w and font.glyph_dsc(cp).ofs_x >= 0]
    return [inked[0] + MISSING + inked[-1]]


def plan_font(font: gsp_fonts.GlyphFont, max_frames: int | None = None,
              kinds: tuple[str, ...] = ("static", "runtime"),
              subset: set[int] | None = None) -> list[Frame]:
    """`subset` plans only those codepoints, which a quick run of a font with
    thousands of glyphs needs: planning is the slow step there, not rendering."""
    width = WIDTH - 2 * MARGIN
    height = font.line_height
    rows_per_frame = (HEIGHT - 2 * MARGIN + ROW_GAP) // (height + ROW_GAP)
    if subset is not None:
        font = copy.copy(font)
        font.__dict__["_codepoints"] = {cp: gid for cp, gid in font.codepoints().items()
                                        if cp in subset}
    everything = "".join(chr(cp) for cp in font.codepoints() if not gsp_fonts.is_marker(cp))
    plans = {"static": lambda: [[row] for row in fill_static_rows(
                 font, [everything] + kerned_chains(font), width)],
             "runtime": lambda: [placeholder_row(font)] + runtime_rows(font, width)}
    frames: list[Frame] = []
    for kind in kinds:
        rows = plans[kind]()
        for count, start in enumerate(range(0, len(rows), rows_per_frame)):
            if max_frames is not None and count >= max_frames:
                break
            frame = Frame(f"{font.name.removeprefix('mosaico_')}_{kind}_{count}".lower(),
                          font.name, kind)
            for slot, texts in enumerate(rows[start:start + rows_per_frame]):
                y = MARGIN + slot * (height + ROW_GAP)
                fg, bg = COLOUR_PAIRS[(start + slot) % len(COLOUR_PAIRS)]
                frame.rects.append((0, y, WIDTH, height, bg))
                x = MARGIN
                for text in texts:
                    pen, _, right = layout(font, text)
                    bind = f"t{len(frame.labels)}" if kind == "runtime" else None
                    frame.labels.append(Label(font.name, x, y, max(pen, right, 1), height, fg,
                                              text, bind))
                    x += pen
            frames.append(frame)
    return frames


# --- the store's layout + GSP blend ------------------------------------------------

def expand(value: np.ndarray) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    value = np.asarray(value).astype(np.int32)
    r, g, b = (value >> 11) & 0x1F, (value >> 5) & 0x3F, value & 0x1F
    return (r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)


def gsp_blend(fg: int, bg: np.ndarray, alpha: np.ndarray) -> np.ndarray:
    """GSP's glyph blend: bit-replicated 8-bit channels, rounded mix, rounded to RGB565."""
    alpha = alpha.astype(np.int32)
    out = []
    for f, b, levels in zip(expand(fg), expand(bg), (31, 63, 31)):
        mixed = (f * alpha + b * (255 - alpha) + 127) // 255
        out.append((mixed * levels + 127) // 255)
    return ((out[0] << 11) | (out[1] << 5) | out[2]).astype(np.uint16)


def reference_blend(fg: int, bg: np.ndarray, alpha: np.ndarray) -> np.ndarray:
    """The reference's glyph blend: LVGL 9.5's lv_color_16_16_mix() at full opacity
    (mosaico_opa_lvgl_mix per channel)."""
    steps = (alpha.astype(np.int32) + 4) >> 3
    out = []
    for f, b in zip(channel_levels(np.array(fg)), np.moveaxis(channel_levels(bg), -1, 0)):
        out.append(np.where(alpha == 255, f, b + ((f - b) * steps) // 32))
    return ((out[0] << 11) | (out[1] << 5) | out[2]).astype(np.uint16)


def glyph_alpha(font: gsp_fonts.GlyphFont, gid: int, width: int, height: int) -> np.ndarray:
    """A glyph's coverage as an array, cached on the font object."""
    cache = font.__dict__.setdefault("_alpha", {})
    if gid not in cache:
        cache[gid] = np.frombuffer(font.coverage(gid), np.uint8).reshape(height, width)
    return cache[gid]


def emulate(frame: Frame, fonts: dict[str, gsp_fonts.GlyphFont],
            blend=gsp_blend, base: tuple[np.ndarray, np.ndarray] | None = None
            ) -> tuple[np.ndarray, np.ndarray]:
    """The frame as the text arithmetic lays it out, blended with `blend` glyph by glyph
    as both renderers do; plus each pixel's cover class. `base` (image, cover) is what the
    frame is drawn over instead of the grid's background (tools/gsp_sim_run.py)."""
    if base is None:
        image = np.full((HEIGHT, WIDTH), SCREEN_BG, np.uint16)
        cover = np.zeros((HEIGHT, WIDTH), np.uint8)
    else:
        image, cover = base[0].copy(), base[1].copy()
    for x, y, w, h, colour in frame.rects:
        image[y:y + h, x:x + w] = colour
    for label in frame.labels:
        font = fonts[label.font]
        clip = (max(label.x, 0), max(label.y, 0), min(label.x + label.w, WIDTH),
                min(label.y + label.h, HEIGHT))

        def blit(x0: int, y0: int, alpha: np.ndarray) -> None:
            h, w = alpha.shape
            cx0, cy0 = max(x0, clip[0]), max(y0, clip[1])
            cx1, cy1 = min(x0 + w, clip[2]), min(y0 + h, clip[3])
            if cx0 >= cx1 or cy0 >= cy1:
                return
            a = alpha[cy0 - y0:cy1 - y0, cx0 - x0:cx1 - x0]
            region, classes = image[cy0:cy1, cx0:cx1], cover[cy0:cy1, cx0:cx1]
            drawn = a > 0
            region[drawn] = blend(label.fg, region[drawn], a[drawn])
            # A fully covered layer leaves the text colour itself, exact in both
            # renderers whatever is blended before or after it.
            partial = drawn & (a < 255)
            before = classes[partial]
            classes[partial] = np.where(before == COVER_BG, COVER_PARTIAL,
                                        np.where(before == COVER_FULL, COVER_FULL, COVER_OVERLAP))
            classes[drawn & (a == 255)] = COVER_FULL

        pen = label.x
        for index, char in enumerate(label.text):
            letter = ord(char)
            if gsp_fonts.is_marker(letter):
                continue
            following = ord(label.text[index + 1]) if index + 1 < len(label.text) else 0
            dsc = font.glyph_dsc(letter, following)
            if dsc.found:
                if dsc.box_w and dsc.box_h:
                    blit(pen + dsc.ofs_x, label.y + font.ascent - dsc.box_h - dsc.ofs_y,
                         glyph_alpha(font, dsc.glyph_id, dsc.box_w, dsc.box_h))
            else:
                # The placeholder: a 1 px outline of the letter's line box.
                _, outline = font.placeholder()
                blit(pen, label.y, np.frombuffer(outline, np.uint8).reshape(font.line_height, dsc.adv))
            pen += dsc.adv
    return image, cover


# --- scenes, gspc, substitution ----------------------------------------------------

def scene_json(frame: Frame, fonts: dict[str, gsp_fonts.GlyphFont], proxies: dict[str, Path],
               charset_drop: str = "") -> dict:
    objects = [{"type": "rect", "x": x, "y": y, "w": w, "h": h, "bg_color": rgb_hex(colour)}
               for x, y, w, h, colour in frame.rects]
    for label in frame.labels:
        item = {"type": "label", "x": label.x, "y": label.y, "w": label.w, "h": label.h,
                "font": str(proxies[label.font]), "font_size": fonts[label.font].size_px,
                "fg_color": rgb_hex(label.fg), "text_align": "left"}
        if label.bind:
            font = fonts[label.font]
            charset = "".join(ch for ch in label.text
                              if ch not in charset_drop and font.glyph_id(ord(ch)))
            item.update(name=label.bind, bind=label.bind, text="", font_charset=charset)
        else:
            item["text"] = label.text
        objects.append(item)
    return {"screen": frame.name, "w": WIDTH, "h": HEIGHT, "screen_bg": rgb_hex(SCREEN_BG),
            "swipe": False, "objects": objects}


def run_gspc(gspc: Path, scenes: list[Path], bundle: Path, gen_dir: Path,
             extra: tuple[str, ...] = ()) -> None:
    """Compile every scene into one bundle; fail on errors and on any diagnostic
    except the '?' gspc adds to the pack of a font that has none."""
    result = subprocess.run([str(gspc), "pack", *map(str, scenes), "-o", str(bundle),
                             "--gen-dir", str(gen_dir), "--deployable", *extra],
                            capture_output=True, text=True)
    if result.returncode:
        raise GateError(f"gspc failed ({result.returncode}): {result.stderr.strip()[-1500:]}")
    diagnostics = []
    start = result.stderr.find("[")
    if start >= 0:
        try:
            diagnostics = json.loads(result.stderr[start:])
        except ValueError:
            raise GateError(f"unreadable gspc diagnostics: {result.stderr[-800:]}") from None
    problems = [f"{item.get('code')}: {item.get('message', '')}" for item in diagnostics
                if not (item.get("code") == "GSPC-RS-FONT-MISSING"
                        and item.get("message", "").endswith("missing 1 codepoint(s): U+003F"))]
    if problems:
        raise GateError("gspc reported: " + "; ".join(problems[:10]))


def scene_records(gen_dir: Path, frames: list[Frame]) -> list[dict]:
    """gspc's execution and API records of every scene, in bundle order."""
    records = []
    for frame in frames:
        execution = list(gen_dir.rglob(f"{frame.name}.execution.json"))
        api = list(gen_dir.rglob(f"{frame.name}.api.json"))
        if len(execution) != 1 or len(api) != 1:
            raise GateError(f"{frame.name}: gspc wrote no single execution/API record")
        records.append({"execution": json.loads(execution[0].read_text(encoding="utf-8")),
                        "api": json.loads(api[0].read_text(encoding="utf-8"))})
    return records


def check_packs(frames: list[Frame], records: list[dict], proxies: dict[str, Path],
                packs: dict[int, gspc_format.Gfb], fonts: dict[str, gsp_fonts.GlyphFont]) -> None:
    """Every font a scene's labels use is compiled for it and in the bundle, and every
    label glyph is in its pack. A linked bundle shares its packs: gspc lists all of
    them in every scene's record. A runtime codepoint the font lacks is the
    placeholder box, which the pack's replacement glyph draws."""
    by_source = {path.name: name for name, path in proxies.items()}
    mapped = {asset: {cp for glyphs in pack.glyph_codepoints().values() for cp in glyphs}
              for asset, pack in packs.items()}
    problems, assets = [], set()
    for frame, record in zip(frames, records):
        compiled = {}
        for entry in record["execution"]["fonts"]:
            compiled[by_source.get(entry["source"], entry["source"])] = int(entry["asset_id"], 16)
        assets.update(compiled.values())
        missing = {label.font for label in frame.labels} - set(compiled)
        if missing:
            problems.append(f"{frame.name}: {', '.join(sorted(missing))} not compiled for the scene")
            continue
        if len(compiled) > 32:
            problems.append(f"{frame.name}: {len(compiled)} font packs; a scene holds 32")
        for label in frame.labels:
            asset = compiled[label.font]
            if asset not in packs:
                problems.append(f"{frame.name}: {label.font} is missing from the bundle")
                continue
            absent = sorted(cp for cp in {ord(ch) for ch in label.text} - mapped[asset]
                            if not label.bind or fonts[label.font].glyph_id(cp))
            if absent:
                problems.append(f"{frame.name}: the {label.font} atlas lacks {gsp_fonts._cps(absent)}")
    if len(assets) > 32:
        problems.append(f"the bundle holds {len(assets)} font packs; a linked bundle holds 32")
    if problems:
        raise GateError("; ".join(dict.fromkeys(problems[:10])))


# --- the simulator -------------------------------------------------------------------

class Simulator:
    """The pinned GSP simulator, headless, driven over its stdio API channel."""

    def __init__(self, binary: Path, bundle: Path, log: Path):
        self.log = log.open("w")
        self.process = subprocess.Popen(
            [str(binary), "--bundle", str(bundle), "--headless", "--frames", "0",
             "--api-listen", "stdio", "--fps", "1000"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.log)
        self.next_id = 0
        self.buffer = b""

    def _read(self, timeout: float = 30) -> dict:
        deadline = time.monotonic() + timeout
        stream = self.process.stdout.fileno()
        while True:
            head, separator, rest = self.buffer.partition(b"\r\n\r\n")
            if separator:
                length = int(head.split(b":", 1)[1])
                if len(rest) >= length:
                    self.buffer = rest[length:]
                    return json.loads(rest[:length])
            ready, _, _ = select.select([stream], [], [], max(0.0, deadline - time.monotonic()))
            if not ready:
                raise GateError("the simulator did not answer")
            chunk = os.read(stream, 65536)
            if not chunk:
                raise GateError("the simulator exited")
            self.buffer += chunk

    def call(self, method: str, params: dict | None = None):
        self.next_id += 1
        body = json.dumps({"jsonrpc": "2.0", "id": self.next_id, "method": method,
                           "params": params or {}}).encode()
        self.process.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        self.process.stdin.flush()
        while True:
            message = self._read()
            if message.get("id") == self.next_id:
                if "error" in message:
                    raise GateError(f"simulator {method}: {message['error']}")
                return message.get("result")

    def screenshot(self, path: Path) -> np.ndarray:
        self.call("screenshot", {"path": str(path), "format": "raw"})
        data = path.read_bytes()
        if len(data) != WIDTH * HEIGHT * 2:
            raise GateError(f"screenshot {path.name} has {len(data)} bytes")
        return np.frombuffer(data, "<u2").reshape(HEIGHT, WIDTH).copy()

    def close(self) -> None:
        try:
            self.call("quit")
        except (GateError, OSError, ValueError):
            pass
        try:
            self.process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()
        self.log.close()


def render_gsp(simulator_binary: Path, bundle: Path, frames: list[Frame], records: list[dict],
               work: Path) -> dict[str, np.ndarray]:
    shots = work / "gsp"
    shots.mkdir(exist_ok=True)
    simulator = Simulator(simulator_binary, bundle, work / "simulator.log")
    images = {}
    try:
        if simulator.call("capabilities")["scene_count"] != len(frames):
            raise GateError("the bundle's scene count differs from the grid")
        for index, (frame, record) in enumerate(zip(frames, records)):
            simulator.call("goto_scene", {"scene": index})
            # GSP 1.6 defers scene activation to a frame boundary. A successful
            # goto reply only queues the switch; earlier writes hit the old
            # scene and disappear when the requested scene is instantiated.
            simulator.call("wait", {"frames": 3})
            binds = {bind["name"]: bind["bind_id"] for bind in record["api"]["scenes"][0]["binds"]}
            for label in frame.labels:
                if label.bind:
                    result = simulator.call("set_text", {"bind_id": binds[label.bind], "text": label.text})
                    if result and result.get("result_code", 0):
                        raise GateError(f"{frame.name}: set_text {label.bind} -> {result}")
            simulator.call("wait", {"frames": 3})
            first = simulator.screenshot(shots / f"{frame.name}.rgb565")
            simulator.call("wait", {"frames": 3})
            second = simulator.screenshot(shots / f"{frame.name}.again.rgb565")
            if not np.array_equal(first, second):
                raise GateError(f"{frame.name}: two screenshots of a settled frame differ")
            images[frame.name] = first
    finally:
        simulator.close()
    return images


# --- comparison ------------------------------------------------------------------------

def channel_levels(image: np.ndarray) -> np.ndarray:
    image = image.astype(np.int32)
    return np.stack(((image >> 11) & 0x1F, (image >> 5) & 0x3F, image & 0x1F), axis=-1)


def compare(gsp: np.ndarray, emulated: np.ndarray, reference: np.ndarray, cover: np.ndarray,
            overlap_tolerance: np.ndarray = OVERLAP_TOLERANCE) -> dict:
    """(a) against the emulation, exactly; (b) against the reference by cover class.

    Where the partial edges of two glyphs meet and no layer is fully covered,
    both renderers blend twice and the second blend starts from the first one's
    different result: up to 2/3/2 over all colours, not the 1/2/1 of one blend.
    Those pixels are counted apart and held to `overlap_tolerance`, by default
    the parity rule's 2 levels per channel; the pairs that can exceed it are
    kept out of UI text and out of the grid.
    """
    to_emulation = np.abs(channel_levels(gsp) - channel_levels(emulated))
    to_reference = np.abs(channel_levels(gsp) - channel_levels(reference))
    exact_class = (cover == COVER_BG) | (cover == COVER_FULL)
    overlap = cover == COVER_OVERLAP
    return {
        "emulation_pixels": int((to_emulation.max(axis=-1) > 0).sum()),
        "emulation_max": [int(v) for v in to_emulation.reshape(-1, 3).max(axis=0)],
        "reference_pixels": int((to_reference.max(axis=-1) > 0).sum()),
        "reference_max": [int(v) for v in to_reference[~overlap].reshape(-1, 3).max(axis=0, initial=0)],
        "exact_violations": int((exact_class & (to_reference.max(axis=-1) > 0)).sum()),
        "partial_violations": int(((cover == COVER_PARTIAL)
                                   & (to_reference > TOLERANCE).any(axis=-1)).sum()),
        "overlap_pixels": int(overlap.sum()),
        "overlap_max": [int(v) for v in to_reference[overlap].reshape(-1, 3).max(axis=0, initial=0)],
        "overlap_beyond_single": int((overlap & (to_reference > TOLERANCE).any(axis=-1)).sum()),
        "overlap_violations": int((overlap & (to_reference > overlap_tolerance).any(axis=-1)).sum()),
    }


def write_sheet(path: Path, reference: np.ndarray, gsp: np.ndarray, emulated: np.ndarray) -> None:
    from PIL import Image  # review output only

    def rgb(image: np.ndarray) -> np.ndarray:
        levels = channel_levels(image)
        return np.stack(((levels[..., 0] * 255 + 15) // 31, (levels[..., 1] * 255 + 31) // 63,
                         (levels[..., 2] * 255 + 15) // 31), axis=-1).astype(np.uint8)

    diff = np.clip(np.abs(rgb(gsp).astype(np.int32) - rgb(emulated).astype(np.int32)) * 16, 0, 255)
    Image.fromarray(np.concatenate((rgb(reference), rgb(gsp), rgb(emulated), diff.astype(np.uint8)),
                                   axis=1)).save(path)


# --- the gate ----------------------------------------------------------------------------

@dataclass
class Setup:
    fonts: dict[str, gsp_fonts.GlyphFont]            # what the GSP pipeline is given
    reference_fonts: dict[str, gsp_fonts.GlyphFont]  # the store's true fonts
    proxies: dict[str, Path]
    manifest: Path
    max_frames: int | None = None
    kinds: tuple[str, ...] = ("static", "runtime")
    coverage_scale: int = 17
    subset: set[int] | None = None       # plan only these codepoints (a quick run)
    drop_member: bool = False
    charset_drop: str = ""
    gspc_extra: tuple[str, ...] = ()
    overlap_tolerance: np.ndarray = field(default_factory=lambda: OVERLAP_TOLERANCE)


def gsp_tools() -> tuple[Path, Path]:
    lock = json.loads((ROOT / "tools" / "gsp_tools.lock.json").read_text(encoding="utf-8"))
    cache, host = check_gsp_tools.default_cache(), check_gsp_tools.host_id()
    problems = check_gsp_tools.check(lock, cache, host)
    if problems:
        missing = all("not installed" in problem or "no pin" in problem for problem in problems)
        raise GateError(("SKIP " if missing else "") + "; ".join(problems))
    return tuple(cache / name / f"v{lock['tools'][name]['version']}" / host / "bin" / name
                 for name in ("gspc", "sim"))


def committed_setup(names: list[str], max_frames: int | None = None) -> Setup:
    """The committed proxies of `names`, checked against their manifest and store fonts."""
    by_name = {entry.name: entry for entry in gsp_fonts.read_manifest(gsp_fonts.PROXY_MANIFEST).values()}
    fonts, proxies = {}, {}
    for name in names:
        entry = by_name.get(name)
        if entry is None:
            raise GateError(f"{name} has no proxy in {gsp_fonts.PROXY_MANIFEST}")
        font = gsp_fonts.load_source(entry)
        data = entry.proxy.read_bytes()
        if hashlib.sha256(data).hexdigest() != entry.proxy_sha256:
            raise GateError(f"{name}: the proxy manifest is stale; run gsp_fonts.py proxies")
        problems = gsp_fonts.check_proxy(font, data)
        if problems:
            raise GateError(f"{entry.proxy.name}: {problems[0]}")
        fonts[name], proxies[name] = font, entry.proxy
    return Setup(fonts, dict(fonts), proxies, gsp_fonts.PROXY_MANIFEST, max_frames)


def run_gate(setup: Setup, work: Path, sheets: Path | None = None,
             quiet: bool = False) -> tuple[bool, dict]:
    started = time.monotonic()
    gspc, simulator = gsp_tools()
    frames = [frame for name in setup.fonts
              for frame in plan_font(setup.reference_fonts[name], setup.max_frames, setup.kinds,
                                     setup.subset)]
    scenes_dir = work / "scenes"
    scenes_dir.mkdir(parents=True, exist_ok=True)
    scenes = []
    for frame in frames:
        path = scenes_dir / f"{frame.name}.json"
        path.write_text(json.dumps(scene_json(frame, setup.fonts, setup.proxies, setup.charset_drop),
                                   ensure_ascii=False), encoding="utf-8")
        scenes.append(path)
    timing = {"plan": time.monotonic() - started}

    def lap(name: str) -> None:
        timing[name] = time.monotonic() - started - sum(timing.values())

    bundle, gen_dir = work / "grid.gspb", work / "gen"
    shutil.rmtree(gen_dir, ignore_errors=True)
    run_gspc(gspc, scenes, bundle, gen_dir, setup.gspc_extra)
    lap("gspc")
    records = scene_records(gen_dir, frames)
    by_asset = gsp_fonts.fonts_from_gen_dir(gen_dir, gsp_fonts.read_manifest(setup.manifest),
                                         overrides=setup.fonts)
    data = bundle.read_bytes()
    if setup.drop_member:
        parsed = gspc_format.Gspb.parse(data)
        parsed.members.remove(parsed.font_packs()[0])
        data = parsed.to_bytes()
    data, rewritten = gsp_fonts.substitute_bundle(data, by_asset, coverage_scale=setup.coverage_scale)
    substituted = work / "grid_store.gspb"
    substituted.write_bytes(data)
    check_packs(frames, records, setup.proxies, {gfb.asset_id: gfb for gfb in rewritten},
                setup.reference_fonts)
    lap("substitute")
    gsp = render_gsp(simulator, substituted, frames, records, work)
    lap("simulator")
    report: dict[str, dict] = {}
    passed = True
    for frame in frames:
        emulated, cover = emulate(frame, setup.reference_fonts)
        reference, _ = emulate(frame, setup.reference_fonts, reference_blend)
        result = compare(gsp[frame.name], emulated, reference, cover, setup.overlap_tolerance)
        ok = not (result["emulation_pixels"] or result["exact_violations"]
                  or result["partial_violations"] or result["overlap_violations"])
        passed &= ok
        entry = report.setdefault(frame.font, {
            "frames": 0, "static": set(), "runtime": set(), "emulation_pixels": 0,
            "emulation_max": [0, 0, 0], "reference_pixels": 0, "reference_max": [0, 0, 0],
            "violations": 0, "overlap_pixels": 0, "overlap_beyond_single": 0, "overlap_max": [0, 0, 0],
            "failed": []})
        entry["frames"] += 1
        entry[frame.kind].update(ch for label in frame.labels for ch in label.text)
        for key in ("emulation_pixels", "reference_pixels", "overlap_pixels", "overlap_beyond_single"):
            entry[key] += result[key]
        for key in ("emulation_max", "reference_max", "overlap_max"):
            entry[key] = [max(a, b) for a, b in zip(entry[key], result[key])]
        entry["violations"] += (result["exact_violations"] + result["partial_violations"]
                                + result["overlap_violations"])
        if not ok:
            entry["failed"].append(frame.name)
            if sheets:
                sheets.mkdir(parents=True, exist_ok=True)
                write_sheet(sheets / f"{frame.name}.png", reference, gsp[frame.name], emulated)
    lap("compare")
    for name, entry in report.items():
        font = setup.reference_fonts[name]
        for kind in ("static", "runtime"):
            entry[kind] = len({ch for ch in entry[kind] if font.glyph_id(ord(ch))})
        entry["glyphs"] = len(font.codepoints())
        entry["kerned_pairs"] = len(gsp_fonts.kerned_glyph_pairs(font))
        entry["banned_pairs"] = len(banned_pairs(font))
    summary = {"fonts": report, "frames": len(frames), "seconds": round(time.monotonic() - started, 2),
               "timing": {key: round(value, 2) for key, value in timing.items()}, "passed": passed}
    if not quiet:
        print_report(summary)
    return passed, summary


def print_report(summary: dict) -> None:
    """One row per font. `kern`: kerned pairs, of which `banned` (pairs UI text may not
    contain) are kept apart; `emu px`: GSP against the store's layout + GSP blend; `ref
    px`: GSP pixels differing from the reference (the same layout, the reference's blend)
    at all, `max` their largest channel difference outside overlaps; `overlap`: pixels
    where two glyphs' partial edges meet, those beyond the single-blend 1/2/1, and their
    maximum (held to the parity rule's 2 levels)."""
    print(f"{'font':27s} {'glyphs':>6s} {'static':>6s} {'rt':>4s} {'kern':>4s} {'banned':>6s} "
          f"{'frames':>6s} {'emu px':>6s} {'ref px':>7s} {'max':>5s} "
          f"{'viol':>4s} {'overlap (>1/2/1, max)':>21s}")
    for name, entry in summary["fonts"].items():
        overlap = (f"{entry['overlap_pixels']} ({entry['overlap_beyond_single']}, "
                   f"{'/'.join(map(str, entry['overlap_max']))})")
        print(f"{name:27s} {entry['glyphs']:6d} {entry['static']:6d} {entry['runtime']:4d} "
              f"{entry['kerned_pairs']:4d} {entry['banned_pairs']:6d} {entry['frames']:6d} "
              f"{entry['emulation_pixels']:6d} "
              f"{entry['reference_pixels']:7d} {'/'.join(map(str, entry['reference_max'])):>5s} "
              f"{entry['violations']:4d} {overlap:>21s}"
              + (f"  FAILED {', '.join(entry['failed'][:4])}" if entry["failed"] else ""))
    timing = ", ".join(f"{key} {value:.1f}s" for key, value in summary["timing"].items())
    print(f"{summary['frames']} frames in {summary['seconds']:.1f}s ({timing}): "
          f"{'PASS' if summary['passed'] else 'FAIL'}")


# --- deliberate defects -------------------------------------------------------------------

def defect_setup(defect: str, work: Path) -> Setup:
    """The gate's input with one deliberate defect; the reference keeps the true fonts."""
    if defect == "pack-limit":
        setup = committed_setup(list(QUICK_FONTS), max_frames=1)
        setup.gspc_extra = ("--max-font-packs", str(len(QUICK_FONTS) - 1))
        return setup
    setup = committed_setup([DEFECT_FONT])
    true = setup.fonts[DEFECT_FONT]
    if defect == "coverage":
        setup.coverage_scale = 16  # the A4 level k is k * 17
        return setup
    if defect == "missing-font":
        setup.drop_member = True  # the bundle loses the font's GFB
        return setup
    if defect == "missing-glyph":
        # One runtime label's charset loses its first character, so the pack does too.
        setup.kinds = ("runtime",)
        text = plan_font(true, 1, ("runtime",))[0].labels[0].text
        setup.charset_drop = next(ch for ch in text if true.glyph_dsc(ord(ch)).box_w)
        return setup
    broken = copy.deepcopy(true)
    target = broken.glyph_id(ord("A"))
    glyph = broken.glyphs[target]
    if defect == "bearing":
        broken.glyphs[target] = dataclasses.replace(glyph, ofs_x=glyph.ofs_x + 1)
    elif defect == "advance":
        broken.glyphs[target] = dataclasses.replace(glyph, adv_w=glyph.adv_w + 16)
    pairs = gsp_fonts.kerned_glyph_pairs
    dropped = next(iter(pairs(true))) if defect == "kerning" else None
    proxy_dir = work / "proxies"
    proxy_dir.mkdir(parents=True, exist_ok=True)
    with mock.patch.object(gsp_fonts, "kerned_glyph_pairs",
                           lambda font: {k: v for k, v in pairs(font).items() if k != dropped}):
        data = gsp_fonts.build_proxy(broken)
    proxy = proxy_dir / f"{DEFECT_FONT}.ttf"
    proxy.write_bytes(data)
    manifest = proxy_dir / "proxy_manifest.json"
    manifest.write_text(json.dumps({"fonts": {DEFECT_FONT: {
        "source": os.path.relpath(true.store_path, proxy_dir),
        "sourceSha256": true.store_sha256, "proxy": proxy.name,
        "proxySha256": hashlib.sha256(data).hexdigest()}}}), encoding="utf-8")
    return Setup({DEFECT_FONT: broken}, {DEFECT_FONT: true}, {DEFECT_FONT: proxy}, manifest)


def prove(defects: list[str], work: Path) -> int:
    caught = 0
    for defect in defects:
        directory = work / f"defect-{defect}"
        shutil.rmtree(directory, ignore_errors=True)
        directory.mkdir(parents=True)
        try:
            passed, summary = run_gate(defect_setup(defect, directory), directory, quiet=True)
            failing = {name: entry for name, entry in summary["fonts"].items() if entry["failed"]}
            outcome = "; ".join(
                f"{name}: {entry['emulation_pixels']} px differ from the emulation (max "
                f"{'/'.join(map(str, entry['emulation_max']))}), {entry['violations']} px beyond "
                f"the rule against the reference (max {'/'.join(map(str, entry['reference_max']))}) in "
                f"{', '.join(entry['failed'])}" for name, entry in failing.items()) or "no difference"
        except (GateError, gsp_fonts.FontError) as exc:
            passed, outcome = False, f"refused: {exc}"
        caught += not passed
        print(f"{'CAUGHT' if not passed else 'MISSED'} {defect}: {outcome[:600]}", flush=True)
    print(f"deliberate defects caught: {caught}/{len(defects)}")
    return 0 if caught == len(defects) else 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--fonts", help="comma-separated font names (default: every tier font)")
    parser.add_argument("--quick", action="store_true",
                        help=f"one frame of each kind for {', '.join(QUICK_FONTS)}")
    parser.add_argument("--max-frames", type=int, help="frames per font and kind")
    parser.add_argument("--work-dir", type=Path, help="keep scenes, bundles and frames here")
    parser.add_argument("--sheets", type=Path,
                        help="write reference | GSP | emulation | diff PNGs of failures")
    parser.add_argument("--json", type=Path, help="write the report as JSON")
    parser.add_argument("--overlap-tolerance",
                        default=",".join(map(str, OVERLAP_TOLERANCE)),
                        help="R,G,B levels allowed where the partial edges of two glyphs meet "
                             "(default: the parity rule's 2 levels per channel)")
    parser.add_argument("--inject", choices=DEFECTS, help="run with one deliberate defect")
    parser.add_argument("--prove-bugs", action="store_true",
                        help="run every deliberate defect; pass only if each one fails the gate")
    args = parser.parse_args(argv)
    try:
        overlap_tolerance = np.array([int(v) for v in args.overlap_tolerance.split(",")])
        if overlap_tolerance.shape != (3,) or (overlap_tolerance < 0).any():
            raise ValueError
    except ValueError:
        parser.error("--overlap-tolerance takes three levels, e.g. 2,2,2")
    temporary = None
    work = args.work_dir
    if work is None:
        temporary = tempfile.TemporaryDirectory(prefix="gsp-font-grid-")
        work = Path(temporary.name)
    else:
        marker = work / WORK_MARKER
        if work.exists() and any(work.iterdir()) and not marker.exists():
            parser.error(f"--work-dir {work} is not empty and not a font grid work directory")
        shutil.rmtree(work, ignore_errors=True)
        work.mkdir(parents=True)
        marker.touch()
    try:
        if args.prove_bugs or args.inject:
            return prove(list(DEFECTS) if args.prove_bugs else [args.inject], work)
        names = (args.fonts.split(",") if args.fonts else
                 list(QUICK_FONTS) if args.quick else [path.stem for path in gsp_fonts.tier_fonts()])
        max_frames = 1 if args.quick and args.max_frames is None else args.max_frames
        setup = committed_setup(names, max_frames)
        setup.overlap_tolerance = overlap_tolerance
        passed, summary = run_gate(setup, work, args.sheets)
        if args.json:
            args.json.write_text(json.dumps(summary, indent=1) + "\n", encoding="utf-8")
        return 0 if passed else 1
    except (GateError, gsp_fonts.FontError) as exc:
        message = str(exc)
        if message.startswith("SKIP "):
            print(f"font grid: skipped, {message[5:]}", file=sys.stderr)
            return SKIP
        print(f"font grid: FAIL: {message}", file=sys.stderr)
        return 1
    finally:
        if temporary:
            temporary.cleanup()


if __name__ == "__main__":
    raise SystemExit(main())
