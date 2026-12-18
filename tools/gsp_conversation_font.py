#!/usr/bin/env python3
"""The GSP port's conversation-font gate: every glyph of the conversation font, GSP against the reference.

M4's gate for decision O13. The conversation font is not one of the framework's
tier fonts: it is the Noto conversation font of the glyph store
(components/mosaico_fonts/glyphs/font_noto_common_24_4.mgf), plus the two
codepoints the reference drew through its `mosaico_body_24` fallback. On GSP
it is a *font catalog*: the same 6,651 drawable glyphs as an 8-bit GSP pack,
built at build time and written to the `font` partition, because GSP has no
fallback and no font compression (tools/mosaico_font_catalog.py).

The gate is the M3 font gate (tools/gsp_font_grid.py) pointed at that font, with
two differences that follow from what conversation text is:

- **Every pair is allowed.** A toast or a reply is whatever a person or the
  assistant says, so O2's ban on pairs whose overlapping edges differ by more
  than 2 levels cannot apply. Decision O14 bounds them at 2/3/2 instead
  (register entry D17), and a full run *proves* that bound over the font: it
  measures every overlapping ordered pair and fails if one exceeds it.
- **Runtime text only, in one scene.** The glyphs arrive through `set_text` as
  they do on the device; one scene declares the whole charset, so the pack the
  simulator renders is the pack the catalog holds.

Each frame is compared exactly as M3's is:

a) against the emulation "the store's layout + GSP blend": no pixel may differ;
b) against the reference, the same layout blended as the LVGL UI blended:
   background and fully covered pixels exact, a pixel with one partial glyph
   layer within 1/2/1, and pixels where two glyph edges overlap within 2/3/2
   (D17). While the LVGL UI was part of the framework this gate proved that
   model equal to real LVGL, which loaded the same font with the same fallback.

--quick runs a few frames (the fast test conversation_font_quick); the full run
is this command with no arguments. --prove-bugs applies deliberate defects, each
of which the gate must fail. Exit status 77 means skipped: the pinned GSP tools
are not installed.
"""

from __future__ import annotations

import argparse
import json
import shutil
import sys
import tempfile
import time
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "components" / "mosaico_fonts" / "tools"))

import gsp_font_grid as grid  # noqa: E402
import gsp_fonts  # noqa: E402

SKIP = grid.SKIP
FONT = gsp_fonts.CONVERSATION_PROXY_NAME
# Decision O14: overlapping glyph edges in conversation text, register entry D17.
D17_TOLERANCE = np.array((2, 3, 2))
QUICK_FRAMES = 3
QUICK_STEP = 24     # a quick run takes every 24th codepoint of the font
DEFECTS = ("coverage", "fallback-not-merged", "missing-glyph", "missing-font", "overlap-bound")


def conversation_setup(max_frames: int | None = None, quick: bool = False) -> grid.Setup:
    """The committed conversation proxy and the font it stands for, with O14's bound."""
    setup = grid.committed_setup([FONT], max_frames)
    for font in (*setup.fonts.values(), *setup.reference_fonts.values()):
        font.overlap_limits = tuple(int(v) for v in D17_TOLERANCE)
    setup.kinds = ("runtime",)
    setup.overlap_tolerance = D17_TOLERANCE
    if quick:
        # Planning 6,651 glyphs into rows costs more than rendering them, so a
        # quick run spreads its glyphs over the font instead: every QUICK_STEP-th
        # codepoint, plus the two the fallback merges in, which are the ones a
        # broken merge loses.
        font = setup.reference_fonts[FONT]
        codepoints = sorted(font.codepoints())
        asset, fallback = gsp_fonts.conversation_source()
        merged = gsp_fonts.fallback_codepoints(gsp_fonts.GlyphFont.from_file(asset),
                                               gsp_fonts.GlyphFont.from_file(fallback))
        setup.subset = set(codepoints[::QUICK_STEP]) | set(merged)
    return setup


def prove_the_bound(font: gsp_fonts.GlyphFont, limits=D17_TOLERANCE) -> dict:
    """Every overlapping ordered pair of the font against O14's 2/3/2 (D17).

    `overlap_pairs` is the worst difference over every foreground/background
    colour, so this bounds any conversation text, not only the text a frame
    happens to show. It takes about twelve seconds, which is why only a full run
    does it.
    """
    started = time.monotonic()
    pairs = gsp_fonts.overlap_pairs(font)
    beyond = {pair: worst for pair, worst in pairs.items()
              if any(value > limit for value, limit in zip(worst, limits))}
    worst = [max((worst[channel] for worst in pairs.values()), default=0) for channel in range(3)]
    first = sorted(beyond.items(), key=lambda item: -max(item[1]))[:8]
    by_glyph = {gid: cp for cp, gid in reversed(list(font.codepoints().items()))}
    return {
        "pairs": len(pairs),
        "beyond_single_blend": sum(1 for worst in pairs.values() if max(worst) > 2),
        "beyond_d17": len(beyond),
        "worst": worst,
        "examples": [f"{chr(by_glyph[a])}{chr(by_glyph[b])} {list(worst)}"
                     for (a, b), worst in first if a in by_glyph and b in by_glyph],
        "seconds": round(time.monotonic() - started, 1),
    }


