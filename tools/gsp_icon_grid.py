#!/usr/bin/env python3
"""The GSP port's icon gate: every native icon, drawn by GSP as an icon-font glyph, against the reference.

The framework colours its icons through icon-font labels. For every mask of the icon
font (components/mosaico_fonts/tools/icon_font.py, the glyph store's masks) and
every colour pair, the grid places one label whose box is the image's box,
which is the placement rule the icon font is built for; once as static labels
and once as runtime labels set through their binds. Rows cycle through colour
pairs authored as bit-replicated RGB565 (O4): the runtime's own icon colours on
their backgrounds, and the font gate's five stress pairs.

gspc builds all scenes into one bundle with the icon font's proxy, the
substitution writes the masks' coverage into the icon pack
(gsp_fonts.substitute_bundle) and the GSP simulator renders each frame
twice. Each frame is compared with:

a) the emulation "image placement + GSP blend": every mask where the image
   goes, blended with GSP's formula. No pixel may differ: coverage and position
   are exact.
b) the reference, the same placement blended as the LVGL UI blended its A8
   icon images (the font gate's `reference_blend`): background and fully
   covered pixels exact, partially covered pixels within 1/2/1 levels (R/G/B),
   the single-blend tolerance. While
   the LVGL UI was part of the framework this gate proved that model equal to
   real LVGL drawing every icon as the runtime drew it; sim/test_icon_fade.c
   holds the icons' reference pixels to what was recorded then.

Results are reported per icon size. It fails loudly when gspc fails, when the
bundle holds more than the one icon pack, when a label's codepoint is not in
the pack, and when a frame's two screenshots differ. Fades are
sim/test_icon_fade.c's.

--quick runs one icon of every size on three colour pairs (the fast test
icon_grid_quick). --inject runs the gate with one deliberate defect, which
must make it fail; --prove-bugs runs every defect and passes only when the
gate catches each one: a glyph one pixel off in the font (it rebuilds the
proxy and needs fontTools), one coverage value off by one, a label showing
the wrong codepoint, and a label box that ignores the placement rule.
"""

from __future__ import annotations

import argparse
import copy
import dataclasses
import json
import shutil
import sys
import tempfile
import time
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "components" / "mosaico_fonts" / "tools"))
sys.path.insert(0, str(ROOT / "tools"))

import gsp_font_grid as grid  # noqa: E402
import icon_font  # noqa: E402
import gsp_fonts  # noqa: E402

WIDTH, HEIGHT, MARGIN, ROW_GAP = grid.WIDTH, grid.HEIGHT, grid.MARGIN, grid.ROW_GAP
GAP = 3  # px between the icons of a row
SCREEN_BG = grid.SCREEN_BG
FONT = icon_font.FONT_NAME
TOLERANCE = grid.TOLERANCE  # 1/2/1: one blend of the same coverage
SKIP = grid.SKIP
WORK_MARKER = ".gsp_icon_grid"  # only a directory holding it is cleared for reuse


def hex565(rgb: int) -> int:
    """A 24-bit colour drawn into RGB565: every channel truncated (lv_color_hex())."""
    return ((rgb >> 16) & 0xF8) << 8 | ((rgb >> 8) & 0xFC) << 3 | (rgb & 0xFF) >> 3


