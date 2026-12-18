#!/usr/bin/env python3
"""Verify that an ESP-IDF build cannot bypass retained recovery."""

from __future__ import annotations

import argparse
import json
from pathlib import Path


REFUSAL_TARGET = "mosaico-retained-recovery-write-refused"
REFUSAL_TEXT = "Raw ESP-IDF flash is disabled"
STALE_WRITE_ARGFILES = (
    "flash_args",
    "flash_project_args",
    "app-flash_args",
    "flash_app_args",
    "encrypted_flash_args",
    "encrypted_app-flash_args",
)
MUTATING_COMMAND_MARKERS = (
    "SERIAL_TOOL_IS_WRITE_FLASH=1",
    "SERIAL_TOOL_ARGS=erase-flash",
    "erase_otadata",
    "SERIAL_TOOL_ARGS=merge-bin",
    "mkdfu.py write",
    "ESP_DFU_BIN=",
    "mkuf2.py;write",
)


class FlashGuardError(RuntimeError):
    """Raised when a generated build graph exposes an unsafe write path."""


def _build_blocks(ninja: str) -> list[tuple[str, str]]:
    lines = ninja.splitlines()
    starts = [index for index, line in enumerate(lines) if line.startswith("build ")]
    blocks: list[tuple[str, str]] = []
    for position, start in enumerate(starts):
        end = starts[position + 1] if position + 1 < len(starts) else len(lines)
        blocks.append((lines[start], "\n".join(lines[start:end])))
    return blocks


def _one_rule(blocks: list[tuple[str, str]], prefix: str) -> str:
    matches = [body for declaration, body in blocks if declaration.startswith(prefix)]
    if len(matches) != 1:
        raise FlashGuardError(
            f"expected exactly one Ninja rule starting with {prefix!r}, "
            f"found {len(matches)}"
        )
    return matches[0]


def verify(build_dir: Path) -> None:
    build_dir = build_dir.resolve()
    ninja_path = build_dir / "build.ninja"
    manifest_path = build_dir / "flasher_args.json"
    try:
        ninja = ninja_path.read_text(encoding="utf-8", errors="replace")
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise FlashGuardError(f"cannot inspect generated build: {error}") from error

    blocks = _build_blocks(ninja)
    refusal = _one_rule(
        blocks, f"build CMakeFiles/{REFUSAL_TARGET} "
    )
    if REFUSAL_TEXT not in refusal or "fail.cmake" not in refusal:
        raise FlashGuardError("the common flash-refusal target is not fail-closed")

    for prefix in ("build CMakeFiles/flash.util:", "build CMakeFiles/app-flash "):
        rule = _one_rule(blocks, prefix)
        if REFUSAL_TEXT not in rule or "write-flash" in rule:
            raise FlashGuardError(f"unsafe standard flash rule: {prefix}")

    guarded_mutations = 0
    for declaration, body in blocks:
        if "CUSTOM_COMMAND" not in declaration:
            continue
        if not any(marker in body for marker in MUTATING_COMMAND_MARKERS):
            continue
        guarded_mutations += 1
        if REFUSAL_TARGET not in declaration:
            raise FlashGuardError(
                "mutating Ninja rule does not depend on the refusal target: "
                f"{declaration[:240]}"
            )
    if guarded_mutations < 8:
        raise FlashGuardError(
            f"expected the reviewed IDF mutation surface, found {guarded_mutations} rules"
        )

    for relative in STALE_WRITE_ARGFILES:
        if (build_dir / relative).exists():
            raise FlashGuardError(f"stale write argument file remains: {relative}")

    if not isinstance(manifest, dict):
        raise FlashGuardError("flasher_args.json must contain an object")
    app = manifest.get("app")
    flash_files = manifest.get("flash_files")
    if not isinstance(app, dict) or app.get("offset") != "0x210000":
        raise FlashGuardError("manifest app metadata must identify ota_0 at 0x210000")
    if not isinstance(flash_files, dict) or "0x210000" not in flash_files:
        raise FlashGuardError("manifest must retain ota_0 metadata for provisioning")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_dir", type=Path)
    args = parser.parse_args()
    try:
        verify(args.build_dir)
    except FlashGuardError as error:
        parser.error(str(error))
    print(f"RETAINED RECOVERY FLASH GUARD PASS: {args.build_dir.resolve()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
