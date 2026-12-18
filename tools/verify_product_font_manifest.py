#!/usr/bin/env python3
"""Audit product font provenance, generated glyphs and chrome ownership.

A product's generated fonts are glyph store files, fonts/glyphs/<font>.mgf
(components/mosaico_fonts/FONT-SOURCE.md), which generate_fonts.mjs writes
from the product's manifest; this checks each one's codepoints against its
tier.

Lives in the framework, not in each product. It used to be a 363-line file
copied into the product repository, which meant the generator's charset and
tier rules existed twice — once in JavaScript in
tools/generate_product_font_manifest.mjs, once transcribed into Python here,
including a hand-written copy of JavaScript's sort order — in two languages,
in two repositories, with nothing tying them together. One copy is enough to
be wrong; two guarantee they will drift.

Run it as:
    python3 tools/verify_product_font_manifest.py --product-root /path/to/product
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parents[1]
                       / "components" / "mosaico_fonts" / "tools"))
import glyph_store  # noqa: E402


def _framework_root(product_root: Path) -> Path:
    canonical = os.environ.get("MOSAICO_IDEA_SDK_ROOT")
    return Path(
        canonical or product_root / "third_party" / "mosaico-idea-sdk"
    )


# Product root comes from --product-root; this file now lives in the
# framework so every product runs one implementation instead of copying
# 363 lines. See _resolve_roots() at the bottom.
ROOT = Path.cwd()
FONT_DIR = ROOT / "fonts"
MANIFEST_PATH = FONT_DIR / "font_manifest.json"
_BASELINE_ROOT = _framework_root(ROOT)
BASELINE_MANIFEST_PATH = (
    _BASELINE_ROOT / "components" / "mosaico_fonts" / "font_manifest.json"
)
SOURCE_INPUTS = {
    "../product.json": ROOT / "product.json",
    "../content/copy.json": ROOT / "content" / "copy.json",
    "extra_chars.txt": FONT_DIR / "extra_chars.txt",
    "tiers.json": FONT_DIR / "tiers.json",
}
ALWAYS_INCLUDED = "·×—…「」《》"


@dataclass
class Audit:
    hard_errors: list[str] = field(default_factory=list)
    input_drift: list[str] = field(default_factory=list)


def _load_json(path: Path) -> Any:
    return json.loads(path.read_text(encoding="utf-8"))


def _sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _collect(value: Any, characters: set[str]) -> None:
    if isinstance(value, str):
        characters.update(value)
    elif isinstance(value, list):
        for item in value:
            _collect(item, characters)
    elif isinstance(value, dict):
        for item in value.values():
            _collect(item, characters)


def _collect_extra(path: Path, characters: set[str]) -> None:
    text = path.read_text(encoding="utf-8")
    if text.lstrip().startswith(("{", "[", '"')):
        try:
            _collect(json.loads(text), characters)
            return
        except json.JSONDecodeError:
            pass
    characters.update(char for char in text if char not in "\r\n")


def _js_sorted(characters: set[str]) -> str:
    """Match JavaScript's default UTF-16 code-unit sort used by the generator."""
    return "".join(sorted(characters, key=lambda char: char.encode("utf-16-be")))


def _expected_charset(product: dict[str, Any], copy: Any) -> str:
    characters: set[str] = set()
    _collect(product.get("product", {}).get("name"), characters)
    for mode in product.get("modes", []):
        if not isinstance(mode, dict):
            continue
        _collect(mode.get("label"), characters)
        for style in mode.get("styles", []):
            if isinstance(style, dict):
                _collect(style.get("label"), characters)
    _collect(copy, characters)
    _collect_extra(FONT_DIR / "extra_chars.txt", characters)
    characters.update(chr(code) for code in range(0x20, 0x7F))
    characters.update(ALWAYS_INCLUDED)
    return _js_sorted(characters)


def _unique_codepoints(value: str) -> str:
    return "".join(dict.fromkeys(value))