# The runtime's icon colours on the backgrounds they are drawn over
# (mosaico_runtime_*.c); sim/test_icon_fade.c
# holds the same list for the fades.
RUNTIME_PAIRS = tuple((hex565(text), hex565(bg)) for text, bg in (
    (0xFFFFFF, 0x000000),  # text.primary on black: status bar, panel
    (0xFFFFFF, 0x111418),  # text.primary on the panel's quick-action buttons
    (0xAEB5C0, 0x000000),  # text.tertiary on black: arrows, expand
    (0x63DCA0, 0x000000),  # the external power badge
    (0x6FADFF, 0x000000),  # the Wi-Fi page icon
    (0xBCA7FF, 0x000000),  # the AI page, the voice card, the moon
    (0x71DBB6, 0x000000),  # the breath button icon
    (0xF39B62, 0x000000),  # theme accent 0: HUD, setup icons
    (0xBDA3F2, 0x000000),  # theme accent 1
))
COLOUR_PAIRS = RUNTIME_PAIRS + grid.COLOUR_PAIRS
QUICK_PAIRS = (RUNTIME_PAIRS[0], RUNTIME_PAIRS[2], grid.COLOUR_PAIRS[1])
DEFECTS = ("shift", "coverage", "codepoint", "placement")
DEFECT_ICON = "mosaico_icon_wifi_26"
WRONG_ICON = "mosaico_icon_wifi_off_26"  # what the codepoint defect shows instead


# The font gate's machinery raises it too (a missing tool raises "SKIP ...").
GateError = grid.GateError


# --- planning ------------------------------------------------------------------------

@dataclass
class IconLabel(grid.Label):
    icon: str = ""       # the mask drawn
    image_x: int = 0     # where the image goes
    image_y: int = 0


@dataclass
class Setup:
    icons: icon_font.IconSet       # what the GSP pipeline is given
    reference: icon_font.IconSet   # the true masks: the emulation and the reference
    proxy: Path
    names: list[str]
    pairs: tuple[tuple[int, int], ...] = COLOUR_PAIRS
    kinds: tuple[str, ...] = ("static", "runtime")
    text_override: dict[str, str] = field(default_factory=dict)  # icon -> label text
    line_box: bool = False  # label boxes one line high: the placement rule broken


def quick_icons(icons: icon_font.IconSet) -> list[str]:
    """The first icon of every size, in codepoint order."""
    seen, names = set(), []
    for mask in icons.masks:
        if (mask.width, mask.height) not in seen:
            seen.add((mask.width, mask.height))
            names.append(mask.name)
    return names


def plan(setup: Setup) -> list[grid.Frame]:
    """Frames of rows, one colour pair per row, each icon once per pair and kind.
    Icons sit vertically centred in their row, so their positions take both
    parities."""
    icons = setup.reference
    width = WIDTH - 2 * MARGIN
    order = sorted(setup.names, key=lambda name: (-icons.mask(name).height, setup.names.index(name)))
    frames: list[grid.Frame] = []
    for kind in setup.kinds:
        rows = []
        for fg, bg in setup.pairs:
            row, x, height = [], 0, 0
            for name in order:
                mask = icons.mask(name)
                if row and x + mask.width > width:
                    rows.append((fg, bg, height, row))
                    row, x, height = [], 0, 0
                row.append((name, x))
                x += mask.width + GAP
                height = max(height, mask.height)
            if row:
                rows.append((fg, bg, height, row))
        frame, y, count = None, 0, 0
        for fg, bg, height, row in rows:
            if frame is None or y + height > HEIGHT - MARGIN:
                frame = grid.Frame(f"icons_{kind}_{count}", FONT, kind)
                frames.append(frame)
                count += 1
                y = MARGIN
            frame.rects.append((0, y, WIDTH, height, bg))
            for name, x in row:
                mask = icons.mask(name)
                image_x, image_y = MARGIN + x, y + (height - mask.height) // 2
                box = setup.icons.label_box(name, image_x, image_y)
                if setup.line_box:
                    box = (box[0], box[1], box[2], setup.icons.line_height)
                bind = f"t{len(frame.labels)}" if kind == "runtime" else None
                text = setup.text_override.get(name, setup.icons.text(name))
                frame.labels.append(IconLabel(FONT, *box, fg, text, bind, name, image_x, image_y))
            y += height + ROW_GAP
    return frames


# --- image placement + GSP blend ---------------------------------------------------------

