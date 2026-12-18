#!/usr/bin/env python3
"""Check fixed native UI strings against the generated full font subset.

Unknown conversation text uses the separate 6651-glyph Flash asset; it is not
misrepresented as covered by this static-copy check.
"""
import importlib.util
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
parser_spec = importlib.util.spec_from_file_location(
    "product_ui_font_coverage", ROOT / "tools/verify_product_ui_font_coverage.py")
parser = importlib.util.module_from_spec(parser_spec)
parser_spec.loader.exec_module(parser)
manifest = json.loads((ROOT / "components/mosaico_fonts/font_manifest.json").read_text())
charset = set(manifest["fullCharset"])
sources = [*sorted((ROOT / "components/mosaico_core/src").rglob("*.c"))]
missing = {}
for source in sources:
    characters = parser.non_ascii(parser.c_string_text(source.read_text()))
    absent = characters - charset
    if absent:
        missing[str(source.relative_to(ROOT))] = "".join(sorted(absent))
if missing:
    print(json.dumps(missing, ensure_ascii=False, indent=2))
    raise SystemExit(1)
for symbol in ("mosaico_body_24", "mosaico_emphasis_20", "mosaico_title_36"):
    tier = next(t for t in manifest["tiers"] if t["output"] == f"fonts/{symbol}.c")
    if tier["charset"] != "@full":
        raise SystemExit(f"{symbol} must cover the full static-copy charset")
print(f"PASS: {len(sources)} native UI sources, {len(charset)} static glyphs, 0 missing")
