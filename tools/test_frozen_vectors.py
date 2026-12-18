#!/usr/bin/env python3
"""Negative controls of the frozen-vector tests (sim/test_opa.c, test_qr.c,
test_text_layout.c, test_icon_fade.c).

Each of those tests holds a module's outputs over its domain to SHA-256
digests recorded when the module was proven equal to LVGL 9.5. A digest check
that no longer depends on the module would pass forever, so each case here
copies one input (a module source, a header or an icon mask), changes it by
one level, builds the test against the copy and requires it to fail on the
part the change touches.

    test_frozen_vectors.py [--cc CC]

Needs a C compiler (default: $CC, else cc); the sim build passes its own.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SIM = ROOT / "sim"
CORE = ROOT / "components" / "mosaico_core"
QR = ROOT / "components" / "mosaico_qr"
MASKS = CORE / "assets" / "icons" / "masks"
GLYPHS = ROOT / "components" / "mosaico_fonts" / "glyphs"
CC = os.environ.get("CC", "cc")


@dataclass(frozen=True)
class Control:
    name: str
    test: str            # sim/test_<test>.c
    target: Path         # the file changed
    pattern: str         # a regular expression that must match exactly once
    replacement: str
    changed: str         # a part the test must report as CHANGED


def sources(test: str) -> list[Path]:
    port = CORE / "src" / "port"
    if test == "opa":
        return [port / "mosaico_opa.c"]
    if test == "qr":
        return sorted((QR / "src").glob("*.c"))
    if test == "text_layout":
        return [port / "mosaico_text_layout.c", port / "mosaico_opa.c", SIM / "glyph_store_font.c"]
    if test == "icon_fade":
        return [port / "mosaico_opa.c", SIM / "glyph_store_font.c"]
    raise ValueError(test)


CONTROLS = [
    Control("the LVGL mix rounds (mix + 3) >> 3", "opa", CORE / "src/port/mosaico_opa.c",
            r"\(mix \+ 4\) >> 3", "(mix + 3) >> 3", "mask model"),
    Control("an object at opa 253 enters its layer", "opa", CORE / "private/mosaico_opa.h",
            r"return obj_opa < MOSAICO_OPA_MAX \?", "return obj_opa <= MOSAICO_OPA_MAX ?",
            "opacity walk"),
    Control("the QR margin rounds up", "qr", QR / "src/mosaico_qr.c",
            r"int margin = \(obj_w - scaled\) / 2;", "int margin = (obj_w - scaled + 1) / 2;",
            "displayed pixels"),
    Control("centred lines round right", "text_layout", CORE / "src/port/mosaico_text_layout.c",
            r"line\.x \+= \(w - line\.width\) / 2;", "line.x += (w - line.width + 1) / 2;",
            "random labels"),
    Control("the placeholder box is 1 px wider", "text_layout", CORE / "src/port/mosaico_text_layout.c",
            r"dsc_out->box_w = \(uint16_t\)\(font_p->line_height / 2\);",
            "dsc_out->box_w = (uint16_t)(font_p->line_height / 2 + 1);", "glyphs"),
    Control("GSP's 8-bit blend rounds half up", "icon_fade", CORE / "src/port/mosaico_opa.c",
            r"\(f8 \* alpha \+ b8 \* \(255 - alpha\) \+ 127\) / 255",
            "(f8 * alpha + b8 * (255 - alpha) + 128) / 255", "status pulse"),
    Control("one wifi_26 mask pixel one level brighter", "icon_fade", MASKS / "mosaico_icon_wifi_26.pgm",
            "", "", "icon renders"),
]


def brighten_one_pixel(path: Path) -> None:
    data = bytearray(path.read_bytes())
    start = data.index(b"255\n") + 4
    index = next(i for i in range(start, len(data)) if 0 < data[i] < 255)
    data[index] += 1
    path.write_bytes(bytes(data))


def build_and_run(test: str, work: Path, control: Control | None = None) -> tuple[int, str]:
    """Build sim/test_<test>.c against copies of its inputs in `work`, with
    `control` applied to them, and run it: its exit code and output."""
    private = work / "private"
    shutil.copytree(CORE / "private", private)
    masks = work / "masks"
    shutil.copytree(MASKS, masks)
    files = []
    for source in sources(test):
        copy = work / source.name
        shutil.copyfile(source, copy)
        files.append(copy)
    if control and control.target.suffix == ".pgm":
        brighten_one_pixel(masks / control.target.name)
    elif control:
        copy = (private if control.target.suffix == ".h" else work) / control.target.name
        text = copy.read_text(encoding="utf-8")
        changed, count = re.subn(control.pattern, lambda _: control.replacement, text)
        if count != 1:
            raise AssertionError(f"{control.name}: the pattern matches {count} times in {control.target.name}")
        copy.write_text(changed, encoding="utf-8")
    binary = work / f"test_{test}"
    command = [CC, "-O2", "-std=c11", "-UNDEBUG",
               f'-DMOSAICO_GLYPH_DIR="{GLYPHS}"', f'-DMOSAICO_ICON_MASK_DIR="{masks}"',
               f"-I{SIM}", f"-I{private}", f"-I{QR / 'include'}", f"-I{QR / 'src'}", f"-I{CORE / 'include'}",
               str(SIM / f"test_{test}.c"), *map(str, files), "-o", str(binary), "-lm"]
    subprocess.run(command, check=True, capture_output=True, text=True)
    result = subprocess.run([str(binary)], capture_output=True, text=True)
    return result.returncode, result.stdout + result.stderr


class FrozenVectorControls(unittest.TestCase):
    def test_the_unchanged_copies_pass(self) -> None:
        # The harness itself: what it builds passes as the real tests do.
        for test in ("opa", "qr", "text_layout", "icon_fade"):
            with self.subTest(test=test), tempfile.TemporaryDirectory() as directory:
                code, output = build_and_run(test, Path(directory))
                self.assertEqual(code, 0, output[-2000:])
                self.assertNotIn("CHANGED", output)

    def test_each_one_level_change_fails_its_test(self) -> None:
        for control in CONTROLS:
            with self.subTest(control=control.name), tempfile.TemporaryDirectory() as directory:
                code, output = build_and_run(control.test, Path(directory), control)
                self.assertNotEqual(code, 0, f"{control.name}: the test still passes")
                changed = re.findall(r"^CHANGED ([^:]+):", output, re.M)
                self.assertIn(control.changed, changed, f"{control.name}: {changed}")


def main() -> int:
    global CC
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--cc", default=CC)
    args, rest = parser.parse_known_args()
    CC = args.cc
    program = unittest.main(argv=[sys.argv[0], *rest], exit=False)
    return 0 if program.result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
