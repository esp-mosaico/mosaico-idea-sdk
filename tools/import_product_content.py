#!/usr/bin/env python3
"""Normalize product-content delivery copy and layout JSON.

Delivery packages can contain richer metadata than the firmware manifest
needs. This tool produces the small, deterministic copy/layout files consumed
by the product template. It deliberately fails on ambiguous or off-screen
geometry instead of silently changing coordinates.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from typing import Any, Iterable


class ImportError(ValueError):
    """Raised when delivery content cannot be normalized without guessing."""


_REGION_ID_PARTS = re.compile(r"[^a-z0-9]+")


def _load_json(path: Path) -> Any:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError) as exc:
        raise ImportError(f"cannot read {path}: {exc}") from exc


def _nonempty_text(value: Any, location: str) -> str:
    if not isinstance(value, str) or not value.strip():
        raise ImportError(f"{location} must be a non-empty string")
    return value


def normalize_copy(document: Any, prefix: str | None = None) -> dict[str, dict[str, str]]:
    """Return the canonical ``key -> {zh, en}`` copy catalog."""

    if not isinstance(document, dict):
        raise ImportError("copy document must be an object")
    source = document.get("strings", document)
    if not isinstance(source, dict) or not source:
        raise ImportError("copy catalog must be a non-empty object")

    result: dict[str, dict[str, str]] = {}
    for key, value in source.items():
        if prefix is not None and not key.startswith(prefix):
            continue
        _nonempty_text(key, "copy key")
        if not isinstance(value, dict):
            raise ImportError(f"copy entry '{key}' must be an object")
        zh = value.get("zh", value.get("zh-CN"))
        en = value.get("en", value.get("en-US"))
        result[key] = {
            "zh": _nonempty_text(zh, f"copy entry '{key}'.zh"),
            "en": _nonempty_text(en, f"copy entry '{key}'.en"),
        }
    if not result:
        suffix = f" for prefix '{prefix}'" if prefix is not None else ""
        raise ImportError(f"copy catalog contains no entries{suffix}")
    return result


def _integer(value: Any, location: str) -> int:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ImportError(f"{location} must be an integer")
    integer = int(value)
    if integer != value:
        raise ImportError(f"{location} must not contain fractional pixels")
    return integer


def _region_id(source: str) -> str:
    value = _REGION_ID_PARTS.sub("-", source.lower()).strip("-")
    if not value:
        raise ImportError(f"layout region id '{source}' cannot be normalized")
    if value[0].isdigit():
        value = "region-" + value
    if len(value) > 127:
        raise ImportError(f"layout region id '{source}' exceeds 127 characters")
    return value


def _walk_rectangles(value: Any, path: tuple[str, ...]) -> Iterable[tuple[str, dict[str, Any]]]:
    if isinstance(value, dict):
        frame = value.get("frame")
        if isinstance(frame, dict) and all(key in frame for key in ("x", "y", "w", "h")):
            source_id = value.get("id")
            yield (source_id if isinstance(source_id, str) else ".".join(path), frame)
            for key, child in value.items():
                if key != "frame":
                    yield from _walk_rectangles(child, path + (str(key),))
            return
        if all(key in value for key in ("x", "y", "w", "h")):
            source_id = value.get("id")
            yield (source_id if isinstance(source_id, str) else ".".join(path), value)
            # A rectangle may still contain nested independent regions.
        for key, child in value.items():
            yield from _walk_rectangles(child, path + (str(key),))
    elif isinstance(value, list):
        for index, child in enumerate(value):
            yield from _walk_rectangles(child, path + (str(index),))


def normalize_layout(
    document: Any,
    *,
    width: int = 480,
    height: int = 480,
    prefix: str | None = None,
) -> dict[str, Any]:
    """Extract exact rectangular regions from supported delivery layouts."""

    if not isinstance(document, dict):
        raise ImportError("layout document must be an object")
    if width <= 0 or height <= 0:
        raise ImportError("screen dimensions must be positive")

    # Already-normalized template content still goes through the exact same
    # bounds, integer and duplicate-ID checks. Accepting it verbatim would let
    # hand-edited product files bypass the delivery gate.
    if set(document) == {"screen", "regions"}:
        screen = document.get("screen")
        normalized_regions = document.get("regions")
        if not isinstance(screen, dict) or not isinstance(normalized_regions, list):
            raise ImportError("normalized layout requires screen and regions objects")
        screen_width = _integer(screen.get("width"), "screen.width")
        screen_height = _integer(screen.get("height"), "screen.height")
        if screen_width != width or screen_height != height:
            raise ImportError(
                f"normalized layout is {screen_width}x{screen_height}, "
                f"expected {width}x{height}"
            )
        source = {}
        for index, region in enumerate(normalized_regions):
            if not isinstance(region, dict):
                raise ImportError(f"regions[{index}] must be an object")
            region_id = _nonempty_text(region.get("id"), f"regions[{index}].id")
            source[str(index)] = {
                "id": region_id,
                "frame": {
                    "x": region.get("x"),
                    "y": region.get("y"),
                    "w": region.get("width"),
                    "h": region.get("height"),
                },
            }
    elif isinstance(document.get("screens"), dict):
        source: Any = document["screens"]
    elif isinstance(document.get("layouts"), dict):
        source = document["layouts"]
    else:
        source = document

    if prefix is not None:
        if not isinstance(source, dict):
            raise ImportError("layout prefix requires an object catalog")
        source = {key: value for key, value in source.items() if key.startswith(prefix)}
        if not source:
            raise ImportError(f"layout catalog contains no entries for prefix '{prefix}'")

    regions: list[dict[str, int | str]] = []
    seen: set[str] = set()
    failures: list[str] = []
    for source_id, frame in _walk_rectangles(source, ("layout",)):
        try:
            region_id = _region_id(source_id)
            if region_id in seen:
                raise ImportError(
                    f"layout region id '{source_id}' normalizes to duplicate '{region_id}'"
                )
            x = _integer(frame["x"], f"{source_id}.x")
            y = _integer(frame["y"], f"{source_id}.y")
            region_width = _integer(frame["w"], f"{source_id}.w")
            region_height = _integer(frame["h"], f"{source_id}.h")
            if x < 0 or y < 0 or region_width <= 0 or region_height <= 0:
                raise ImportError(f"layout region '{source_id}' has invalid dimensions")
            if x + region_width > width or y + region_height > height:
                raise ImportError(f"layout region '{source_id}' extends outside {width}x{height}")
        except ImportError as exc:
            failures.append(str(exc))
            continue
        seen.add(region_id)
        regions.append(
            {
                "id": region_id,
                "x": x,
                "y": y,
                "width": region_width,
                "height": region_height,
            }
        )
    if failures:
        raise ImportError("layout import failed:\n" + "\n".join(f"- {item}" for item in failures))
    if not regions:
        raise ImportError("layout document contains no rectangular regions")
    return {"screen": {"width": width, "height": height}, "regions": regions}


def _write_json(path: Path, value: Any) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--copy", type=Path, required=True, help="Delivery copy JSON")
    parser.add_argument("--layout", type=Path, required=True, help="Delivery layout JSON")
    parser.add_argument("--output-copy", type=Path, required=True)
    parser.add_argument("--output-layout", type=Path, required=True)
    parser.add_argument("--copy-prefix", help="Import only matching copy keys")
    parser.add_argument("--layout-prefix", help="Import only matching layout entries")
    parser.add_argument("--width", type=int, default=480)
    parser.add_argument("--height", type=int, default=480)
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _parser().parse_args(argv)
    try:
        copy = normalize_copy(_load_json(args.copy), args.copy_prefix)
        layout = normalize_layout(
            _load_json(args.layout),
            width=args.width,
            height=args.height,
            prefix=args.layout_prefix,
        )
        _write_json(args.output_copy, copy)
        _write_json(args.output_layout, layout)
    except ImportError as exc:
        print(f"PRODUCT CONTENT IMPORT FAIL: {exc}", file=sys.stderr)
        return 1
    print(
        f"PRODUCT CONTENT IMPORT PASS: {len(copy)} strings, "
        f"{len(layout['regions'])} regions"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