def _font_symbol_prefix(meta: Any) -> str:
    """Prefix for generated font files, and therefore for the fonts' names.

    lv_font_conv names a font after its output file, and the glyph store file
    (``fonts/glyphs/<prefix>_<name>_<size>.mgf``) keeps that name, so a new
    prefix is a font regeneration. It is therefore opt-in per product rather
    than flipped centrally. A product moves to the canonical spelling by
    setting

        "fonts": { "symbolPrefix": "mosaico" }

    in its manifest and regenerating its fonts in the same commit. The default
    stays "mosaico" so products that have not migrated keep validating
    unchanged. The default is removed in 3.0.0.
    """

    if isinstance(meta, dict):
        prefix = meta.get("symbolPrefix")
        if isinstance(prefix, str) and prefix:
            return prefix
    return "mosaico"


def _expected_tiers(
    declarations: Any,
    full_charset: str,
    mixed_sources: bool,
    audit: Audit,
    symbol_prefix: str = "mosaico",
) -> list[dict[str, Any]]:
    if not isinstance(declarations, list) or not declarations:
        audit.hard_errors.append("fonts/tiers.json must be a non-empty array")
        return []

    result: list[dict[str, Any]] = []
    seen: set[tuple[str, int]] = set()
    for declaration in declarations:
        if not isinstance(declaration, dict):
            audit.hard_errors.append("fonts/tiers.json contains a non-object tier")
            continue
        name = declaration.get("name")
        size = declaration.get("sizePx")
        if (
            not isinstance(name, str)
            or re.fullmatch(r"[a-z][a-z0-9_]*", name) is None
            or not isinstance(size, int)
            or isinstance(size, bool)
            or size < 7
            or size > 200
        ):
            audit.hard_errors.append(f"invalid tier declaration: {declaration!r}")
            continue
        key = (name, size)
        if key in seen:
            audit.hard_errors.append(f"duplicate tier declaration: {name} {size}px")
            continue
        seen.add(key)

        has_subset = "subset" in declaration
        declared_subset = declaration.get("subset")
        if has_subset and not isinstance(declared_subset, str):
            audit.hard_errors.append(f"tier {name} subset must be a string")
            continue
        if has_subset:
            subset = _unique_codepoints("0123456789" + declared_subset)
        elif size >= 16 and declaration.get("tabular"):
            subset = "0123456789.%+-:· "
        else:
            subset = full_charset

        line_px = declaration.get("linePx")
        if not isinstance(line_px, int) or isinstance(line_px, bool):
            line_px = size + 4
        tier: dict[str, Any] = {
            "name": name,
            "sizePx": size,
            "linePx": line_px,
            "use": declaration.get("use") or "",
            "charsetChars": len(subset),
            "charset": "@full" if subset == full_charset else subset,
            "output": f"{symbol_prefix}_{name}_{size}.c",
        }
        if declaration.get("tabular"):
            tier["tabular"] = True
        if mixed_sources:
            role = declaration.get("fontRole")
            if not isinstance(role, str):
                audit.hard_errors.append(f"tier {name} has no fontRole")
            else:
                tier["fontRole"] = role
        result.append(tier)
    return result


def _chrome_strings(product: dict[str, Any]) -> list[tuple[str, str]]:
    values: list[tuple[str, str]] = []
    name = product.get("product", {}).get("name", {})
    if isinstance(name, dict):
        for language in ("zh", "en"):
            if isinstance(name.get(language), str):
                values.append((f"product.name.{language}", name[language]))
    for mode_index, mode in enumerate(product.get("modes", [])):
        if not isinstance(mode, dict):
            continue
        label = mode.get("label", {})
        if isinstance(label, dict):
            for language in ("zh", "en"):
                if isinstance(label.get(language), str):
                    values.append(
                        (f"modes[{mode_index}].label.{language}", label[language])
                    )
        for style_index, style in enumerate(mode.get("styles", [])):
            if not isinstance(style, dict):
                continue
            label = style.get("label", {})
            if isinstance(label, dict):
                for language in ("zh", "en"):
                    if isinstance(label.get(language), str):
                        values.append(
                            (
                                f"modes[{mode_index}].styles[{style_index}]"
                                f".label.{language}",
                                label[language],
                            )
                        )
    return values


