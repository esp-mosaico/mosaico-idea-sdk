#!/usr/bin/env python3
"""Compile the shared scene and one/two/six-page template composition budgets."""
from __future__ import annotations
import argparse
import copy
import json
import os
import subprocess
import sys
from pathlib import Path

import check_gsp_tools
import mosaico_scene_link as linker
import mosaico_scene_product_api as budget

ROOT = Path(__file__).resolve().parents[1]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    gspc, problems = check_gsp_tools.locate(json.loads(check_gsp_tools.DEFAULT_LOCK.read_text()), "gspc")
    if problems:
        print("SKIP: " + "; ".join(problems), file=sys.stderr)
        return 77
    component = Path(os.environ.get("ESP_GSP_COMPONENT_DIR", ROOT / "managed_components/espressif__esp-gsp"))
    if not (component / "include/gsp/gsp_build_caps.h").is_file():
        print("SKIP: configured ESP-GSP component is unavailable", file=sys.stderr)
        return 77
    capacity = budget.verify_native_span_capacity(component)
    scene = ROOT / "components/mosaico_core/ui/system.scene.json"
    template = ROOT / "examples/product_template"
    rows = []
    for count in (0, 1, 2, 6):
        folder = args.out / ("shared" if count == 0 else f"template-{count}")
        folder.mkdir(exist_ok=True)
        manifest = None
        if count == 1:
            manifest = template / "product.json"
        elif count:
            product = folder / "product"
            (product / "ui").mkdir(parents=True, exist_ok=True)
            data = json.loads((template / "product.json").read_text())
            mode = copy.deepcopy(data["modes"][0])
            data["modes"] = [{**mode, "id": f"mode{i}"} for i in range(count)]
            data["ui"]["gsp"]["fragments"] = []
            for i in range(count):
                fragment = json.loads((template / "ui/home.json").read_text())
                fragment["fragment"] = f"home_{i}"
                for obj in fragment["objects"]:
                    for key in ("name", "parent_name", "bind"):
                        if key in obj:
                            obj[key] += f"_{i}"
                path = f"ui/home_{i}.json"
                (product / path).write_text(json.dumps(fragment, ensure_ascii=False) + "\n")
                data["ui"]["gsp"]["fragments"].append(path)
            manifest = product / "product.json"
            manifest.write_text(json.dumps(data, ensure_ascii=False) + "\n")
        linked = linker.link(scene, product_manifest=manifest)
        source = folder / "scene/system.json"
        linker.write(linked, source)
        gen = folder / "gen"
        command = [str(gspc), "compile", str(source), "--profile",
                   str(ROOT / "components/mosaico_core/ui/profile.yaml"), "--disable-jpeg",
                   "-o", str(folder / "compiled.gspb"), "--gen-dir", str(gen),
                   "--api-header", str(gen / "mosaico_system_gsp.h"), "--symbol", "mosaico_system",
                   "--deployable", "--no-static-bake"]
        result = subprocess.run(command, capture_output=True, text=True)
        (folder / "compile.log").write_text(result.stdout + result.stderr)
        if result.returncode:
            raise ValueError(f"compiler failed for {folder}; see compile.log")
        index = budget.tile_index(gen / "scene0/system.gsb")
        counts = index["command_ref_counts"]
        row = {"case": folder.name, "mode_count": count or 3,
               "command_refs_peak": max(counts), "scene_commands": index["command_count"],
               "native_span_capacity": capacity, "worst_region_spans": index["worst_region_spans"],
               "tile_width": index["tile_width"], "tile_height": index["tile_height"],
               "tiles": len(counts), "tile_bytes": index["bytes"],
               "passed": index["worst_region_spans"] <= capacity}
        rows.append(row)
        print(json.dumps(row), flush=True)
    report = {"format": 1, "passed": all(r["passed"] for r in rows), "cases": rows,
              "scope": "native span capacity and compiled-index integrity; declared product byte budgets run in standard bundle builds"}
    (args.out / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError) as exc:
        print(f"check_shared_scene_budget: {exc}", file=sys.stderr)
        raise SystemExit(1)