def defect_setup(defect: str, work: Path) -> grid.Setup:
    """The gate's input with one deliberate defect; the reference keeps the true font."""
    setup = conversation_setup(max_frames=QUICK_FRAMES, quick=True)
    if defect == "coverage":
        setup.coverage_scale = 16        # the A4 level k is k * 17
    elif defect == "missing-font":
        setup.drop_member = True         # the bundle loses the conversation pack
    elif defect == "fallback-not-merged":
        # The raw store font, without mosaico_body_24's two glyphs: GSP would draw
        # the replacement box where the reference draws 盹 and 篝.
        asset, _ = gsp_fonts.conversation_source()
        raw = gsp_fonts.GlyphFont.from_file(asset)
        raw.name = FONT
        raw.overlap_limits = tuple(int(v) for v in D17_TOLERANCE)
        setup.fonts = {FONT: raw}
    elif defect == "missing-glyph":
        # A character this run really draws, so the pack loses a glyph a label
        # asks for: the reference draws it, GSP the replacement box.
        true = setup.reference_fonts[FONT]
        text = grid.plan_font(true, 1, ("runtime",), setup.subset)[0].labels[0].text
        setup.charset_drop = next(ch for ch in text if true.glyph_dsc(ord(ch)).box_w)
    return setup


def prove(defects: list[str], work: Path) -> int:
    caught = 0
    for defect in defects:
        if defect == "overlap-bound":
            # Not a frame defect: it proves the bound check itself. Held to
            # O15's 2/2/2 instead of O14's 2/3/2, the font must fail.
            font = conversation_setup().reference_fonts[FONT]
            bound = prove_the_bound(font, (2, 2, 2))
            ok = bound["beyond_d17"] > 0
            caught += ok
            print(f"{'CAUGHT' if ok else 'MISSED'} {defect}: {bound['beyond_d17']} pairs beyond "
                  f"2/2/2 (e.g. {', '.join(bound['examples'][:3])})", flush=True)
            continue
        directory = work / f"defect-{defect}"
        shutil.rmtree(directory, ignore_errors=True)
        directory.mkdir(parents=True)
        try:
            passed, summary = grid.run_gate(defect_setup(defect, directory), directory, quiet=True)
            entry = summary["fonts"].get(FONT, {})
            outcome = (f"{entry.get('emulation_pixels', 0)} px differ from the emulation, "
                       f"{entry.get('violations', 0)} px beyond the rule against the reference, in "
                       f"{', '.join(entry.get('failed', [])) or 'no frame'}")
        except (grid.GateError, gsp_fonts.FontError) as exc:
            passed, outcome = False, f"refused: {exc}"
        caught += not passed
        print(f"{'CAUGHT' if not passed else 'MISSED'} {defect}: {outcome[:400]}", flush=True)
    print(f"deliberate defects caught: {caught}/{len(defects)}")
    return 0 if caught == len(defects) else 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--quick", action="store_true",
                        help=f"{QUICK_FRAMES} frames (the fast test conversation_font_quick)")
    parser.add_argument("--max-frames", type=int, help="frames to render")
    parser.add_argument("--work-dir", type=Path, help="keep scenes, bundles and frames here")
    parser.add_argument("--sheets", type=Path, help="reference | GSP | emulation | diff PNGs of failures")
    parser.add_argument("--json", type=Path, help="write the report as JSON")
    parser.add_argument("--prove-bugs", action="store_true",
                        help="run every deliberate defect; pass only if each one fails the gate")
    args = parser.parse_args(argv)
    temporary = None
    work = args.work_dir
    if work is None:
        temporary = tempfile.TemporaryDirectory(prefix="gsp-conversation-font-")
        work = Path(temporary.name)
    else:
        marker = work / grid.WORK_MARKER
        if work.exists() and any(work.iterdir()) and not marker.exists():
            parser.error(f"--work-dir {work} is not empty and not a font grid work directory")
        shutil.rmtree(work, ignore_errors=True)
        work.mkdir(parents=True)
        marker.touch()
    try:
        if args.prove_bugs:
            return prove(list(DEFECTS), work)
        frames = args.max_frames if args.max_frames is not None else (
            QUICK_FRAMES if args.quick else None)
        setup = conversation_setup(frames, quick=args.quick)
        passed, summary = grid.run_gate(setup, work, args.sheets)
        if not args.quick and frames is None:
            bound = prove_the_bound(setup.reference_fonts[FONT])
            summary["overlap_bound"] = bound
            print(f"O14 / D17 over the whole font: {bound['pairs']} overlapping ordered pairs, "
                  f"{bound['beyond_single_blend']} beyond one blend's 1/2/1, "
                  f"{bound['beyond_d17']} beyond 2/3/2; worst "
                  f"{'/'.join(map(str, bound['worst']))} ({bound['seconds']}s)")
            if bound["beyond_d17"]:
                print("conversation font: FAIL: pairs beyond D17: "
                      + ", ".join(bound["examples"]), file=sys.stderr)
                passed = False
        summary["passed"] = passed
        if args.json:
            args.json.write_text(json.dumps(summary, indent=1, ensure_ascii=False) + "\n",
                                 encoding="utf-8")
        return 0 if passed else 1
    except (grid.GateError, gsp_fonts.FontError) as exc:
        message = str(exc)
        if message.startswith("SKIP "):
            print(f"conversation font: skipped, {message[5:]}", file=sys.stderr)
            return SKIP
        print(f"conversation font: FAIL: {message}", file=sys.stderr)
        return 1
    finally:
        if temporary:
            temporary.cleanup()


if __name__ == "__main__":
    raise SystemExit(main())