def mask_alpha(icons: icon_font.IconSet, name: str) -> np.ndarray:
    cache = icons.__dict__.setdefault("_alpha", {})
    if name not in cache:
        mask = icons.mask(name)
        cache[name] = np.frombuffer(mask.coverage(), np.uint8).reshape(mask.height, mask.width)
    return cache[name]


def emulate(frame: grid.Frame, icons: icon_font.IconSet, blend=grid.gsp_blend,
            base: tuple[np.ndarray, np.ndarray] | None = None) -> tuple[np.ndarray, np.ndarray]:
    """The frame with every mask where its image goes, blended with `blend`;
    plus each pixel's cover class. `base` (image, cover) is what the frame is drawn
    over instead of the grid's background (tools/gsp_sim_run.py)."""
    if base is None:
        image = np.full((HEIGHT, WIDTH), SCREEN_BG, np.uint16)
        cover = np.zeros((HEIGHT, WIDTH), np.uint8)
    else:
        image, cover = base[0].copy(), base[1].copy()
    for x, y, w, h, colour in frame.rects:
        image[y:y + h, x:x + w] = colour
    for label in frame.labels:
        alpha = mask_alpha(icons, label.icon)
        h, w = alpha.shape
        x0, y0 = max(label.image_x, 0), max(label.image_y, 0)
        x1, y1 = min(label.image_x + w, WIDTH), min(label.image_y + h, HEIGHT)
        if x0 >= x1 or y0 >= y1:
            continue
        a = alpha[y0 - label.image_y:y1 - label.image_y, x0 - label.image_x:x1 - label.image_x]
        region, classes = image[y0:y1, x0:x1], cover[y0:y1, x0:x1]
        drawn = a > 0
        region[drawn] = blend(label.fg, region[drawn], a[drawn])
        classes[drawn & (a < 255)] = grid.COVER_PARTIAL
        classes[drawn & (a == 255)] = grid.COVER_FULL
    return image, cover


# --- comparison, per icon size -----------------------------------------------------------------

def size_key(mask: icon_font.IconMask) -> str:
    return f"{mask.width}x{mask.height}"


def compare_icons(frame: grid.Frame, icons: icon_font.IconSet, gsp: np.ndarray, emulated: np.ndarray,
                  reference: np.ndarray, cover: np.ndarray, report: dict) -> None:
    """Add every label's image box to the per-size report."""
    to_emulation = np.abs(grid.channel_levels(gsp) - grid.channel_levels(emulated))
    to_reference = np.abs(grid.channel_levels(gsp) - grid.channel_levels(reference))
    for label in frame.labels:
        mask = icons.mask(label.icon)
        key = size_key(mask)
        entry = report.setdefault(key, {"icons": set(), "placements": 0, "partial": 0, "full": 0,
                                        "emulation_pixels": 0, "reference_pixels": 0,
                                        "reference_max": [0, 0, 0],
                                        "violations": 0, "failed": set()})
        box = (slice(max(label.image_y, 0), min(label.image_y + mask.height, HEIGHT)),
               slice(max(label.image_x, 0), min(label.image_x + mask.width, WIDTH)))
        emu, diff, classes = to_emulation[box], to_reference[box], cover[box]
        exact = (classes == grid.COVER_BG) | (classes == grid.COVER_FULL)
        violations = int((exact & (diff.max(axis=-1) > 0)).sum()
                         + ((classes == grid.COVER_PARTIAL) & (diff > TOLERANCE).any(axis=-1)).sum())
        emulation_pixels = int((emu.max(axis=-1) > 0).sum())
        entry["icons"].add(label.icon)
        entry["placements"] += 1
        entry["partial"] += int((classes == grid.COVER_PARTIAL).sum())
        entry["full"] += int((classes == grid.COVER_FULL).sum())
        entry["emulation_pixels"] += emulation_pixels
        entry["reference_pixels"] += int((diff.max(axis=-1) > 0).sum())
        entry["reference_max"] = [max(a, int(b)) for a, b in
                                  zip(entry["reference_max"], diff.reshape(-1, 3).max(axis=0, initial=0))]
        entry["violations"] += violations
        if emulation_pixels or violations:
            entry["failed"].add(label.icon)


