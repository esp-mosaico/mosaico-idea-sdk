#!/usr/bin/env python3
"""Every glyph a product draws must exist in the font it draws with.

Two halves, and only one of them generalises.

The MECHANISM is the framework's: strip comments, pull the string literals
out of the product's C sources, take the non-ASCII characters, union that
with copy.json, and compare against the generated font manifest's charset.

The CLASSIFICATION is irreducibly the product's: which of its sources hold
text that reaches a label, and which hold Chinese that only software reads —
classifier keyword lists, tool schemas handed to a model, log strings. The
framework cannot know, and guessing either way is wrong: sweep everything in
and a keyword list adds hundreds of glyphs to a flash-resident font; sweep
too little and a label renders as a tofu box.

So the product declares the split in `fonts/ui_sources.json`, and this tool
enforces a third thing that neither half covers on its own: **a source that
grows Chinese literals without appearing in either list is an error.** That
is the check that matters. A product label in an unlisted source can otherwise
render only because an unrelated copy string happens to carry the same glyph;
deleting that string turns the label into a replacement box, and no gate should
stay silent.

Declaration format (fonts/ui_sources.json):

    {
      "rendered": ["main/product_content_adapter.c", "src/labels.c"],
      "not_rendered": {
        "src/voice_guard.c": "classifier keyword lists",
        "src/tool_schema.c": "MCP schema sent to the model"
      },
      "scan_dirs": ["src", "main", "host"]
    }

`not_rendered` is a mapping so each exclusion carries its reason. A bare list
is accepted too, but the reason is what stops the list becoming a dumping
ground.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys

DEFAULT_SCAN_DIRS = ("src", "main", "host")
SOURCE_SUFFIXES = {
    ".c", ".cc", ".cpp", ".cxx",
    ".h", ".hh", ".hpp", ".hxx", ".inc",
}


def non_ascii(text: str) -> set[str]:
    return {ch for ch in text if ord(ch) >= 0x80}


def c_string_text(source: str) -> str:
    """Return C/C++ string literal contents while ignoring comments.

    A regular expression cannot remove comments safely because `//` and
    `/*` are valid text inside a string (for example a URL). This small lexer
    only recognizes the boundaries needed by the glyph audit and preserves
    escaped bytes inside string literals.
    """
    strings: list[str] = []
    index = 0
    length = len(source)
    while index < length:
        if source.startswith("//", index):
            newline = source.find("\n", index + 2)
            index = length if newline < 0 else newline + 1
            continue
        if source.startswith("/*", index):
            closing = source.find("*/", index + 2)
            index = length if closing < 0 else closing + 2
            continue
        quote = source[index]
        if quote not in ('"', "'"):
            index += 1
            continue
        index += 1
        literal: list[str] = []
        while index < length:
            character = source[index]
            if character == "\\" and index + 1 < length:
                if quote == '"':
                    literal.extend((character, source[index + 1]))
                index += 2
                continue
            if character == quote:
                index += 1
                break
            if quote == '"':
                literal.append(character)
            index += 1
        if quote == '"':
            strings.append("".join(literal))
    return "".join(strings)


def load_declaration(product_root: Path) -> tuple[list[str], dict, list[str]]:
    path = product_root / "fonts" / "ui_sources.json"
    if not path.is_file():
        raise SystemExit(
            f"ERROR missing {path}\n"
            "Declare which sources hold drawn text. See the module docstring "
            "in the framework's tools/verify_product_ui_font_coverage.py."
        )
    data = json.loads(path.read_text(encoding="utf-8"))
    rendered = list(data.get("rendered", []))
    not_rendered = data.get("not_rendered", {})
    if isinstance(not_rendered, list):
        not_rendered = {name: "" for name in not_rendered}
    scan_dirs = list(data.get("scan_dirs", DEFAULT_SCAN_DIRS))
    return rendered, not_rendered, scan_dirs


def safe_source_path(root: Path, relative: object, location: str) -> Path:
    if not isinstance(relative, str) or not relative or "\\" in relative:
        raise SystemExit(f"ERROR {location} must be a product-relative POSIX path")
    candidate = Path(relative)
    if candidate.is_absolute() or ".." in candidate.parts:
        raise SystemExit(f"ERROR {location} must stay inside the product root")
    resolved = (root / candidate).resolve()
    try:
        resolved.relative_to(root)
    except ValueError as exc:
        raise SystemExit(f"ERROR {location} resolves outside the product root") from exc
    if resolved.suffix.lower() not in SOURCE_SUFFIXES or not resolved.is_file():
        raise SystemExit(f"ERROR {location} is not an existing C/C++ source: {relative}")
    return resolved


def safe_scan_directory(
    root: Path, relative: object, location: str
) -> Path | None:
    if not isinstance(relative, str) or not relative or "\\" in relative:
        raise SystemExit(f"ERROR {location} must be a product-relative POSIX path")
    candidate = Path(relative)
    if candidate.is_absolute() or ".." in candidate.parts:
        raise SystemExit(f"ERROR {location} must stay inside the product root")
    resolved = (root / candidate).resolve()
    try:
        resolved.relative_to(root)
    except ValueError as exc:
        raise SystemExit(f"ERROR {location} resolves outside the product root") from exc
    # Template declarations intentionally name the standard src/main/host
    # locations before every product needs all three. A missing optional
    # location contributes no sources; an existing non-directory remains a
    # configuration error.
    if not resolved.exists():
        return None
    if not resolved.is_dir():
        raise SystemExit(f"ERROR {location} is not an existing directory: {relative}")
    return resolved


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--product-root", type=Path, default=Path.cwd())
    args = parser.parse_args()
    root = args.product_root.resolve()

    rendered, not_rendered, scan_dirs = load_declaration(root)
    if not isinstance(rendered, list) or not isinstance(not_rendered, dict):
        raise SystemExit("ERROR fonts/ui_sources.json classifications are invalid")
    if not isinstance(scan_dirs, list):
        raise SystemExit("ERROR fonts/ui_sources.json scan_dirs must be an array")
    rendered_paths = {
        safe_source_path(root, relative, f"rendered[{index}]")
        for index, relative in enumerate(rendered)
    }
    excluded_paths: set[Path] = set()
    for index, (relative, reason) in enumerate(not_rendered.items()):
        if not isinstance(reason, str):
            raise SystemExit(
                f"ERROR not_rendered[{relative!r}] reason must be a string"
            )
        excluded_paths.add(
            safe_source_path(root, relative, f"not_rendered[{index}]")
        )
    overlap = rendered_paths & excluded_paths
    if overlap:
        names = ", ".join(sorted(path.relative_to(root).as_posix() for path in overlap))
        raise SystemExit(f"ERROR UI source classification overlaps: {names}")
    scan_paths = set()
    for index, relative in enumerate(scan_dirs):
        scan_path = safe_scan_directory(
            root, relative, f"scan_dirs[{index}]"
        )
        if scan_path is not None:
            scan_paths.add(scan_path)
    manifest = json.loads(
        (root / "fonts" / "font_manifest.json").read_text(encoding="utf-8"))
    available = set(manifest["fullCharset"])

    required: set[str] = set()
    copy_path = root / "content" / "copy.json"
    if copy_path.is_file():
        copy = json.loads(copy_path.read_text(encoding="utf-8"))
        for copy_id, translations in copy.items():
            if not isinstance(translations, dict):
                raise SystemExit(
                    f"ERROR {copy_id}: translations must be an object")
            for lang in ("zh", "en"):
                required |= non_ascii(str(translations.get(lang, "")))

    for path in rendered_paths:
        required |= non_ascii(c_string_text(path.read_text(encoding="utf-8")))

    # The anti-slip check. A new source with Chinese literals must be
    # classified, not silently covered by luck.
    classified = rendered_paths | excluded_paths
    unclassified = []
    for base in sorted(scan_paths):
        for path in sorted(base.rglob("*")):
            if not path.is_file() or path.suffix.lower() not in SOURCE_SUFFIXES:
                continue
            resolved = path.resolve()
            try:
                relative = resolved.relative_to(root).as_posix()
            except ValueError as exc:
                raise SystemExit(
                    f"ERROR scanned source resolves outside the product root: {path}"
                ) from exc
            if resolved in classified:
                continue
            if non_ascii(c_string_text(path.read_text(encoding="utf-8"))):
                unclassified.append(relative)
    if unclassified:
        print("ERROR these sources grew Chinese string literals and are in "
              "neither list in fonts/ui_sources.json.\n"
              "Add each to \"rendered\" (and make sure its glyphs reach the "
              "font) or to \"not_rendered\" with a reason:",
              file=sys.stderr)
        for relative in unclassified:
            print(f"  {relative}", file=sys.stderr)
        return 1

    missing = required - available
    if missing:
        print(f"ERROR product font is missing {len(missing)} code points: "
              f"{''.join(sorted(missing))!r}", file=sys.stderr)
        return 1

    print(f"PRODUCT UI FONT COVERAGE PASS: {len(required)} non-ASCII code "
          f"points across {len(rendered)} declared sources "
          f"({len(not_rendered)} excluded)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
