#!/usr/bin/env python3
"""Emit an isolated product API and check compiled GSP composition resources.

Only product IDs enter the public header. The pinned GSB1 section layout is
checked before reading its tile index; incompatible compiler output fails closed.
The blank-Home baseline has the same system scene, page count and compile flags,
so product tile growth is measured rather than guessed from source object count.
"""

from __future__ import annotations

import argparse
import json
import re
import struct
import sys
from pathlib import Path

import mosaico_scene_link as scene_link

sys.path.insert(0, str(scene_link.FONT_TOOLS))
import gspc_format  # noqa: E402

NATIVE_TILE_SPAN_CAPACITY = 256


def verify_native_span_capacity(component: Path) -> int:
    """The locked prebuilt's public C and CMake contracts must agree."""
    header = (component / "include/gsp/gsp_build_caps.h").read_text(encoding="utf-8")
    cmake = (component / "cmake/gsp_build_caps.cmake").read_text(encoding="utf-8")
    c_value = re.search(r"(?m)^#define ESP_GSP_BUILD_CAP_RENDER_TILE_SPAN_CAPACITY ([0-9]+)U?\s*$", header)
    cmake_value = re.search(r"(?m)^set\(ESP_GSP_BUILD_CAP_RENDER_TILE_SPAN_CAPACITY ([0-9]+)\)\s*$", cmake)
    if (c_value is None or cmake_value is None or
            int(c_value[1]) != NATIVE_TILE_SPAN_CAPACITY or
            int(cmake_value[1]) != NATIVE_TILE_SPAN_CAPACITY):
        raise ValueError("selected ESP-GSP native tile span capacity differs from the audited 256 contract")
    return NATIVE_TILE_SPAN_CAPACITY