# --- the gate ------------------------------------------------------------------------------------

def committed_setup(names: list[str] | None = None,
                    pairs: tuple[tuple[int, int], ...] = COLOUR_PAIRS) -> Setup:
    try:
        icons, proxy = icon_font.load_committed()
    except icon_font.IconError as exc:
        raise GateError(str(exc)) from None
    names = names or [mask.name for mask in icons.masks]
    unknown = [name for name in names if name not in icons.codepoints]
    if unknown:
        raise GateError(f"not in the icon font: {unknown}")
    return Setup(icons, icons, proxy, names, pairs)


def run_gate(setup: Setup, work: Path, sheets: Path | None = None,
             quiet: bool = False) -> tuple[bool, dict]:
    started = time.monotonic()
    gspc, simulator = grid.gsp_tools()
    frames = plan(setup)
    scenes_dir = work / "scenes"
    scenes_dir.mkdir(parents=True, exist_ok=True)
    scenes = []
    for frame in frames:
        path = scenes_dir / f"{frame.name}.json"
        path.write_text(json.dumps(grid.scene_json(frame, {FONT: setup.icons.font}, {FONT: setup.proxy}),
                                   ensure_ascii=False), encoding="utf-8")
        scenes.append(path)
    timing = {"plan": time.monotonic() - started}

    def lap(name: str) -> None:
        timing[name] = time.monotonic() - started - sum(timing.values())

    bundle, gen_dir = work / "grid.gspb", work / "gen"
    shutil.rmtree(gen_dir, ignore_errors=True)
    grid.run_gspc(gspc, scenes, bundle, gen_dir)
    lap("gspc")
    records = grid.scene_records(gen_dir, frames)
    by_asset = icon_font.bundle_fonts(gen_dir, setup.icons, setup.proxy, text_manifest=None)
    data, rewritten = gsp_fonts.substitute_bundle(bundle.read_bytes(), by_asset)
    if len(rewritten) != 1:
        raise GateError(f"the bundle holds {len(rewritten)} font packs; the icons need one")
    substituted = work / "grid_store.gspb"
    substituted.write_bytes(data)
    grid.check_packs(frames, records, {FONT: setup.proxy}, {gfb.asset_id: gfb for gfb in rewritten},
                     {FONT: setup.icons.font})
    lap("substitute")
    gsp = grid.render_gsp(simulator, substituted, frames, records, work)
    lap("simulator")
    sizes: dict[str, dict] = {}
    totals = {"emulation_pixels": 0, "exact_violations": 0, "partial_violations": 0, "failed": []}
    for frame in frames:
        emulated, cover = emulate(frame, setup.reference)
        reference, _ = emulate(frame, setup.reference, grid.reference_blend)
        result = grid.compare(gsp[frame.name], emulated, reference, cover)
        compare_icons(frame, setup.reference, gsp[frame.name], emulated, reference, cover, sizes)
        for key in ("emulation_pixels", "exact_violations", "partial_violations"):
            totals[key] += result[key]
        if result["emulation_pixels"] or result["exact_violations"] or result["partial_violations"]:
            totals["failed"].append(frame.name)
            if sheets:
                sheets.mkdir(parents=True, exist_ok=True)
                grid.write_sheet(sheets / f"{frame.name}.png", reference, gsp[frame.name], emulated)
    lap("compare")
    for entry in sizes.values():
        entry["icons"] = sorted(entry["icons"])
        entry["failed"] = sorted(entry["failed"])
    summary = {"sizes": dict(sorted(sizes.items(), key=lambda item: tuple(map(int, item[0].split("x"))))),
               "totals": totals, "frames": len(frames), "icons": len(setup.names),
               "pairs": len(setup.pairs), "packs": len(rewritten),
               "seconds": round(time.monotonic() - started, 2),
               "timing": {key: round(value, 2) for key, value in timing.items()},
               "passed": not totals["failed"]}
    if not quiet:
        print_report(summary)
    return summary["passed"], summary


