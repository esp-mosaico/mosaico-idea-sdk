#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Subset a Source Han / Noto Sans CJK SC font to the canonical 6,653 conversation codepoints.

Host-side regeneration tool only (requires fontTools / pyftsubset). Normal ESP-IDF
firmware builds consume the committed output file directly with zero fontTools
dependency.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SOURCE = ROOT / "components/mosaico_fonts/source/SourceHanSansSC-Normal.otf"
DEFAULT_CODEPOINTS = ROOT / "components/mosaico_fonts/source/conversation-codepoints.json"
DEFAULT_OUTPUT = ROOT / "components/mosaico_fonts/assets/mosaico_conversation_subset.otf"
# Two glyphs supplied by the mosaico_body_24 fallback in the split conversation catalog.
EXTRA_FALLBACK_CODEPOINTS = (0x76F9, 0x7BDD)


def load_codepoints(path: Path) -> list[int]:
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, list) or not all(isinstance(cp, int) for cp in data):
        raise ValueError(f"{path}: expected JSON list of integer codepoints")
    return sorted(set(data) | set(EXTRA_FALLBACK_CODEPOINTS))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--source", type=Path, default=DEFAULT_SOURCE)
    parser.add_argument("--font-number", type=int, default=None,
                        help="TTC face index when --source is a .ttc collection (e.g. 17 for Noto Sans CJK SC Medium)")
    parser.add_argument("--codepoints", type=Path, default=DEFAULT_CODEPOINTS)
    parser.add_argument("-o", "--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--pyftsubset", default=shutil.which("pyftsubset") or "pyftsubset")
    args = parser.parse_args(argv)

    cps = load_codepoints(args.codepoints)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="mosaico-subset-") as tmpdir:
        tmp = Path(tmpdir)
        cp_file = tmp / "unicodes.txt"
        cp_file.write_text("\n".join(f"U+{cp:04X}" for cp in cps) + "\n", encoding="utf-8")
        out_tmp = tmp / "subset.otf"
        cmd = [
            str(args.pyftsubset),
            str(args.source),
            *([] if args.font_number is None else [f"--font-number={args.font_number}"]),
            f"--unicodes-file={cp_file}",
            f"--output-file={out_tmp}",
            "--desubroutinize",
            "--no-hinting",
            "--layout-features=",
            "--notdef-outline",
        ]
        subprocess.run(cmd, check=True)
        raw = out_tmp.read_bytes()
        if raw[:4] not in (b"OTTO", b"\x00\x01\x00\x00", b"true"):
            raise RuntimeError(f"unexpected SFNT magic: {raw[:4]!r}")
        args.output.write_bytes(raw)

    digest = hashlib.sha256(raw).hexdigest()
    print(f"subset font: {args.output} ({len(raw)} bytes, {len(cps)} requested codepoints, sha256={digest})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