def read(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def product_header(record: dict, api: dict) -> str:
    scenes = api.get("scenes", [])
    if len(scenes) != 1 or scenes[0].get("scene_id") != 0:
        raise ValueError("the product API requires exactly one compiled system scene (ID 0)")
    compiled = scenes[0]
    namespace = record.get("namespace")
    lines = ["/* Generated product-only GSP API; do not edit. */", "#pragma once", "",
             '#include "esp_gsp.h"', "#include <stdbool.h>", "#include <stddef.h>",
             "#include <stdint.h>", "",
             f"#define MOSAICO_GSP_COMPILED_HOME_PAGES {record['home_pages']}u", ""]
    callbacks = []
    if namespace:
        prefix = f"product_{namespace}_"
        c_prefix = f"mosaico_product_{namespace}"
        macro = f"MOSAICO_GSP_PRODUCT_{namespace.upper()}"
        for obj in record["objects"]:
            local = obj["name"].removeprefix(prefix).upper()
            lines.append(f"#define {macro}_OBJECT_{local} 0x{obj['key']:08X}u")
        lines.append("")
        compiled_binds = {bind["name"]: bind["bind_id"] for bind in compiled.get("binds", [])}
        seen = {}
        types = {"text": ("const char *value", "text", "value"),
                 "visible": ("bool value", "visible", "value"),
                 "color": ("uint32_t value", "color", "value"),
                 "value": ("int32_t value", "value", "value"),
                 "resource": ("const void *data, size_t size", "image", "data, size")}
        for bind in record["binds"]:
            name, target = bind["name"], bind["target"]
            if name in seen:
                if seen[name] != target:
                    raise ValueError(f"product bind {name} has inconsistent property types")
                continue
            seen[name] = target
            if name not in compiled_binds or target not in types:
                raise ValueError(f"product bind {name}: missing generated ID or unsupported type {target}")
            local = name.removeprefix(prefix)
            args, setter, values = types[target]
            lines += [f"#define {macro}_BIND_{local.upper()} {compiled_binds[name]}u",
                      f"static inline esp_gsp_err_t {c_prefix}_set_{local}(",
                      f"        esp_gsp_handle_t ui, {args})", "{",
                      f"    return esp_gsp_set_{setter}(ui, {macro}_BIND_{local.upper()}, {values});",
                      "}", ""]
        compiled_callbacks = {callback["name"]: callback["action_id"]
                              for callback in compiled.get("callbacks", [])}
        for name in record["callbacks"]:
            if name not in compiled_callbacks:
                raise ValueError(f"product callback {name} has no generated action ID")
            local, action = name.removeprefix(prefix), compiled_callbacks[name]
            callbacks.append(action)
            lines += [f"#define {macro}_ACTION_{local.upper()} {action}u",
                      f"static inline bool {c_prefix}_event_is_{local}(const esp_gsp_event_t *event)",
                      "{", "    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&",
                      f"           event->scene_id == 0u && event->action_id == {action}u;", "}", ""]
    lines += ["/* Exact membership prevents system callbacks reaching product code. */",
              "static inline bool mosaico_gsp_product_event(const esp_gsp_event_t *event)", "{",
              "    if (event == NULL || event->type != ESP_GSP_EVENT_CALL || event->scene_id != 0u)",
              "        return false;"]
    if callbacks:
        lines += ["    switch (event->action_id) {"]
        lines += [f"    case {action}u:" for action in sorted(set(callbacks))]
        lines += ["        return true;", "    default:", "        return false;", "    }"]
    else:
        lines.append("    return false;")
    lines += ["}", ""]
    targets = record.get("input", {}).get("product_targets", [])
    panel_callbacks = {name for target in targets if target.get("scope") == "panel"
                       for name in target.get("callbacks", [])}
    content_callbacks = {name for target in targets if target.get("scope") != "panel"
                         for name in target.get("callbacks", [])}
    if panel_callbacks & content_callbacks:
        raise ValueError("product panel and content controls require separate callbacks")
    callback_ids = {item["name"]: item["action_id"] for item in compiled.get("callbacks", [])}
    lines += ["static inline bool mosaico_gsp_product_panel_event(const esp_gsp_event_t *event)",
              "{", "    if (!mosaico_gsp_product_event(event)) return false;"]
    if panel_callbacks:
        lines.append("    switch (event->action_id) {")
        lines += [f"    case {callback_ids[name]}u:" for name in sorted(panel_callbacks)]
        lines += ["        return true;", "    default: return false;", "    }"]
    else:
        lines.append("    return false;")
    lines += ["}", ""]
    lines += ["/* Framework-only hit arbitration; visual nodes and their state stay intact. */",
              "static inline esp_gsp_err_t mosaico_gsp_product_set_input_enabled(",
              "        esp_gsp_handle_t ui, bool enabled)", "{"]
    if targets:
        lines += ["    static bool last_enabled = true;",
                  "    static const uint32_t keys[] = {" + ", ".join(f"0x{target['key']:08X}u" for target in targets) + "};",
                  "    static bool saved[] = {" + ", ".join("true" for target in targets) + "};",
                  "    if (enabled == last_enabled) return ESP_GSP_OK;",
                  "    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {",
                  "        esp_gsp_err_t err;",
                  "        if (!enabled) {",
                  "            err = esp_gsp_component_get_visible(ui, keys[i], &saved[i]);",
                  "            if (err != ESP_GSP_OK) return err;",
                  "        }",
                  "        err = esp_gsp_component_set_visible(ui, keys[i], enabled ? saved[i] : false);",
                  "        if (err != ESP_GSP_OK) return err;", "    }",
                  "    last_enabled = enabled;", "    return ESP_GSP_OK;"]
    else:
        lines += ["    (void)ui; (void)enabled; return ESP_GSP_OK;"]
    lines += ["}", ""]
    lines += ["#ifdef MOSAICO_GSP_FRAMEWORK_INPUT",
              '#include "mosaico_system_gsp.h"',
              "/* Hit nodes follow their visual ancestors and system covers. */",
              "static inline esp_gsp_err_t mosaico_gsp_product_sync_input(",
              "        esp_gsp_handle_t ui, bool enabled, bool panel_enabled, bool reset)", "{"]
    for target in targets:
        parent = target.get("visual_parent")
        if parent:
            helper = f"gsp_{compiled['stem']}_{parent}_get_effective_visible"
            enabled = "panel_enabled" if target.get("scope") == "panel" else "enabled"
            lines += ["    {", "        static int8_t last = -1;", "        bool visible = false;",
                      f"        esp_gsp_err_t err = {helper}(ui, &visible);",
                      "        if (err != ESP_GSP_OK) return err;",
                      f"        const bool live = {enabled} && visible;",
                      "        if (reset || last != (int8_t)live) {",
                      f"            err = esp_gsp_component_set_visible(ui, 0x{target['key']:08X}u, live);",
                      "            if (err != ESP_GSP_OK) return err;",
                      "            last = (int8_t)live;", "        }", "    }"]
    lines += ["    (void)ui; (void)enabled; (void)panel_enabled; (void)reset; return ESP_GSP_OK;", "}", "#endif", ""]
    return "\n".join(lines)


def tile_index(path: Path) -> dict:
    """Pinned GSB1 v2: section 8 is an 8-byte prefix plus (param offset, count).

    The refs are uint16 command indices in section 5. Validate every reference
    and the CRC, not merely a guessed byte offset in an opaque binary.
    """
    data = path.read_bytes()
    if len(data) < 32 or data[:4] != b"GSB1" or struct.unpack_from("<H", data, 4)[0] != 2:
        raise ValueError(f"{path}: unsupported GSB format for tile budget validation")
    if struct.unpack_from("<I", data, 8)[0] != len(data):
        raise ValueError(f"{path}: GSB size mismatch")
    gspc_format._check_crc(data, "GSB")
    nsections = struct.unpack_from("<I", data, 16)[0]
    if 32 + nsections * 16 > len(data):
        raise ValueError(f"{path}: GSB section table is out of bounds")
    sections = {}
    table_end = 32 + nsections * 16
    intervals = []
    for index in range(nsections):
        kind, _flags, offset, length, count = struct.unpack_from("<HHIII", data, 32 + index * 16)
        if kind in sections:
            raise ValueError(f"{path}: duplicate GSB section {kind}")
        if offset < table_end or offset + length > len(data):
            raise ValueError(f"{path}: GSB section {kind} is out of bounds")
        if length and any(offset < end and offset + length > start for start, end in intervals):
            raise ValueError(f"{path}: overlapping GSB sections")
        if length:
            intervals.append((offset, offset + length))
        sections[kind] = (offset, length, count)
    if not {1, 2, 5, 8} <= sections.keys():
        raise ValueError(f"{path}: GSB tile sections are missing")
    meta_offset, meta_length, _ = sections[1]
    if meta_length != 32:
        raise ValueError(f"{path}: unsupported GSB scene metadata layout")
    width, height = struct.unpack_from("<HH", data, meta_offset + 2)
    tile_width, tile_height, columns, rows = struct.unpack_from("<HHHH", data, meta_offset + 20)
    if not all((width, height, tile_width, tile_height, columns, rows)) or (
            columns != (width + tile_width - 1) // tile_width or
            rows != (height + tile_height - 1) // tile_height):
        raise ValueError(f"{path}: invalid scene tile geometry")
    offset, length, count = sections[8]
    if length != 8 + 8 * count or count != columns * rows:
        raise ValueError(f"{path}: unsupported GSB tile index layout")
    param_offset, param_bytes, _ = sections[5]
    command_count = sections[2][2]
    if struct.unpack_from("<I", data, meta_offset + 12)[0] != command_count:
        raise ValueError(f"{path}: scene command count disagrees with its command section")
    counts = []
    for index in range(count):
        start, refs = struct.unpack_from("<II", data, offset + 8 + index * 8)
        if start + refs * 2 > param_bytes:
            raise ValueError(f"{path}: tile {index} references out-of-bounds command indices")
        if refs and max(struct.unpack_from(f"<{refs}H", data, param_offset + start)) >= command_count:
            raise ValueError(f"{path}: tile {index} has an invalid command index")
        counts.append(refs)
    return {"command_ref_counts": counts, "bytes": length + sum(counts) * 2,
            "scene_width": width, "scene_height": height, "tile_width": tile_width,
            "tile_height": tile_height, "columns": columns, "rows": rows,
            "command_count": command_count,
            # Native render_scene_tiled stores one streaming span per index
            # cell touched by the render rectangle, not one entry per command.
            # The full grid bounds every possible render rectangle.
            "worst_region_spans": columns * rows}


def tile_counts(path: Path) -> tuple[list[int], int]:
    index = tile_index(path)
    return index["command_ref_counts"], index["bytes"]


def budget_report(record: dict, bundle_path: Path, gsb: Path, execution: Path,
                  baseline_gsb: Path | None) -> dict:
    bundle = gspc_format.Gspb.parse(bundle_path.read_bytes())
    packs = bundle.font_packs()
    if len(packs) > 32:
        raise ValueError(f"shared font pack budget exceeded: {len(packs)} > 32")
    fonts = read(execution).get("fonts", [])
    selected = {int(font["asset_id"], 16) for font in fonts
                if Path(font["source"]).name in record.get("fonts", [])}
    font_bytes = sum(len(pack.data) for pack in packs if pack.member_id in selected)
    index = tile_index(gsb)
    total, tile_bytes = index["command_ref_counts"], index["bytes"]
    report = {"format": 2, "shared_font_packs": len(packs), "shared_font_pack_capacity": 32,
              "shared_tile_span_capacity": NATIVE_TILE_SPAN_CAPACITY,
              "shared_tile_span_peak": index["worst_region_spans"],
              "shared_tile_span_capacity_pass": index["worst_region_spans"] <= NATIVE_TILE_SPAN_CAPACITY,
              "shared_tile_geometry": {k: index[k] for k in (
                  "scene_width", "scene_height", "tile_width", "tile_height", "columns", "rows")},
              "shared_command_refs_per_cell": total,
              "shared_command_refs_peak": max(total, default=0),
              "shared_command_refs_total": sum(total), "shared_tile_bytes": tile_bytes,
              "shared_scene_commands": index["command_count"],
              "native_span_accounting": "one streaming span per intersected index cell; full grid bounds every render rectangle",
              "product_font_bytes": font_bytes,
              "product_font_accounting": "actual complete shared packs used by product labels"}
    if record.get("namespace"):
        if baseline_gsb is None:
            raise ValueError("product tile validation needs a compiled blank-Home baseline")
        baseline_index = tile_index(baseline_gsb)
        baseline, baseline_bytes = baseline_index["command_ref_counts"], baseline_index["bytes"]
        if any(baseline_index[k] != index[k] for k in report["shared_tile_geometry"]):
            raise ValueError("product and blank-Home baseline have different tile grids")
        delta = [max(0, count - original) for count, original in zip(total, baseline)]
        product_bytes = max(0, tile_bytes - baseline_bytes)
        report.update(system_command_refs_per_cell=baseline, system_command_refs_peak=max(baseline, default=0),
                      product_added_command_refs_per_cell=delta, product_added_command_refs_peak=max(delta, default=0),
                      product_added_tile_bytes=product_bytes,
                      product_tile_accounting="net added compiled references versus identical blank Home",
                      product_budgets=record["budgets"],
                      source_fragment_counts=record.get("source_fragment_counts", {}))
        errors = []
        if font_bytes > record["budgets"]["font_bytes"]:
            errors.append(f"product font budget exceeded: {font_bytes} > {record['budgets']['font_bytes']}")
        if product_bytes > record["budgets"]["tile_bytes"]:
            errors.append(f"product tile byte budget exceeded: {product_bytes} > {record['budgets']['tile_bytes']}")
        report["product_budget_errors"] = errors
        report["product_budget_pass"] = not errors
    return report


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--record", type=Path, required=True)
    parser.add_argument("--api-json", type=Path)
    parser.add_argument("--header", type=Path)
    parser.add_argument("--bundle", type=Path)
    parser.add_argument("--gsb", type=Path)
    parser.add_argument("--execution-json", type=Path)
    parser.add_argument("--baseline-gsb", type=Path)
    parser.add_argument("--report", type=Path)
    parser.add_argument("--gsp-component-dir", type=Path)
    args = parser.parse_args(argv)
    try:
        record = read(args.record)
        if args.header:
            if not args.api_json:
                raise ValueError("--header requires --api-json")
            args.header.parent.mkdir(parents=True, exist_ok=True)
            args.header.write_text(product_header(record, read(args.api_json)), encoding="utf-8")
        if args.report:
            if not all((args.bundle, args.gsb, args.execution_json)):
                raise ValueError("--report requires --bundle, --gsb and --execution-json")
            if args.gsp_component_dir:
                verify_native_span_capacity(args.gsp_component_dir)
            report = budget_report(record, args.bundle, args.gsb, args.execution_json, args.baseline_gsb)
            args.report.write_text(json.dumps(report, indent=1) + "\n", encoding="utf-8")
            if report.get("product_budget_errors"):
                raise ValueError("; ".join(report["product_budget_errors"]))
            if not report["shared_tile_span_capacity_pass"]:
                raise ValueError(f"shared scene native tile span capacity exceeded: "
                                 f"{report['shared_tile_span_peak']} > 256; see {args.report}")
    except (OSError, ValueError, KeyError, struct.error, gspc_format.FormatError) as exc:
        print(f"mosaico_scene_product_api: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