def print_report(summary: dict) -> None:
    """One row per icon size. `emu px`: GSP against the image placement + GSP blend;
    `ref px`: GSP pixels differing from the reference (the same placement, the
    reference's blend) at all, `max` their largest channel difference (all partial
    coverage); `viol`: pixels beyond the rule (background or full coverage not exact,
    partial beyond 1/2/1)."""
    print(f"{'size':8s} {'icons':>5s} {'placed':>6s} {'partial':>8s} {'full':>7s} {'emu px':>6s} "
          f"{'ref px':>7s} {'max':>5s} {'viol':>4s}")
    for key, entry in summary["sizes"].items():
        print(f"{key:8s} {len(entry['icons']):5d} {entry['placements']:6d} {entry['partial']:8d} "
              f"{entry['full']:7d} {entry['emulation_pixels']:6d} {entry['reference_pixels']:7d} "
              f"{'/'.join(map(str, entry['reference_max'])):>5s} {entry['violations']:4d}"
              + (f"  FAILED {', '.join(entry['failed'][:4])}" if entry["failed"] else ""))
    totals = summary["totals"]
    timing = ", ".join(f"{key} {value:.1f}s" for key, value in summary["timing"].items())
    print(f"{summary['icons']} icons x {summary['pairs']} colour pairs, static and runtime: "
          f"{summary['frames']} frames, {summary['packs']} font pack; emulation {totals['emulation_pixels']} px, "
          f"beyond the rule {totals['exact_violations']} exact + {totals['partial_violations']} partial px; "
          f"{summary['seconds']:.1f}s ({timing}): {'PASS' if summary['passed'] else 'FAIL'}")


# --- deliberate defects ------------------------------------------------------------------------

def broken_icons(icons: icon_font.IconSet, name: str, **changes) -> icon_font.IconSet:
    """A copy of the icon set whose glyph for `name` has `changes`, or one coverage
    byte changed (`coverage_delta`)."""
    broken = copy.deepcopy(icons)
    gid = broken.codepoints[name] - icon_font.FIRST_CODEPOINT + 1
    glyph = broken.font.glyphs[gid]
    delta = changes.pop("coverage_delta", 0)
    if changes:
        broken.font.glyphs[gid] = dataclasses.replace(glyph, **changes)
    if delta:
        bitmap = bytearray(broken.font.bitmap)
        size = glyph.box_w * glyph.box_h
        index = next(i for i in range(glyph.bitmap_index, glyph.bitmap_index + size)
                     if 0 < bitmap[i] < 255 - delta)
        bitmap[index] += delta
        broken.font.bitmap = bytes(bitmap)
    return broken


def defect_setup(defect: str, work: Path, names: list[str] | None = None) -> Setup:
    """The gate's input with one deliberate defect; the reference and the emulation keep the truth."""
    setup = committed_setup(pairs=QUICK_PAIRS)
    setup.names = list(names or quick_icons(setup.icons))
    if DEFECT_ICON not in setup.names:
        setup.names.insert(0, DEFECT_ICON)
    true = setup.reference
    if defect == "shift":
        # The glyph one pixel higher in the font; gspc must compile its proxy.
        glyph = true.font.glyphs[true.codepoints[DEFECT_ICON] - icon_font.FIRST_CODEPOINT + 1]
        setup.icons = broken_icons(true, DEFECT_ICON, ofs_y=glyph.ofs_y + 1)
        proxy_dir = work / "proxies"
        proxy_dir.mkdir(parents=True, exist_ok=True)
        setup.proxy = proxy_dir / icon_font.PROXY_NAME
        setup.proxy.write_bytes(gsp_fonts.build_proxy(setup.icons.font))
    elif defect == "coverage":
        setup.icons = broken_icons(true, DEFECT_ICON, coverage_delta=1)
    elif defect == "codepoint":
        if WRONG_ICON not in setup.names:
            setup.names.append(WRONG_ICON)  # its glyph must be in the pack
        setup.text_override = {DEFECT_ICON: true.text(WRONG_ICON)}
    elif defect == "placement":
        setup.line_box = True
    else:
        raise ValueError(defect)
    return setup