def _describe_charset_drift(expected: str, actual: str) -> str:
    missing = "".join(sorted(set(expected) - set(actual)))
    extra = "".join(sorted(set(actual) - set(expected)))
    return (
        "fullCharset does not match current generator inputs "
        f"(missing={missing!r}, extra={extra!r})"
    )


def audit_font_manifest() -> Audit:
    audit = Audit()
    try:
        manifest = _load_json(MANIFEST_PATH)
        product = _load_json(ROOT / "product.json")
        copy = _load_json(ROOT / "content" / "copy.json")
        declarations = _load_json(FONT_DIR / "tiers.json")
    except (OSError, UnicodeError, json.JSONDecodeError) as exc:
        audit.hard_errors.append(f"cannot read font inputs: {exc}")
        return audit

    if not isinstance(manifest, dict) or not isinstance(product, dict):
        audit.hard_errors.append("font_manifest.json and product.json must be objects")
        return audit
    meta = manifest.get("meta")
    if not isinstance(meta, dict):
        audit.hard_errors.append("font manifest meta must be an object")
        return audit

    recorded_hashes = meta.get("sourceSha256")
    if not isinstance(recorded_hashes, dict):
        audit.input_drift.append("meta.sourceSha256 is missing or invalid")
    else:
        if set(recorded_hashes) != set(SOURCE_INPUTS):
            audit.input_drift.append(
                "meta.sourceSha256 input paths do not match the documented generator command"
            )
        for label, path in SOURCE_INPUTS.items():
            try:
                actual_hash = _sha256(path)
            except OSError as exc:
                audit.hard_errors.append(f"cannot hash {path}: {exc}")
                continue
            if recorded_hashes.get(label) != actual_hash:
                audit.input_drift.append(
                    f"{label} SHA-256 is stale: recorded={recorded_hashes.get(label)!r}, "
                    f"actual={actual_hash}"
                )

    expected_charset = _expected_charset(product, copy)
    actual_charset = manifest.get("fullCharset")
    if not isinstance(actual_charset, str):
        audit.hard_errors.append("font manifest fullCharset must be a string")
        actual_charset = ""
    elif actual_charset != expected_charset:
        audit.input_drift.append(
            _describe_charset_drift(expected_charset, actual_charset)
        )
    if manifest.get("fullCharsetChars") != len(actual_charset):
        audit.hard_errors.append("fullCharsetChars does not match fullCharset")

    mixed_sources = isinstance(meta.get("fontSources"), dict)
    expected_tiers = _expected_tiers(
        declarations, expected_charset, mixed_sources, audit,
        _font_symbol_prefix(meta),
    )
    if manifest.get("tiers") != expected_tiers:
        audit.input_drift.append("tiers do not match current tiers.json/fullCharset inputs")

    tiers = manifest.get("tiers")
    if not isinstance(tiers, list):
        audit.hard_errors.append("font manifest tiers must be an array")
        tiers = []
    for tier in tiers:
        if not isinstance(tier, dict):
            audit.hard_errors.append("font manifest contains a non-object tier")
            continue
        output = tier.get("output")
        charset = tier.get("charset")
        if not isinstance(output, str) or Path(output).name != output:
            audit.hard_errors.append(f"invalid generated font output: {output!r}")
            continue
        if charset == "@full":
            expected_glyphs = set(actual_charset)
        elif isinstance(charset, str):
            expected_glyphs = set(charset)
        else:
            audit.hard_errors.append(f"tier {tier.get('name')!r} has invalid charset")
            continue
        store_name = f"glyphs/{Path(output).stem}.mgf"
        store_path = FONT_DIR / store_name
        try:
            stored = glyph_store.decode_font(store_path.read_bytes(), store_name)
        except (OSError, glyph_store.StoreError) as exc:
            audit.hard_errors.append(f"cannot read {store_path}: {exc}")
            continue
        actual_glyphs = {chr(codepoint) for codepoint in stored.cmap}
        if actual_glyphs != expected_glyphs:
            missing = "".join(sorted(expected_glyphs - actual_glyphs))
            extra = "".join(sorted(actual_glyphs - expected_glyphs))
            audit.hard_errors.append(
                f"{store_name} glyphs differ from its manifest tier "
                f"(missing={missing!r}, extra={extra!r})"
            )

    try:
        baseline_charset = set(_load_json(BASELINE_MANIFEST_PATH)["fullCharset"])
        conv_store = BASELINE_MANIFEST_PATH.parent / "glyphs" / "font_noto_common_24_4.mgf"
        if conv_store.is_file():
            stored = glyph_store.decode_font(conv_store.read_bytes(), conv_store.name)
            baseline_charset.update(chr(cp) for cp in stored.cmap)
    except (OSError, UnicodeError, json.JSONDecodeError, KeyError, TypeError) as exc:
        audit.hard_errors.append(f"cannot read baseline chrome font manifest: {exc}")
    else:
        for location, value in _chrome_strings(product):
            missing = "".join(sorted(set(value) - baseline_charset))
            if missing:
                audit.hard_errors.append(
                    f"{location} needs baseline chrome glyphs not present: {missing!r}"
                )

    return audit


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--product-root", type=Path, default=Path.cwd(),
        help="the product repository to verify (default: cwd)")
    parser.add_argument(
        "--release-gate",
        action="store_true",
        help="Fail when manifest inputs have drifted since font generation",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    audit = audit_font_manifest()
    for error in audit.hard_errors:
        print(f"ERROR {error}", file=sys.stderr)
    if audit.hard_errors:
        return 1

    if audit.input_drift:
        prefix = "ERROR" if args.release_gate else "WARNING"
        for item in audit.input_drift:
            print(f"{prefix} {item}", file=sys.stderr)
        if args.release_gate:
            print(
                "ERROR regenerate font_manifest.json and every declared font source "
                "from the pinned company OTF files; updating hashes alone is invalid",
                file=sys.stderr,
            )
            return 1
        print(
            "FONT MANIFEST DEVELOPMENT PASS: generated glyphs match the checked-in "
            "manifest, but input drift blocks a release"
        )
        return 0

    print(
        "FONT MANIFEST PASS: inputs, generated glyphs and baseline chrome coverage"
    )
    return 0



def _resolve_roots() -> None:
    """Point the module-level paths at the product being verified."""
    global ROOT, FONT_DIR, MANIFEST_PATH, _BASELINE_ROOT, \
        BASELINE_MANIFEST_PATH, SOURCE_INPUTS
    parser = argparse.ArgumentParser(description="Verify a product font manifest")
    parser.add_argument("--product-root", type=Path, default=Path.cwd())
    parser.add_argument("--release-gate", action="store_true")
    args, _ = parser.parse_known_args()
    ROOT = args.product_root.resolve()
    FONT_DIR = ROOT / "fonts"
    MANIFEST_PATH = FONT_DIR / "font_manifest.json"
    _BASELINE_ROOT = _framework_root(ROOT)
    BASELINE_MANIFEST_PATH = (
        _BASELINE_ROOT / "components" / "mosaico_fonts" / "font_manifest.json")
    SOURCE_INPUTS = {
        "../product.json": ROOT / "product.json",
        "../content/copy.json": ROOT / "content" / "copy.json",
        "extra_chars.txt": FONT_DIR / "extra_chars.txt",
        "tiers.json": FONT_DIR / "tiers.json",
    }


if __name__ == "__main__":
    _resolve_roots()
    raise SystemExit(main())
