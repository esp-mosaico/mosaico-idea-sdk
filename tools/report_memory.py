#!/usr/bin/env python3
"""Report static memory separately from unmeasured runtime headroom (IDF Python)."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

from verify_sdkconfig import parse_defines

INTERNAL_TYPES = {"IRAM", "DRAM", "DIRAM"}


def summarize_layout(layout: list[dict]) -> dict[str, int]:
    result = {"internal_static_bytes": 0, "internal_code_bytes": 0,
              "internal_data_bytes": 0, "internal_bss_bytes": 0}
    for region in layout:
        if region["name"] not in INTERNAL_TYPES:
            continue
        result["internal_static_bytes"] += region["used"]
        for name, part in region["parts"].items():
            kind = "code" if name == ".text" else "bss" if name == ".bss" else "data"
            result[f"internal_{kind}_bytes"] += part["size"]
    return result


def overlapping_ranges(ranges: list[dict]) -> list[str]:
    ordered = sorted(ranges, key=lambda item: item["start"])
    failures = []
    for i, left in enumerate(ordered):
        for right in ordered[i + 1:]:
            if right["start"] >= left["end"]:
                break
            failures.append(f"{left['name']} overlaps {right['name']}")
    return failures


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def bss_heap_start_failures(defines: dict, symbols: dict) -> list[str]:
    """Check the pinned S31 startup's size-only external-section exclusion."""
    if defines.get('CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY') != '1':
        return []
    if defines.get('CONFIG_SPIRAM_XIP_FROM_PSRAM') != '1':
        return []  # The non-XIP linker window is checked against live heap ranges.
    page = int(defines.get('CONFIG_MMU_PAGE_SIZE', '65536'), 0)
    end = max(symbols.get('_rodata_reserved_end', 0),
              symbols.get('_instruction_reserved_end', 0))
    if not end or page <= 0 or page & (page - 1):
        return ['Cannot establish the XIP MMU alignment boundary']
    expected = (end + page - 1) & ~(page - 1)
    actual = symbols.get('_ext_ram_bss_start')
    if actual != expected:
        return [f'External BSS starts at {actual!r}, not the pinned startup heap '
                f'boundary {expected:#x}; size-only heap exclusion is unsafe']
    return []


def report(build: Path, sdkconfig: Path | None = None) -> dict:
    from elftools.elf.elffile import ELFFile

    description = json.loads((build / "project_description.json").read_text())
    sdkconfig_path = (
        sdkconfig or Path(description.get("config_file") or build / "sdkconfig")
    ).resolve()
    if not sdkconfig_path.is_file():
        raise FileNotFoundError(
            f"sdkconfig used for this build was not found: {sdkconfig_path}"
        )
    elf_path = build / description["app_elf"]
    map_path = elf_path.with_suffix(".map")
    header = build / "config/sdkconfig.h"
    if not header.exists():
        header = build / "sdkconfig.h"
    defines = parse_defines(header)
    if defines.get("CONFIG_IDF_TARGET_ESP32S31") != "1":
        raise ValueError("This layout audit currently supports ESP32-S31 only")
    env = {**os.environ, "TERM": "xterm-256color"}
    env.pop("FORCE_COLOR", None)
    size = json.loads(subprocess.check_output(
        [sys.executable, "-m", "esp_idf_size", "--no-color", "--format", "json2", str(map_path)], env=env))
    archives = json.loads(subprocess.check_output(
        [sys.executable, "-m", "esp_idf_size", "--no-color", "--archives", "--format", "json2", str(map_path)], env=env))
    owners = []
    for path, archive in archives.items():
        internal = code = external_bss = 0
        for name, memory in archive["memory_types"].items():
            if name in INTERNAL_TYPES:
                internal += memory["size"]
                code += sum(s["size"] for s in memory["sections"].values()
                            if s["abbrev_name"] == ".text")
            if name == "External RAM":
                external_bss += sum(s["size"] for key, s in memory["sections"].items()
                                    if key == ".ext_ram.bss")
        owners.append({"archive": path, "internal_bytes": internal,
                       "internal_code_bytes": code, "external_bss_bytes": external_bss})
    with elf_path.open("rb") as stream:
        elf = ELFFile(stream)
        sections = [{"name": s.name, "start": s["sh_addr"],
                     "end": s["sh_addr"] + s["sh_size"], "bytes": s["sh_size"]}
                    for s in elf.iter_sections() if s["sh_flags"] & 2 and s["sh_size"]
                    and "dummy" not in s.name
                    # TLS NOBITS is a per-thread zero template, not occupied
                    # load-image storage; it may alias rodata_noload legally.
                    and not (s["sh_flags"] & 0x400 and s["sh_type"] == "SHT_NOBITS")]
        names = {"_ext_ram_bss_start", "_ext_ram_bss_end", "_rodata_reserved_end",
                 "_instruction_reserved_start", "_instruction_reserved_end",
                 "_rodata_reserved_start", "_flash_rodata_dummy_start", "_heap_start", "_heap_end"}
        symbols = {s.name: s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols()
                   if s.name in names}
    failures = overlapping_ranges(sections)
    failures.extend(bss_heap_start_failures(defines, symbols))
    if defines.get("CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY") == "1":
        start, end = symbols.get("_ext_ram_bss_start"), symbols.get("_ext_ram_bss_end")
        if start is None or end is None or end <= start:
            failures.append("External BSS enabled but no non-empty linked external BSS")
        elif not 0x50000000 <= start < end <= 0x58000000:
            failures.append("External BSS is outside the S31 PSRAM address window")
    return {"schema_version": 1, "build": str(build),
            "elf_sha256": sha256(elf_path), "map_sha256": sha256(map_path),
            "sdkconfig_sha256": sha256(sdkconfig_path),
            "idf_path": description["idf_path"],
            "configuration": {k: v for k, v in defines.items() if k.startswith(
                ("CONFIG_SPIRAM_", "CONFIG_COMPILER_OPTIMIZATION_", "CONFIG_COMPILER_SAVE_",
                 "CONFIG_LWIP_IPV", "CONFIG_ESP_GSP_"))},
            "static": summarize_layout(size["layout"]), "layout": size["layout"],
            "archives": sorted(owners, key=lambda item: item["internal_bytes"], reverse=True),
            "sections": sections, "symbols": symbols, "layout_failures": failures,
            "runtime_validation": "PENDING_DEVICE",
            "physical_mapping_validation": "PENDING_DEVICE",
            "note": "ELF checks cannot prove MMU physical mapping, heap exclusion, cache safety or runtime headroom."}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument(
        "--sdkconfig",
        type=Path,
        help="path to the sdkconfig file actually used by CMake",
    )
    parser.add_argument("--baseline", type=Path)
    args = parser.parse_args()
    result = report(args.build_dir.resolve(), args.sdkconfig)
    if args.baseline:
        baseline = json.loads(args.baseline.read_text())
        result["static_delta_bytes"] = {k: v - baseline["static"][k]
                                        for k, v in result["static"].items()}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps({"report": str(args.output), "static": result["static"],
                      "layout_failures": result["layout_failures"]}))
    if result["layout_failures"]:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