def prove(defects: list[str], work: Path) -> int:
    caught = 0
    for defect in defects:
        directory = work / f"defect-{defect}"
        shutil.rmtree(directory, ignore_errors=True)
        directory.mkdir(parents=True)
        try:
            passed, summary = run_gate(defect_setup(defect, directory), directory, quiet=True)
            failing = {key: entry for key, entry in summary["sizes"].items() if entry["failed"]}
            outcome = "; ".join(
                f"{key}: {entry['emulation_pixels']} px differ from the emulation, "
                f"{entry['violations']} px beyond the rule against the reference (max "
                f"{'/'.join(map(str, entry['reference_max']))}) in {', '.join(entry['failed'])}"
                for key, entry in failing.items()) or "no difference"
        except (GateError, gsp_fonts.FontError, icon_font.IconError) as exc:
            passed, outcome = False, f"refused: {exc}"
        caught += not passed
        print(f"{'CAUGHT' if not passed else 'MISSED'} {defect}: {outcome[:600]}", flush=True)
    print(f"deliberate defects caught: {caught}/{len(defects)}")
    return 0 if caught == len(defects) else 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--icons", help="comma-separated asset names (default: every icon)")
    parser.add_argument("--quick", action="store_true",
                        help="one icon of every size on three colour pairs")
    parser.add_argument("--work-dir", type=Path, help="keep scenes, bundles and frames here")
    parser.add_argument("--sheets", type=Path,
                        help="write reference | GSP | emulation | diff PNGs of failures")
    parser.add_argument("--json", type=Path, help="write the report as JSON")
    parser.add_argument("--inject", choices=DEFECTS, help="run with one deliberate defect")
    parser.add_argument("--prove-bugs", action="store_true",
                        help="run every deliberate defect; pass only if each one fails the gate")
    args = parser.parse_args(argv)
    temporary = None
    work = args.work_dir
    if work is None:
        temporary = tempfile.TemporaryDirectory(prefix="gsp-icon-grid-")
        work = Path(temporary.name)
    else:
        marker = work / WORK_MARKER
        if work.exists() and any(work.iterdir()) and not marker.exists():
            parser.error(f"--work-dir {work} is not empty and not an icon grid work directory")
        shutil.rmtree(work, ignore_errors=True)
        work.mkdir(parents=True)
        marker.touch()
    try:
        if args.prove_bugs or args.inject:
            return prove(list(DEFECTS) if args.prove_bugs else [args.inject], work)
        setup = committed_setup(args.icons.split(",") if args.icons else None,
                                QUICK_PAIRS if args.quick else COLOUR_PAIRS)
        if args.quick and not args.icons:
            setup.names = quick_icons(setup.icons)
        passed, summary = run_gate(setup, work, args.sheets)
        if args.json:
            args.json.write_text(json.dumps(summary, indent=1) + "\n", encoding="utf-8")
        return 0 if passed else 1
    except (GateError, gsp_fonts.FontError, icon_font.IconError) as exc:
        message = str(exc)
        if message.startswith("SKIP "):
            print(f"icon grid: skipped, {message[5:]}", file=sys.stderr)
            return SKIP
        print(f"icon grid: FAIL: {message}", file=sys.stderr)
        return 1
    finally:
        if temporary:
            temporary.cleanup()


if __name__ == "__main__":
    raise SystemExit(main())
