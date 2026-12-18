#!/usr/bin/env python3
"""Enforce a product manifest's link-time Flash and internal-RAM budgets."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path
from typing import Any


def _positive_int(value: Any, location: str) -> int:
    if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
        raise ValueError(f"{location} must be a positive integer")
    return value


def _load_budgets(manifest_path: Path) -> dict[str, int]:
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        values = manifest["resources"]["budgets"]
    except (OSError, UnicodeError, json.JSONDecodeError, KeyError, TypeError) as exc:
        raise ValueError(f"cannot read resource budgets: {exc}") from exc
    return {
        key: _positive_int(values.get(key), f"resources.budgets.{key}")
        for key in (
            "firmware_flash_bytes",
            "internal_ram_bytes",
            "psram_bytes",
            "asset_flash_bytes",
        )
    }


def _load_size_report(map_path: Path, size_json_path: Path | None) -> dict[str, Any]:
    if size_json_path is not None:
        try:
            report = json.loads(size_json_path.read_text(encoding="utf-8"))
        except (OSError, UnicodeError, json.JSONDecodeError) as exc:
            raise ValueError(f"cannot read ESP-IDF size JSON: {exc}") from exc
    else:
        if not map_path.is_file():
            raise ValueError(f"linker map does not exist: {map_path}")
        completed = subprocess.run(
            [sys.executable, "-m", "esp_idf_size", "--format", "json2", str(map_path)],
            check=False,
            capture_output=True,
            text=True,
        )
        if completed.returncode != 0:
            detail = completed.stderr.strip() or completed.stdout.strip()
            raise ValueError(f"esp_idf_size failed: {detail}")
        try:
            report = json.loads(completed.stdout)
        except json.JSONDecodeError as exc:
            raise ValueError(f"esp_idf_size returned invalid JSON: {exc}") from exc
    if not isinstance(report, dict):
        raise ValueError("ESP-IDF size report must be a JSON object")
    layout = report.get("layout")
    if isinstance(layout, list):
        normalized: dict[str, int] = {}
        for item in layout:
            if not isinstance(item, dict):
                raise ValueError("ESP-IDF size layout entries must be objects")
            name = item.get("name")
            used = item.get("used")
            if not isinstance(name, str):
                raise ValueError("ESP-IDF size layout entry has no name")
            if not isinstance(used, int) or isinstance(used, bool) or used < 0:
                raise ValueError(
                    f"ESP-IDF size layout '{name}' has invalid used bytes"
                )
            key = {
                "DIRAM": "used_diram",
                "DRAM": "used_dram",
                "IRAM": "used_iram",
            }.get(name)
            if key is not None:
                normalized[key] = normalized.get(key, 0) + used
        report = normalized
    return report


def _nonnegative_report_int(report: dict[str, Any], key: str) -> int:
    value = report.get(key, 0)
    if not isinstance(value, int) or isinstance(value, bool) or value < 0:
        raise ValueError(f"ESP-IDF size field '{key}' must be a non-negative integer")
    return value


def check_budget(
    manifest_path: Path,
    app_bin_path: Path,
    map_path: Path,
    asset_bin_path: Path | None = None,
    size_json_path: Path | None = None,
    asset_psram_working_bytes: int = 0,
    asset_internal_ram_working_bytes: int = 0,
) -> dict[str, int]:
    budgets = _load_budgets(manifest_path)
    for value, name in (
        (asset_psram_working_bytes, "asset PSRAM working bytes"),
        (asset_internal_ram_working_bytes, "asset internal-RAM working bytes"),
    ):
        if not isinstance(value, int) or isinstance(value, bool) or value < 0:
            raise ValueError(f"{name} must be a non-negative integer")
    if not app_bin_path.is_file():
        raise ValueError(f"application binary does not exist: {app_bin_path}")
    app_bytes = app_bin_path.stat().st_size
    report = _load_size_report(map_path, size_json_path)

    # ESP-IDF size reports may expose unified D/IRAM or separate DRAM/IRAM
    # fields. Include all non-overlapping fields. This is static link-time
    # occupancy; runtime heap peaks remain a hardware release gate.
    internal_bytes = sum(
        _nonnegative_report_int(report, key)
        for key in ("used_diram", "used_dram", "used_iram")
    )
    asset_bytes = 0
    if asset_bin_path is not None:
        if not asset_bin_path.is_file():
            raise ValueError(f"asset binary does not exist: {asset_bin_path}")
        asset_bytes = asset_bin_path.stat().st_size

    failures: list[str] = []
    if app_bytes > budgets["firmware_flash_bytes"]:
        failures.append(
            f"firmware Flash {app_bytes} > {budgets['firmware_flash_bytes']} bytes"
        )
    internal_with_assets = internal_bytes + asset_internal_ram_working_bytes
    if internal_bytes > budgets["internal_ram_bytes"]:
        failures.append(
            f"static internal RAM {internal_bytes} > {budgets['internal_ram_bytes']} bytes"
        )
    elif internal_with_assets > budgets["internal_ram_bytes"]:
        failures.append(
            "static internal RAM plus asset working set "
            f"{internal_with_assets} > {budgets['internal_ram_bytes']} bytes"
        )
    if asset_psram_working_bytes > budgets["psram_bytes"]:
        failures.append(
            f"asset PSRAM working set {asset_psram_working_bytes} > "
            f"{budgets['psram_bytes']} bytes"
        )
    if asset_bytes > budgets["asset_flash_bytes"]:
        failures.append(
            f"asset Flash {asset_bytes} > {budgets['asset_flash_bytes']} bytes"
        )
    if failures:
        raise ValueError("; ".join(failures))

    return {
        "firmware_flash_bytes": app_bytes,
        "internal_ram_bytes": internal_bytes,
        "asset_internal_ram_working_bytes": asset_internal_ram_working_bytes,
        "internal_ram_with_asset_working_bytes": internal_with_assets,
        "asset_psram_working_bytes": asset_psram_working_bytes,
        "asset_flash_bytes": asset_bytes,
        # A linker map cannot prove dynamic PSRAM usage. Keep the declared
        # value visible in the report so CI cannot mistake it for a measured
        # result.
        "psram_budget_bytes": budgets["psram_bytes"],
    }


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--app-bin", type=Path, required=True)
    parser.add_argument("--map", dest="map_path", type=Path, required=True)
    parser.add_argument("--asset-bin", type=Path)
    parser.add_argument("--asset-psram-working-bytes", type=int, default=0)
    parser.add_argument("--asset-internal-ram-working-bytes", type=int, default=0)
    parser.add_argument(
        "--size-json",
        type=Path,
        help="Use an existing ESP-IDF JSON report (primarily for deterministic tests)",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _parser().parse_args(argv)
    try:
        result = check_budget(
            args.manifest.resolve(),
            args.app_bin.resolve(),
            args.map_path.resolve(),
            args.asset_bin.resolve() if args.asset_bin else None,
            args.size_json.resolve() if args.size_json else None,
            args.asset_psram_working_bytes,
            args.asset_internal_ram_working_bytes,
        )
    except ValueError as exc:
        print(f"PRODUCT BUDGET FAIL: {exc}", file=sys.stderr)
        return 1
    print("PRODUCT BUDGET PASS: " + json.dumps(result, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
