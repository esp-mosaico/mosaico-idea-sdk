#!/usr/bin/env python3
"""Validate a Mosaico product manifest and every referenced local resource."""

from __future__ import annotations

import argparse
import json
import math
import re
import sys
from pathlib import Path, PurePosixPath
from typing import Any, Iterable


PRODUCT_ID_RE = re.compile(r"^[a-z][a-z0-9]*(?:-[a-z0-9]+)*$")
SEMVER_RE = re.compile(
    r"^(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)$"
)
C_IDENTIFIER_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
IDF_COMPONENT_RE = re.compile(r"^[A-Za-z0-9_][A-Za-z0-9_.+-]*$")
ADAPTER_SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".cxx"}
ADAPTER_HEADER_SUFFIXES = {".h", ".hh", ".hpp", ".hxx"}
MOSAICO_NATIVE_BASELINE_COMPATIBILITY = ">=0.9.0"
BASELINE_REVISION = 1
PRODUCT_SCAFFOLD_REVISION = 5
PRODUCT_ADAPTER_ABI = 3
PRODUCT_SCREEN_WIDTH = 480
PRODUCT_SCREEN_HEIGHT = 480
RESOURCE_KEYS = (
    "firmware_flash_bytes",
    "internal_ram_bytes",
    "psram_bytes",
    "asset_flash_bytes",
)
RESOURCE_MAXIMUMS = {
    "firmware_flash_bytes": 0xDF0000,
    "internal_ram_bytes": 341760,
    "psram_bytes": 0x1000000,
    "asset_flash_bytes": 0xDF0000,
}
MAX_PRODUCT_ASSETS = 256
ASSET_TYPES = {"image", "animation", "audio", "font", "data"}
ASSET_STORAGE = {"flash", "psram", "internal_ram"}
PRODUCT_CAPABILITIES = {"events", "tap", "gesture", "frame", "voice", "modal", "scene", "bounded_navigation"}
ASSET_SUFFIX_RE = re.compile(r"^\.[A-Za-z0-9]{1,16}$")
PRODUCT_CAPABILITY_BITS = {
    "events": 1 << 0,
    "tap": 1 << 1,
    "gesture": 1 << 2,
    "frame": 1 << 3,
    "voice": 1 << 4,
    "modal": 1 << 5,
    "scene": 1 << 6,
    "bounded_navigation": 1 << 7,
}
CONTRACT_HEADER_NAME = "mosaico_product_manifest.h"
CONTRACT_SOURCE_NAME = "mosaico_product_manifest.c"
ASSET_CONTRACT_HEADER_NAME = "mosaico_product_asset_contract.h"
ASSET_CONTRACT_SOURCE_NAME = "mosaico_product_asset_contract.c"
ASSET_SIMULATOR_HEADER_NAME = "mosaico_product_asset_simulator.h"
ASSET_SIMULATOR_SOURCE_NAME = "mosaico_product_asset_simulator.c"
PACKAGED_ASSET_SUFFIX = ".mosaico"
SIM_TEST_FLOW_SCHEMA_VERSION = 1
SIM_TEST_FIXTURE_SCHEMA_VERSION = 1
SIM_TEST_MAX_STEPS = 64
SIM_TEST_VERSIONED_JSON_RE = re.compile(
    r"[A-Za-z0-9][A-Za-z0-9_.-]*\.v[1-9][0-9]*\.json"
)
BASELINE_FONT_MANIFEST = (
    Path(__file__).resolve().parent.parent
    / "components"
    / "mosaico_fonts"
    / "font_manifest.json"
)


class DuplicateKeyError(ValueError):
    """Raised when JSON contains an ambiguous duplicate object key."""


def _unique_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise DuplicateKeyError(f"duplicate JSON key: {key}")
        result[key] = value
    return result


def _load_json(path: Path) -> Any:
    with path.open("r", encoding="utf-8") as stream:
        return json.load(stream, object_pairs_hook=_unique_object)


def _error(errors: list[str], location: str, message: str) -> None:
    errors.append(f"{location}: {message}")


def _check_object_keys(
    value: Any,
    location: str,
    required: Iterable[str],
    allowed: Iterable[str],
    errors: list[str],
) -> dict[str, Any] | None:
    if not isinstance(value, dict):
        _error(errors, location, "must be an object")
        return None
    required_set = set(required)
    allowed_set = set(allowed)
    for key in sorted(required_set - value.keys()):
        _error(errors, location, f"missing required key '{key}'")
    for key in sorted(value.keys() - allowed_set):
        _error(errors, location, f"unknown key '{key}'")
    return value


def _check_nonempty_string(
    value: Any, location: str, errors: list[str], max_length: int = 96
) -> bool:
    if not isinstance(value, str) or not value.strip():
        _error(errors, location, "must be a non-empty string")
        return False
    if len(value) > max_length:
        _error(errors, location, f"must not exceed {max_length} characters")
        return False
    if any(ord(character) < 32 or 127 <= ord(character) <= 159 for character in value):
        _error(errors, location, "must not contain control characters")
        return False
    return True


def _check_id(value: Any, location: str, errors: list[str]) -> bool:
    if not _check_nonempty_string(value, location, errors, 63):
        return False
    if not PRODUCT_ID_RE.fullmatch(value):
        _error(errors, location, "must be a lowercase kebab-case identifier")
        return False
    return True


def _check_localized(value: Any, location: str, errors: list[str]) -> None:
    obj = _check_object_keys(value, location, ("zh", "en"), ("zh", "en"), errors)
    if obj is None:
        return
    for language in ("zh", "en"):
        if language in obj:
            _check_nonempty_string(obj[language], f"{location}.{language}", errors)


def _safe_resource_path(
    root: Path, value: Any, location: str, errors: list[str]
) -> Path | None:
    if not _check_nonempty_string(value, location, errors, 240):
        return None
    assert isinstance(value, str)
    if any(ord(character) < 32 or ord(character) == 127 for character in value):
        _error(errors, location, "must not contain control characters")
        return None
    if "\\" in value:
        _error(errors, location, "must use forward slashes")
        return None
    relative = PurePosixPath(value)
    if relative.is_absolute() or ".." in relative.parts:
        _error(errors, location, "must stay inside the product directory")
        return None
    candidate = (root / Path(*relative.parts)).resolve()
    try:
        candidate.relative_to(root.resolve())
    except ValueError:
        _error(errors, location, "resolves outside the product directory")
        return None
    if not candidate.is_file():
        _error(errors, location, f"file does not exist: {value}")
        return None
    return candidate


def _safe_directory_path(
    root: Path, value: Any, location: str, errors: list[str]
) -> Path | None:
    if not _check_nonempty_string(value, location, errors, 240):
        return None
    assert isinstance(value, str)
    if any(ord(character) < 32 or ord(character) == 127 for character in value):
        _error(errors, location, "must not contain control characters")
        return None
    if "\\" in value:
        _error(errors, location, "must use forward slashes")
        return None
    relative = PurePosixPath(value)
    if relative.is_absolute() or ".." in relative.parts:
        _error(errors, location, "must stay inside the product directory")
        return None
    candidate = (root / Path(*relative.parts)).resolve()
    try:
        candidate.relative_to(root.resolve())
    except ValueError:
        _error(errors, location, "resolves outside the product directory")
        return None
    if not candidate.is_dir():
        _error(errors, location, f"directory does not exist: {value}")
        return None
    return candidate


def _validate_file_suffix(
    path: Path | None,
    allowed: set[str],
    location: str,
    kind: str,
    errors: list[str],
) -> None:
    if path is not None and path.suffix not in allowed:
        _error(errors, location, f"must reference a {kind} file ({', '.join(sorted(allowed))})")


def _return_type_pattern(return_type: str) -> str:
    """Match the canonical type name or its deprecated 2.x spelling.

    This check is textual, but the type itself is aliased: a framework-2.x
    product writes ``const mosaico_content_adapter_t *`` and still compiles,
    because the forwarder header defines that name onto the canonical one.
    Matching only the canonical spelling would reject a product that builds
    perfectly well. The deprecated alternative is removed in 3.0.0 together with
    the aliases themselves.
    """

    names = [return_type]
    if return_type.startswith("mosaico_"):
        names.append("mosaico_" + return_type[len("mosaico_"):])
    return "(?:" + "|".join(re.escape(name) for name in names) + ")"


def _source_defines_getter(
    source_path: Path | None,
    getter: Any,
    return_type: str,
    location: str,
    errors: list[str],
) -> None:
    if source_path is None or not isinstance(getter, str) or not C_IDENTIFIER_RE.fullmatch(getter):
        return
    try:
        source = source_path.read_text(encoding="utf-8")
    except (OSError, UnicodeError) as exc:
        _error(errors, "$.adapter.source", f"cannot read adapter source as UTF-8: {exc}")
        return
    definition = re.compile(
        rf"\bconst\s+{_return_type_pattern(return_type)}\s*\*\s*{re.escape(getter)}"
        rf"\s*\(\s*void\s*\)\s*\{{",
        re.MULTILINE,
    )
    if not definition.search(source):
        _error(
            errors,
            location,
            f"'{getter}' is not defined in $.adapter.source with the required return type",
        )


def _sources_define_getter(
    source_paths: Iterable[Path],
    getter: Any,
    return_type: str,
    location: str,
    errors: list[str],
) -> None:
    if not isinstance(getter, str) or not C_IDENTIFIER_RE.fullmatch(getter):
        return
    definition = re.compile(
        rf"\bconst\s+{_return_type_pattern(return_type)}\s*\*\s*{re.escape(getter)}"
        rf"\s*\(\s*void\s*\)\s*\{{",
        re.MULTILINE,
    )
    for source_path in source_paths:
        try:
            source = source_path.read_text(encoding="utf-8")
        except (OSError, UnicodeError) as exc:
            _error(errors, location, f"cannot inspect {source_path.name}: {exc}")
            continue
        if definition.search(source):
            return
    _error(
        errors,
        location,
        f"'{getter}' is not defined in $.adapter.source or $.build.common_sources "
        "with the required return type",
    )


def _validate_build_source_list(
    root: Path,
    value: Any,
    location: str,
    adapter_source: Path | None,
    errors: list[str],
) -> list[Path]:
    if not isinstance(value, list):
        _error(errors, location, "must be an array")
        return []
    seen: set[Path] = set()
    sources: list[Path] = []
    for index, item in enumerate(value):
        item_location = f"{location}[{index}]"
        source = _safe_resource_path(root, item, item_location, errors)
        _validate_file_suffix(
            source, ADAPTER_SOURCE_SUFFIXES, item_location, "C/C++ source", errors
        )
        if source is None:
            continue
        if source == adapter_source:
            _error(errors, item_location, "adapter.source is added automatically")
        if source in seen:
            _error(errors, item_location, "must be unique within its list")
        elif source.suffix in ADAPTER_SOURCE_SUFFIXES and source != adapter_source:
            sources.append(source)
        seen.add(source)
    return sources


def _validate_include_dirs(
    root: Path, value: Any, location: str, errors: list[str]
) -> None:
    if not isinstance(value, list):
        _error(errors, location, "must be an array")
        return
    seen: set[Path] = set()
    for index, item in enumerate(value):
        item_location = f"{location}[{index}]"
        directory = _safe_directory_path(root, item, item_location, errors)
        if directory is None:
            continue
        if directory in seen:
            _error(errors, item_location, "must be unique within its list")
        seen.add(directory)


def _validate_private_requires(value: Any, location: str, errors: list[str]) -> None:
    if not isinstance(value, list):
        _error(errors, location, "must be an array")
        return
    seen: set[str] = set()
    for index, item in enumerate(value):
        item_location = f"{location}[{index}]"
        if not isinstance(item, str) or not IDF_COMPONENT_RE.fullmatch(item):
            _error(errors, item_location, "must be a safe ESP-IDF component identifier")
            continue
        if item in seen:
            _error(errors, item_location, "must be unique within its list")
        seen.add(item)


def _cmake_quote(value: str) -> str:
    return (
        value.replace("\\", "\\\\")
        .replace('"', '\\"')
        .replace("$", "\\$")
        .replace(";", "\\;")
    )


def _cmake_list(name: str, values: Iterable[str]) -> str:
    values = list(values)
    if not values:
        # `set(NAME)` removes a CMake variable. Emit one explicit empty value
        # so the isolated ESP-IDF dependency scan can distinguish a validated
        # empty list from missing manifest output.
        return f'set({name} "")\n'
    content = f"set({name}\n"
    for value in values:
        content += f'    "{_cmake_quote(value)}"\n'
    return content + ")\n"


def _c_quote(value: str) -> str:
    """Return one deterministic UTF-8 C string literal."""

    result = '"'
    for character in value:
        codepoint = ord(character)
        if character == "\\":
            result += "\\\\"
        elif character == '"':
            result += '\\"'
        elif character == "\n":
            result += "\\n"
        elif character == "\r":
            result += "\\r"
        elif character == "\t":
            result += "\\t"
        elif codepoint < 32 or codepoint == 127:
            result += f"\\u{codepoint:04x}"
        else:
            result += character
    return result + '"'


def _asset_enum_name(asset_id: str) -> str:
    """Return the public C enum name for one validated logical asset ID."""

    return "MOSAICO_PRODUCT_ASSET_" + re.sub(r"[^A-Za-z0-9]", "_", asset_id).upper()


def emit_product_asset_contract(
    manifest_path: Path | str,
    header_path: Path | str,
    source_path: Path | str,
    simulator_header_path: Path | str,
    simulator_source_path: Path | str,
) -> None:
    """Generate target-neutral asset metadata and the host path provider."""

    path = Path(manifest_path).resolve()
    errors = validate_manifest(path)
    if errors:
        raise ValueError(
            "cannot emit asset contract for an invalid manifest:\n" + "\n".join(errors)
        )
    manifest = _load_json(path)
    root = path.parent
    assets = manifest["content"]["assets"]
    source_paths = [
        (root / Path(*PurePosixPath(asset["path"]).parts)).resolve()
        for asset in assets
    ]
    source_sizes = [source.stat().st_size for source in source_paths]
    psram_working_bytes = sum(
        asset.get("working_bytes", 0)
        for asset in assets
        if asset["storage"] == "psram"
    )
    internal_working_bytes = sum(
        asset.get("working_bytes", 0)
        for asset in assets
        if asset["storage"] == "internal_ram"
    )

    header = Path(header_path).resolve()
    source = Path(source_path).resolve()
    simulator_header = Path(simulator_header_path).resolve()
    simulator_source = Path(simulator_source_path).resolve()
    for destination in (header, source, simulator_header, simulator_source):
        destination.parent.mkdir(parents=True, exist_ok=True)

    enum_lines = [
        f"    {_asset_enum_name(asset['id'])} = {index},"
        for index, asset in enumerate(assets)
    ]
    enum_lines.append(
        "    MOSAICO_PRODUCT_ASSET_ID_COUNT = MOSAICO_PRODUCT_PACKAGED_ASSET_COUNT,"
    )
    header.write_text(
        """/* Generated from validated product.json; do not edit. */
#ifndef MOSAICO_PRODUCT_ASSET_CONTRACT_H
#define MOSAICO_PRODUCT_ASSET_CONTRACT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_PRODUCT_PACKAGED_ASSET_COUNT %du
#define MOSAICO_PRODUCT_ASSET_SOURCE_TOTAL_BYTES %du
#define MOSAICO_PRODUCT_ASSET_PSRAM_WORKING_BYTES %du
#define MOSAICO_PRODUCT_ASSET_INTERNAL_RAM_WORKING_BYTES %du

typedef enum {
%s
} mosaico_product_asset_id_t;

typedef enum {
    MOSAICO_PRODUCT_ASSET_TYPE_IMAGE = 0,
    MOSAICO_PRODUCT_ASSET_TYPE_ANIMATION,
    MOSAICO_PRODUCT_ASSET_TYPE_AUDIO,
    MOSAICO_PRODUCT_ASSET_TYPE_FONT,
    MOSAICO_PRODUCT_ASSET_TYPE_DATA,
} mosaico_product_asset_type_t;

typedef enum {
    /* This value describes the intended working location after a target
     * provider loads or decodes the immutable source. */
    MOSAICO_PRODUCT_ASSET_STORAGE_FLASH = 0,
    MOSAICO_PRODUCT_ASSET_STORAGE_PSRAM,
    MOSAICO_PRODUCT_ASSET_STORAGE_INTERNAL_RAM,
} mosaico_product_asset_storage_t;

typedef struct {
    mosaico_product_asset_id_t id;
    union {
        uint16_t manifest_index;
        /* Compatibility name used by the firmware mmap provider. */
        uint16_t mmap_index;
    };
    mosaico_product_asset_type_t type;
    mosaico_product_asset_storage_t storage;
    uint32_t source_size_bytes;
    uint32_t working_size_bytes;
    const char *manifest_id;
} mosaico_product_asset_metadata_t;

/* The table has one private zero entry when the public count is zero. Always
 * use mosaico_product_asset_metadata_get() instead of indexing it directly. */
extern const mosaico_product_asset_metadata_t mosaico_product_asset_metadata[];

static inline const mosaico_product_asset_metadata_t *
mosaico_product_asset_metadata_get(mosaico_product_asset_id_t id)
{
#if MOSAICO_PRODUCT_PACKAGED_ASSET_COUNT == 0
    (void)id;
    return NULL;
#else
    if ((int)id < 0 || (size_t)id >= MOSAICO_PRODUCT_PACKAGED_ASSET_COUNT) {
        return NULL;
    }
    return &mosaico_product_asset_metadata[(size_t)id];
#endif
}

#ifdef __cplusplus
}
#endif
#endif /* MOSAICO_PRODUCT_ASSET_CONTRACT_H */
"""
        % (
            len(assets),
            sum(source_sizes),
            psram_working_bytes,
            internal_working_bytes,
            "\n".join(enum_lines),
        ),
        encoding="utf-8",
    )

    metadata_lines: list[str] = []
    for index, (asset, source_size) in enumerate(zip(assets, source_sizes)):
        metadata_lines += [
            "    {",
            f"        .id = {_asset_enum_name(asset['id'])},",
            f"        .manifest_index = {index}u,",
            f"        .type = MOSAICO_PRODUCT_ASSET_TYPE_{asset['type'].upper()},",
            f"        .storage = MOSAICO_PRODUCT_ASSET_STORAGE_{asset['storage'].upper()},",
            f"        .source_size_bytes = {source_size}u,",
            f"        .working_size_bytes = {asset.get('working_bytes', 0)}u,",
            f"        .manifest_id = {_c_quote(asset['id'])},",
            "    },",
        ]
    if not metadata_lines:
        metadata_lines.append("    { 0 },")
    source.write_text(
        "\n".join(
            [
                "/* Generated from validated product.json; do not edit. */",
                f'#include "{header.name}"',
                "",
                "const mosaico_product_asset_metadata_t mosaico_product_asset_metadata[] = {",
                *metadata_lines,
                "};",
                "",
            ]
        ),
        encoding="utf-8",
    )

    simulator_header.write_text(
        """/* Generated from validated product.json; do not edit. */
#ifndef MOSAICO_PRODUCT_ASSET_SIMULATOR_H
#define MOSAICO_PRODUCT_ASSET_SIMULATOR_H

#include "mosaico_product_asset_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Return the validated product source file for a logical asset ID. The path
 * is for simulator/test use only and is never linked into device firmware. */
const char *mosaico_product_asset_simulator_source_path(
    mosaico_product_asset_id_t id);

/* Deprecated 2.x spelling. Removed in 3.0.0. */
#define mosaico_product_asset_simulator_source_path \
        mosaico_product_asset_simulator_source_path

#ifdef __cplusplus
}
#endif
#endif /* MOSAICO_PRODUCT_ASSET_SIMULATOR_H */
""",
        encoding="utf-8",
    )
    path_lines = [f"    {_c_quote(str(source))}," for source in source_paths]
    if not path_lines:
        path_lines.append("    NULL,")
    simulator_source.write_text(
        "\n".join(
            [
                "/* Generated from validated product.json; do not edit. */",
                f'#include "{simulator_header.name}"',
                "",
                "static const char *const s_source_paths[] = {",
                *path_lines,
                "};",
                "",
                "const char *mosaico_product_asset_simulator_source_path(",
                "    mosaico_product_asset_id_t id)",
                "{",
                "    const mosaico_product_asset_metadata_t *metadata =",
                "        mosaico_product_asset_metadata_get(id);",
                "    if (metadata == NULL) {",
                "        return NULL;",
                "    }",
                "    return s_source_paths[metadata->manifest_index];",
                "}",
                "",
            ]
        ),
        encoding="utf-8",
    )


def emit_product_contract(
    manifest_path: Path | str,
    header_path: Path | str,
    source_path: Path | str,
) -> None:
    """Generate immutable C data from one fully validated manifest."""

    path = Path(manifest_path).resolve()
    errors = validate_manifest(path)
    if errors:
        raise ValueError("cannot emit contract for an invalid manifest:\n" + "\n".join(errors))
    manifest = _load_json(path)
    root = path.parent
    copy_path = (root / Path(*PurePosixPath(manifest["content"]["copy"]).parts)).resolve()
    layout_path = (root / Path(*PurePosixPath(manifest["content"]["layout"]).parts)).resolve()
    copy = _load_json(copy_path)
    layout = _load_json(layout_path)
    product = manifest["product"]
    modes = manifest["modes"]
    styles = [
        (mode_index, style_index, style)
        for mode_index, mode in enumerate(modes)
        for style_index, style in enumerate(mode["styles"])
    ]
    regions = layout["regions"]
    capabilities = 0
    for capability in manifest["adapter"]["capabilities"]:
        capabilities |= PRODUCT_CAPABILITY_BITS[capability]

    header = Path(header_path).resolve()
    source = Path(source_path).resolve()
    header.parent.mkdir(parents=True, exist_ok=True)
    source.parent.mkdir(parents=True, exist_ok=True)
    header.write_text(
        """/* Generated from validated product.json; do not edit. */
#ifndef MOSAICO_PRODUCT_MANIFEST_H
#define MOSAICO_PRODUCT_MANIFEST_H

#include "mosaico_product_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_PRODUCT_MANIFEST_MODE_COUNT %du
#define MOSAICO_PRODUCT_MANIFEST_STYLE_COUNT %du
#define MOSAICO_PRODUCT_MANIFEST_COPY_COUNT %du
#define MOSAICO_PRODUCT_MANIFEST_REGION_COUNT %du
#define MOSAICO_PRODUCT_MANIFEST_CAPABILITIES UINT32_C(0x%08x)

extern const mosaico_product_contract_t mosaico_product_manifest_contract;

#ifdef __cplusplus
}
#endif
#endif /* MOSAICO_PRODUCT_MANIFEST_H */
"""
        % (len(modes), len(styles), len(copy), len(regions), capabilities),
        encoding="utf-8",
    )

    lines = [
        "/* Generated from validated product.json; do not edit. */",
        f'#include "{header.name}"',
        "",
        "static const mosaico_product_contract_mode_t s_modes[] = {",
    ]
    for mode in modes:
        lines.append(
            "    { %s, %s, %s, %du, { 0, 0, 0 } },"
            % (
                _c_quote(mode["id"]),
                _c_quote(mode["label"]["zh"]),
                _c_quote(mode["label"]["en"]),
                len(mode["styles"]),
            )
        )
    lines += ["};", ""]
    lines.append("static const mosaico_product_contract_style_t s_styles[] = {")
    for mode_index, style_index, style in styles:
        lines.append(
            "    { %s, %s, %s, %du, %du, { 0, 0 } },"
            % (
                _c_quote(style["id"]),
                _c_quote(style["label"]["zh"]),
                _c_quote(style["label"]["en"]),
                mode_index,
                style_index,
            )
        )
    lines += ["};", ""]
    sorted_copy = sorted(copy.items())
    if sorted_copy:
        lines.append("static const mosaico_product_contract_copy_t s_copy[] = {")
        for copy_id, localized in sorted_copy:
            lines.append(
                "    { %s, %s, %s },"
                % (
                    _c_quote(copy_id),
                    _c_quote(localized["zh"]),
                    _c_quote(localized["en"]),
                )
            )
        lines += ["};", ""]
    if regions:
        lines.append("static const mosaico_product_contract_region_t s_regions[] = {")
        for region in regions:
            lines.append(
                "    { %s, %d, %d, %du, %du },"
                % (
                    _c_quote(region["id"]),
                    region["x"],
                    region["y"],
                    region["width"],
                    region["height"],
                )
            )
        lines += ["};", ""]
    lines += [
        "const mosaico_product_contract_t mosaico_product_manifest_contract = {",
        "    .abi_version = MOSAICO_PRODUCT_CONTRACT_ABI_VERSION,",
        "    .struct_size = sizeof(mosaico_product_contract_t),",
        f"    .product_id = {_c_quote(product['id'])},",
        f"    .product_version = {_c_quote(product['version'])},",
        f"    .product_name_zh = {_c_quote(product['name']['zh'])},",
        f"    .product_name_en = {_c_quote(product['name']['en'])},",
        "    .capabilities = MOSAICO_PRODUCT_MANIFEST_CAPABILITIES,",
        f"    .screen_width = {layout['screen']['width']}u,",
        f"    .screen_height = {layout['screen']['height']}u,",
        "    .mode_count = MOSAICO_PRODUCT_MANIFEST_MODE_COUNT,",
        "    .copy_count = MOSAICO_PRODUCT_MANIFEST_COPY_COUNT,",
        "    .region_count = MOSAICO_PRODUCT_MANIFEST_REGION_COUNT,",
        "    .style_count = MOSAICO_PRODUCT_MANIFEST_STYLE_COUNT,",
        "    .modes = s_modes,",
        "    .styles = s_styles,",
        "    .copy = " + ("s_copy," if sorted_copy else "NULL,"),
        "    .regions = " + ("s_regions," if regions else "NULL,"),
        "};",
        "",
    ]
    source.write_text("\n".join(lines), encoding="utf-8")


def emit_cmake(manifest_path: Path | str, output_path: Path | str) -> None:
    """Write validated product build selections as a CMake include file."""

    path = Path(manifest_path).resolve()
    errors = validate_manifest(path)
    if errors:
        raise ValueError("cannot emit CMake for an invalid manifest:\n" + "\n".join(errors))
    manifest = _load_json(path)
    adapter = manifest["adapter"]
    root = path.parent
    source = (root / Path(*PurePosixPath(adapter["source"]).parts)).resolve()
    header = (root / Path(*PurePosixPath(adapter["header"]).parts)).resolve()
    copy_file = (
        root / Path(*PurePosixPath(manifest["content"]["copy"]).parts)
    ).resolve()
    layout_file = (
        root / Path(*PurePosixPath(manifest["content"]["layout"]).parts)
    ).resolve()
    asset_files = [
        (root / Path(*PurePosixPath(asset["path"]).parts)).resolve()
        for asset in manifest["content"]["assets"]
    ]
    packaged_asset_files = [
        f"{index:04d}{PACKAGED_ASSET_SUFFIX}"
        for index in range(len(asset_files))
    ]
    asset_sizes = [asset.stat().st_size for asset in asset_files]
    asset_working_sizes = [
        asset.get("working_bytes", 0) for asset in manifest["content"]["assets"]
    ]
    asset_total_bytes = sum(asset_sizes)
    resources = manifest["resources"]
    build = manifest.get("build", {})
    simulator_test = manifest.get("tests", {}).get("simulator", {})
    simulator_flow = (
        _load_json(
            root / Path(*PurePosixPath(simulator_test["flow"]).parts)
        )
        if simulator_test
        else {}
    )
    firmware_sources = [
        str((root / Path(*PurePosixPath(item).parts)).resolve())
        for item in build.get("firmware_sources", [])
    ]
    simulator_sources = [
        str((root / Path(*PurePosixPath(item).parts)).resolve())
        for item in build.get("simulator_sources", [])
    ]
    common_sources = [
        str((root / Path(*PurePosixPath(item).parts)).resolve())
        for item in build.get("common_sources", [])
    ]
    include_dirs = [
        str((root / Path(*PurePosixPath(item).parts)).resolve())
        for item in build.get("include_dirs", [])
    ]
    destination = Path(output_path).resolve()
    contract_header = destination.parent / CONTRACT_HEADER_NAME
    contract_source = destination.parent / CONTRACT_SOURCE_NAME
    asset_contract_header = destination.parent / ASSET_CONTRACT_HEADER_NAME
    asset_contract_source = destination.parent / ASSET_CONTRACT_SOURCE_NAME
    asset_simulator_header = destination.parent / ASSET_SIMULATOR_HEADER_NAME
    asset_simulator_source = destination.parent / ASSET_SIMULATOR_SOURCE_NAME
    emit_product_contract(path, contract_header, contract_source)
    emit_product_asset_contract(
        path,
        asset_contract_header,
        asset_contract_source,
        asset_simulator_header,
        asset_simulator_source,
    )
    values = {
        "MOSAICO_PRODUCT_ROOT": str(root),
        "MOSAICO_PRODUCT_MANIFEST": str(path),
        "MOSAICO_PRODUCT_MODE_COUNT": str(len(manifest["modes"])),
        "MOSAICO_PRODUCT_SCAFFOLD_REVISION": str(
            manifest["baseline"]["scaffold_revision"]
        ),
        "MOSAICO_PRODUCT_ADAPTER_SOURCE": str(source),
        "MOSAICO_PRODUCT_ADAPTER_HEADER": str(header),
        "MOSAICO_PRODUCT_ADAPTER_INCLUDE_DIR": str(header.parent),
        "MOSAICO_PRODUCT_ADAPTER_GETTER": adapter["getter"],
        "MOSAICO_PRODUCT_DESCRIPTOR_GETTER": adapter["descriptor_getter"],
        "MOSAICO_PRODUCT_BOARD_CONFIG_GETTER": adapter.get(
            "board_config_getter", ""
        ),
        "MOSAICO_PRODUCT_COPY_FILE": str(copy_file),
        "MOSAICO_PRODUCT_LAYOUT_FILE": str(layout_file),
        "MOSAICO_PRODUCT_CONTRACT_HEADER": str(contract_header),
        "MOSAICO_PRODUCT_CONTRACT_SOURCE": str(contract_source),
        "MOSAICO_PRODUCT_CONTRACT_INCLUDE_DIR": str(contract_header.parent),
        "MOSAICO_PRODUCT_ASSET_CONTRACT_HEADER": str(asset_contract_header),
        "MOSAICO_PRODUCT_ASSET_CONTRACT_SOURCE": str(asset_contract_source),
        "MOSAICO_PRODUCT_ASSET_CONTRACT_INCLUDE_DIR": str(asset_contract_header.parent),
        "MOSAICO_PRODUCT_ASSET_SIMULATOR_HEADER": str(asset_simulator_header),
        "MOSAICO_PRODUCT_ASSET_SIMULATOR_SOURCE": str(asset_simulator_source),
        "MOSAICO_PRODUCT_ASSET_COUNT": str(len(asset_files)),
        "MOSAICO_PRODUCT_ASSET_TOTAL_BYTES": str(asset_total_bytes),
        "MOSAICO_PRODUCT_FIRMWARE_FLASH_BUDGET_BYTES": str(
            resources["budgets"]["firmware_flash_bytes"]
        ),
        "MOSAICO_PRODUCT_ASSET_FLASH_BUDGET_BYTES": str(
            resources["budgets"]["asset_flash_bytes"]
        ),
        "MOSAICO_PRODUCT_ASSET_FLASH_ESTIMATE_BYTES": str(
            resources["estimates"]["asset_flash_bytes"]
        ),
        "MOSAICO_PRODUCT_SIM_TEST_RUNNER": str(
            (root / Path(*PurePosixPath(simulator_test["runner"]).parts)).resolve()
        ) if simulator_test else "",
        "MOSAICO_PRODUCT_SIM_TEST_FLOW": str(
            (root / Path(*PurePosixPath(simulator_test["flow"]).parts)).resolve()
        ) if simulator_test else "",
        "MOSAICO_PRODUCT_SIM_TEST_OVERALL_TIMEOUT_SECONDS": str(
            simulator_flow.get("overall_timeout_seconds", "")
        ),
        "MOSAICO_PRODUCT_SIM_TEST_CTEST_TIMEOUT_SECONDS": str(
            math.ceil(float(simulator_flow["overall_timeout_seconds"])) + 5
        ) if simulator_test else "",
    }
    destination.parent.mkdir(parents=True, exist_ok=True)
    content = "# Generated from product.json; do not edit.\n"
    for key, value in values.items():
        content += f'set({key} "{_cmake_quote(value)}")\n'
    content += _cmake_list("MOSAICO_PRODUCT_FIRMWARE_SOURCES", firmware_sources)
    content += _cmake_list("MOSAICO_PRODUCT_SIMULATOR_SOURCES", simulator_sources)
    content += _cmake_list("MOSAICO_PRODUCT_COMMON_SOURCES", common_sources)
    content += _cmake_list("MOSAICO_PRODUCT_INCLUDE_DIRS", include_dirs)
    content += _cmake_list(
        "MOSAICO_PRODUCT_PRIVATE_REQUIRES", build.get("private_requires", [])
    )
    content += _cmake_list(
        "MOSAICO_PRODUCT_ASSET_FILES", (str(asset_file) for asset_file in asset_files)
    )
    content += _cmake_list(
        "MOSAICO_PRODUCT_ASSET_PACKAGED_FILES", packaged_asset_files
    )
    content += _cmake_list(
        "MOSAICO_PRODUCT_ASSET_IDS",
        (asset["id"] for asset in manifest["content"]["assets"]),
    )
    content += _cmake_list(
        "MOSAICO_PRODUCT_ASSET_TYPES",
        (asset["type"] for asset in manifest["content"]["assets"]),
    )
    content += _cmake_list(
        "MOSAICO_PRODUCT_ASSET_STORAGE",
        (asset["storage"] for asset in manifest["content"]["assets"]),
    )
    content += _cmake_list(
        "MOSAICO_PRODUCT_ASSET_SOURCE_SIZES",
        (str(size) for size in asset_sizes),
    )
    content += _cmake_list(
        "MOSAICO_PRODUCT_ASSET_WORKING_SIZES",
        (str(size) for size in asset_working_sizes),
    )
    destination.write_text(content, encoding="utf-8")


def _validate_copy(path: Path, location: str, errors: list[str]) -> None:
    try:
        content = _load_json(path)
    except (OSError, UnicodeError, json.JSONDecodeError, DuplicateKeyError) as exc:
        _error(errors, location, f"invalid copy JSON: {exc}")
        return
    if not isinstance(content, dict) or not content:
        _error(errors, location, "copy JSON must be a non-empty object")
        return
    if len(content) > 1024:
        _error(errors, location, "copy JSON must contain at most 1024 entries")
    for key, value in content.items():
        if not isinstance(key, str) or not key.strip() or len(key) > 96:
            _error(errors, location, "copy keys must be non-empty strings up to 96 characters")
            continue
        if any(ord(character) < 32 or ord(character) == 127 for character in key):
            _error(errors, f"{location}.{key}", "copy key must not contain control characters")
            continue
        _check_localized(value, f"{location}.{key}", errors)


def _positive_integer(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool) and value > 0


def _validate_layout(
    path: Path,
    location: str,
    errors: list[str],
    require_480_profile: bool = False,
) -> None:
    try:
        content = _load_json(path)
    except (OSError, UnicodeError, json.JSONDecodeError, DuplicateKeyError) as exc:
        _error(errors, location, f"invalid layout JSON: {exc}")
        return
    obj = _check_object_keys(
        content, location, ("screen", "regions"), ("screen", "regions"), errors
    )
    if obj is None:
        return
    screen = _check_object_keys(
        obj.get("screen"),
        f"{location}.screen",
        ("width", "height"),
        ("width", "height"),
        errors,
    )
    screen_width = screen_height = None
    if screen is not None:
        screen_width = screen.get("width")
        screen_height = screen.get("height")
        if not _positive_integer(screen_width):
            _error(errors, f"{location}.screen.width", "must be a positive integer")
        if not _positive_integer(screen_height):
            _error(errors, f"{location}.screen.height", "must be a positive integer")
        if _positive_integer(screen_width) and screen_width > 32767:
            _error(errors, f"{location}.screen.width", "must not exceed 32767")
        if _positive_integer(screen_height) and screen_height > 32767:
            _error(errors, f"{location}.screen.height", "must not exceed 32767")
        if require_480_profile and (
            _positive_integer(screen_width)
            and screen_width != PRODUCT_SCREEN_WIDTH
        ):
            _error(
                errors,
                f"{location}.screen.width",
                f"must equal the 480 profile width {PRODUCT_SCREEN_WIDTH}",
            )
        if require_480_profile and (
            _positive_integer(screen_height)
            and screen_height != PRODUCT_SCREEN_HEIGHT
        ):
            _error(
                errors,
                f"{location}.screen.height",
                f"must equal the 480 profile height {PRODUCT_SCREEN_HEIGHT}",
            )

    regions = obj.get("regions")
    if not isinstance(regions, list):
        _error(errors, f"{location}.regions", "must be an array")
        return
    if len(regions) > 1024:
        _error(errors, f"{location}.regions", "must contain at most 1024 regions")
    seen_ids: set[str] = set()
    for index, value in enumerate(regions):
        item_location = f"{location}.regions[{index}]"
        region = _check_object_keys(
            value,
            item_location,
            ("id", "x", "y", "width", "height"),
            ("id", "x", "y", "width", "height"),
            errors,
        )
        if region is None:
            continue
        region_id = region.get("id")
        if _check_id(region_id, f"{item_location}.id", errors):
            if region_id in seen_ids:
                _error(errors, f"{item_location}.id", "must be unique")
            seen_ids.add(region_id)
        coordinates: dict[str, int] = {}
        for key in ("x", "y", "width", "height"):
            coordinate = region.get(key)
            valid = isinstance(coordinate, int) and not isinstance(coordinate, bool)
            if not valid or (key in ("width", "height") and coordinate <= 0) or (
                key in ("x", "y") and coordinate < 0
            ):
                _error(errors, f"{item_location}.{key}", "must be a valid non-negative dimension")
            else:
                coordinates[key] = coordinate
        if (
            _positive_integer(screen_width)
            and _positive_integer(screen_height)
            and len(coordinates) == 4
        ):
            if coordinates["x"] + coordinates["width"] > screen_width:
                _error(errors, item_location, "extends past the screen width")
            if coordinates["y"] + coordinates["height"] > screen_height:
                _error(errors, item_location, "extends past the screen height")


def _parse_partition_size_bytes(raw: str) -> int | None:
    text = raw.strip()
    if not text:
        return None
    mult = 1
    upper = text.upper()
    if upper.endswith("K"):
        text, mult = text[:-1].strip(), 1024
    elif upper.endswith("M"):
        text, mult = text[:-1].strip(), 1024 * 1024
    try:
        value = int(text, 0)
    except ValueError:
        return None
    return value * mult if value > 0 else None


def _partition_budget_limits(product_root: Path) -> dict[str, int]:
    csv_path = product_root / "partitions.csv"
    if not csv_path.is_file():
        return {}
    limits: dict[str, int] = {}
    try:
        lines = csv_path.read_text(encoding="utf-8").splitlines()
    except (OSError, UnicodeError):
        return {}
    for raw_line in lines:
        line = raw_line.split("#", 1)[0].strip()
        if not line:
            continue
        fields = [part.strip() for part in line.split(",")]
        if len(fields) < 5:
            continue
        name = fields[0]
        if name == "main_app":
            size = _parse_partition_size_bytes(fields[4])
            if size is not None:
                limits["firmware_flash_bytes"] = size
        elif name == "product_assets":
            size = _parse_partition_size_bytes(fields[4])
            if size is not None:
                limits["asset_flash_bytes"] = size
    return limits


def _validate_resource_set(
    value: Any,
    location: str,
    errors: list[str],
    partition_limits: dict[str, int] | None = None,
) -> dict[str, int] | None:
    obj = _check_object_keys(value, location, RESOURCE_KEYS, RESOURCE_KEYS, errors)
    if obj is None:
        return None
    result: dict[str, int] = {}
    for key in RESOURCE_KEYS:
        item = obj.get(key)
        if not isinstance(item, int) or isinstance(item, bool) or item <= 0:
            _error(errors, f"{location}.{key}", "must be a positive integer")
        else:
            result[key] = item
            maximum = RESOURCE_MAXIMUMS.get(key)
            if partition_limits and key in partition_limits:
                maximum = min(maximum, partition_limits[key]) if maximum is not None else partition_limits[key]
            if maximum is not None and item > maximum:
                _error(
                    errors,
                    f"{location}.{key}",
                    f"exceeds the shared hardware limit of {maximum} bytes",
                )
    return result


#: ``nav <mode> <style>`` is the one flow command whose destination is fixed at
#: authoring time, so it can be bound to the manifest statically.
SIM_TEST_NAV_COMMAND_RE = re.compile(r"nav\s+(\d+)\s+(\d+)")
#: Every log marker that names a mode/style pair, however it was reached. A pair
#: the manifest cannot produce is unreachable no matter what the step does.
SIM_TEST_MODE_STYLE_MARKER_RE = re.compile(r"mode=(\d+)\s+style=(\d+)")


def _check_mode_style_reachable(
    mode_index: int,
    style_index: int,
    counts: list[int],
    location: str,
    what: str,
    errors: list[str],
) -> None:
    """Reject a mode/style pair the manifest cannot produce.

    A flow that outlives the content it drives fails as a step timeout - the
    firmware simply never emits the marker - which reads as a hang rather than
    as the stale reference it is. Binding the pair to the manifest turns that
    into a named error at validation time.
    """

    if mode_index >= len(counts):
        _error(
            errors,
            location,
            f"{what} mode {mode_index}, but the manifest declares "
            f"{len(counts)} mode(s)",
        )
    elif style_index >= counts[mode_index]:
        _error(
            errors,
            location,
            f"{what} mode {mode_index} style {style_index}, but that mode "
            f"declares {counts[mode_index]} style(s); the firmware never emits "
            "that marker, so the step times out instead of failing",
        )


def _validate_simulator_test_flow(
    root: Path,
    flow_path: Path,
    location: str,
    errors: list[str],
    require_versioned_evidence: bool = False,
    mode_style_counts: list[int] | None = None,
) -> None:
    """Validate bounded flow metadata without executing product-owned code."""

    try:
        value = _load_json(flow_path)
    except (OSError, UnicodeError, json.JSONDecodeError, DuplicateKeyError) as exc:
        _error(errors, location, f"invalid simulator flow JSON: {exc}")
        return
    # Native runners use one bounded runtime deadline. Legacy LVGL flows keep
    # their startup and per-step deadlines under schema 1.
    native_flow = isinstance(value, dict) and value.get("schema_version") == 2
    timeout_keys = (("overall_timeout_seconds",) if native_flow else (
        "startup_timeout_seconds", "step_timeout_seconds", "overall_timeout_seconds"))
    flow_keys = ("schema_version", "fixture", *timeout_keys, "steps")
    flow = _check_object_keys(
        value,
        location,
        flow_keys,
        flow_keys,
        errors,
    )
    if flow is None:
        return
    if type(flow.get("schema_version")) is not int or flow.get("schema_version") not in (SIM_TEST_FLOW_SCHEMA_VERSION, 2):
        _error(
            errors,
            f"{location}.schema_version",
            f"must equal {SIM_TEST_FLOW_SCHEMA_VERSION} (legacy) or 2 (native)",
        )
    timeouts: dict[str, float] = {}
    for key in timeout_keys:
        timeout = flow.get(key)
        if (
            isinstance(timeout, bool)
            or not isinstance(timeout, (int, float))
            or not 0.1 <= timeout <= 120
        ):
            _error(errors, f"{location}.{key}", "must be between 0.1 and 120 seconds")
        else:
            timeouts[key] = float(timeout)
    overall = timeouts.get("overall_timeout_seconds")
    if overall is not None:
        for key in ("startup_timeout_seconds", "step_timeout_seconds"):
            if key in timeouts and timeouts[key] >= overall:
                _error(errors, f"{location}.{key}", "must be shorter than the overall timeout")

    fixture_path = _safe_resource_path(
        root, flow.get("fixture"), f"{location}.fixture", errors
    )
    if fixture_path is not None:
        fixture_reference = flow.get("fixture")
        assert isinstance(fixture_reference, str)
        if (
            require_versioned_evidence
            and (
                SIM_TEST_VERSIONED_JSON_RE.fullmatch(
                    PurePosixPath(fixture_reference).name
                ) is None
                or SIM_TEST_VERSIONED_JSON_RE.fullmatch(fixture_path.name) is None
            )
        ):
            _error(
                errors,
                f"{location}.fixture",
                "must use a versioned filename ending in .vN.json",
            )
        try:
            fixture_value = _load_json(fixture_path)
        except (OSError, UnicodeError, json.JSONDecodeError, DuplicateKeyError) as exc:
            _error(errors, f"{location}.fixture", f"invalid fixture JSON: {exc}")
        else:
            fixture = _check_object_keys(
                fixture_value,
                f"{location}.fixture",
                ("schema_version", "provisioned"),
                ("schema_version", "provisioned"),
                errors,
            )
            if fixture is not None:
                if fixture.get("schema_version") != SIM_TEST_FIXTURE_SCHEMA_VERSION:
                    _error(
                        errors,
                        f"{location}.fixture.schema_version",
                        f"must equal {SIM_TEST_FIXTURE_SCHEMA_VERSION}",
                    )
                if not isinstance(fixture.get("provisioned"), bool):
                    _error(errors, f"{location}.fixture.provisioned", "must be a boolean")

    steps = flow.get("steps")
    if not isinstance(steps, list) or not 1 <= len(steps) <= SIM_TEST_MAX_STEPS:
        _error(
            errors,
            f"{location}.steps",
            f"must contain between 1 and {SIM_TEST_MAX_STEPS} steps",
        )
        return
    seen_ids: set[str] = set()
    for index, item in enumerate(steps):
        step_location = f"{location}.steps[{index}]"
        step = _check_object_keys(
            item,
            step_location,
            ("id", "command"),
            (
                "id",
                "command",
                "timeout_seconds",
                "pre_delay_seconds",
                "expect_log",
                "expect_screenshot",
                "compare",
            ),
            errors,
        )
        if step is None:
            continue
        step_id = step.get("id")
        if _check_nonempty_string(step_id, f"{step_location}.id", errors, 48):
            if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,47}", step_id):
                _error(errors, f"{step_location}.id", "must be a short ASCII identifier")
            elif step_id in seen_ids:
                _error(errors, f"{step_location}.id", "must be unique")
            else:
                seen_ids.add(step_id)
        command = step.get("command")
        if _check_nonempty_string(command, f"{step_location}.command", errors, 127):
            assert isinstance(command, str)
            if "\n" in command or "\r" in command or "\0" in command:
                _error(errors, f"{step_location}.command", "must contain exactly one command")
            if len(command.encode("utf-8")) > 127:
                _error(errors, f"{step_location}.command", "must not exceed 127 UTF-8 bytes")
            if mode_style_counts is not None:
                nav = SIM_TEST_NAV_COMMAND_RE.fullmatch(command.strip())
                if nav is not None:
                    _check_mode_style_reachable(
                        int(nav.group(1)),
                        int(nav.group(2)),
                        mode_style_counts,
                        f"{step_location}.command",
                        "navigates to",
                        errors,
                    )
        if "timeout_seconds" in step:
            timeout = step["timeout_seconds"]
            if (
                isinstance(timeout, bool)
                or not isinstance(timeout, (int, float))
                or not 0.1 <= timeout <= 120
            ):
                _error(
                    errors,
                    f"{step_location}.timeout_seconds",
                    "must be between 0.1 and 120 seconds",
                )
        if "pre_delay_seconds" in step:
            pre_delay = step["pre_delay_seconds"]
            if (
                isinstance(pre_delay, bool)
                or not isinstance(pre_delay, (int, float))
                or not 0.1 <= pre_delay <= 5
            ):
                _error(
                    errors,
                    f"{step_location}.pre_delay_seconds",
                    "must be between 0.1 and 5 seconds",
                )
        expect_log = step.get("expect_log")
        if expect_log is not None:
            log_assertion = _check_object_keys(
                expect_log,
                f"{step_location}.expect_log",
                ("contains",),
                ("contains",),
                errors,
            )
            if log_assertion is not None:
                marker = log_assertion.get("contains")
                if mode_style_counts is not None and isinstance(marker, str):
                    pair = SIM_TEST_MODE_STYLE_MARKER_RE.search(marker)
                    if pair is not None:
                        _check_mode_style_reachable(
                            int(pair.group(1)),
                            int(pair.group(2)),
                            mode_style_counts,
                            f"{step_location}.expect_log.contains",
                            "expects",
                            errors,
                        )
                _check_nonempty_string(
                    log_assertion.get("contains"),
                    f"{step_location}.expect_log.contains",
                    errors,
                    240,
                )
        screenshot = step.get("expect_screenshot")
        if screenshot is not None and (
            not isinstance(screenshot, str)
            or not re.fullmatch(
                r"(?:shots/[A-Za-z0-9][A-Za-z0-9_.-]{0,47}\.bmp|[A-Za-z0-9][A-Za-z0-9_.-]{0,63}\.png)", screenshot
            )
        ):
            _error(
                errors,
                f"{step_location}.expect_screenshot",
                "must be shots/<safe-name>.bmp or a native <safe-name>.png",
            )
        if expect_log is None and screenshot is None:
            _error(errors, step_location, "must assert expect_log or expect_screenshot")

        if "compare" not in step:
            continue
        compare = _check_object_keys(
            step.get("compare"),
            f"{step_location}.compare",
            ("golden", "mask", "max_channel_delta", "max_changed_ratio"),
            ("golden", "mask", "max_channel_delta", "max_changed_ratio"),
            errors,
        )
        if compare is None:
            continue
        if screenshot is None:
            _error(errors, f"{step_location}.compare", "requires expect_screenshot")
        for key, directory in (("golden", "goldens"), ("mask", "masks")):
            comparison_path = _safe_resource_path(
                root,
                compare.get(key),
                f"{step_location}.compare.{key}",
                errors,
            )
            if comparison_path is not None:
                expected_root = (root / "tests" / "sim" / directory).resolve()
                try:
                    comparison_path.relative_to(expected_root)
                except ValueError:
                    _error(
                        errors,
                        f"{step_location}.compare.{key}",
                        f"must be stored under tests/sim/{directory}/",
                    )
        delta = compare.get("max_channel_delta")
        if isinstance(delta, bool) or not isinstance(delta, int) or not 0 <= delta <= 255:
            _error(
                errors,
                f"{step_location}.compare.max_channel_delta",
                "must be an integer from 0 to 255",
            )
        ratio = compare.get("max_changed_ratio")
        if (
            isinstance(ratio, bool)
            or not isinstance(ratio, (int, float))
            or not 0 <= ratio <= 1
        ):
            _error(
                errors,
                f"{step_location}.compare.max_changed_ratio",
                "must be between 0 and 1",
            )


def _validate_simulator_tests(
    root: Path,
    value: Any,
    errors: list[str],
    require_versioned_evidence: bool = False,
    mode_style_counts: list[int] | None = None,
) -> None:
    tests = _check_object_keys(value, "$.tests", ("simulator",), ("simulator",), errors)
    if tests is None:
        return
    simulator = _check_object_keys(
        tests.get("simulator"),
        "$.tests.simulator",
        ("runner", "flow"),
        ("runner", "flow"),
        errors,
    )
    if simulator is None:
        return
    runner = _safe_resource_path(
        root, simulator.get("runner"), "$.tests.simulator.runner", errors
    )
    flow = _safe_resource_path(
        root, simulator.get("flow"), "$.tests.simulator.flow", errors
    )
    test_root = (root / "tests" / "sim").resolve()
    for key, candidate, suffix in (
        ("runner", runner, ".py"),
        ("flow", flow, ".json"),
    ):
        if candidate is None:
            continue
        try:
            candidate.relative_to(test_root)
        except ValueError:
            _error(errors, f"$.tests.simulator.{key}", "must be stored under tests/sim/")
        if candidate.suffix != suffix:
            _error(errors, f"$.tests.simulator.{key}", f"must reference a {suffix} file")
    if flow is not None and flow.suffix == ".json":
        flow_reference = simulator.get("flow")
        assert isinstance(flow_reference, str)
        if (
            require_versioned_evidence
            and (
                SIM_TEST_VERSIONED_JSON_RE.fullmatch(
                    PurePosixPath(flow_reference).name
                ) is None
                or SIM_TEST_VERSIONED_JSON_RE.fullmatch(flow.name) is None
            )
        ):
            _error(
                errors,
                "$.tests.simulator.flow",
                "must use a versioned filename ending in .vN.json",
            )
        _validate_simulator_test_flow(
            root,
            flow,
            "$.tests.simulator.flow",
            errors,
            require_versioned_evidence=require_versioned_evidence,
            mode_style_counts=mode_style_counts,
        )


def validate_manifest(
    manifest_path: Path | str,
    *,
    require_480_profile: bool = False,
    require_versioned_sim_evidence: bool = False,
) -> list[str]:
    """Return validation errors. An empty list means the manifest is valid."""

    path = Path(manifest_path).resolve()
    errors: list[str] = []
    try:
        manifest = _load_json(path)
    except (OSError, UnicodeError, json.JSONDecodeError, DuplicateKeyError) as exc:
        return [f"$: cannot read manifest: {exc}"]

    root = path.parent
    top = _check_object_keys(
        manifest,
        "$",
        ("schema_version", "baseline", "product", "adapter", "modes", "ui", "content", "resources"),
        (
            "schema_version",
            "baseline",
            "product",
            "adapter",
            "build",
            "modes",
            "ui",
            # Copy ids the product hands across the content ABI into baseline
            # chrome (guide overlay, boot tagline). Optional, but once
            # present every listed string is held to the baseline charset —
            # see font_coverage_warnings().
            "chrome_strings",
            "content",
            # Font generation settings. Optional; its only key today is
            # symbolPrefix, which selects the prefix of the generated font
            # filenames and therefore of the fonts' names in the glyph store
            # (lv_font_conv derives them from the filenames). A product that
            # omits the block keeps the deprecated mosaico_ prefix until 3.0.0.
            "fonts",
            "tests",
            "resources",
        ),
        errors,
    )
    if top is None:
        return errors
    if top.get("schema_version") != 1:
        _error(errors, "$.schema_version", "must equal 1")

    chrome_strings = top.get("chrome_strings")
    if chrome_strings is not None:
        if not isinstance(chrome_strings, list):
            _error(errors, "$.chrome_strings", "must be an array of copy ids")
        else:
            if len(chrome_strings) > 1024:
                _error(
                    errors,
                    "$.chrome_strings",
                    "must contain at most 1024 copy ids",
                )
            seen_chrome_strings: set[str] = set()
            for index, copy_id in enumerate(chrome_strings):
                location = f"$.chrome_strings[{index}]"
                if not _check_nonempty_string(copy_id, location, errors, 96):
                    continue
                assert isinstance(copy_id, str)
                if copy_id in seen_chrome_strings:
                    _error(errors, location, "must be unique")
                seen_chrome_strings.add(copy_id)

    baseline = _check_object_keys(
        top.get("baseline"),
        "$.baseline",
        ("compatibility", "revision", "scaffold_revision"),
        ("compatibility", "revision", "scaffold_revision"),
        errors,
    )
    if baseline is not None:
        compatibility = baseline.get("compatibility")
        if compatibility != MOSAICO_NATIVE_BASELINE_COMPATIBILITY:
            _error(
                errors,
                "$.baseline.compatibility",
                f"must equal '{MOSAICO_NATIVE_BASELINE_COMPATIBILITY}' for "
                "this baseline",
            )
        revision = baseline.get("revision")
        if not isinstance(revision, int) or isinstance(revision, bool) or revision != BASELINE_REVISION:
            _error(
                errors,
                "$.baseline.revision",
                f"must equal contract revision {BASELINE_REVISION}",
            )
        scaffold_revision = baseline.get("scaffold_revision")
        if (
            not isinstance(scaffold_revision, int)
            or isinstance(scaffold_revision, bool)
            or scaffold_revision != PRODUCT_SCAFFOLD_REVISION
        ):
            _error(
                errors,
                "$.baseline.scaffold_revision",
                f"must equal product scaffold revision {PRODUCT_SCAFFOLD_REVISION}",
            )

    product = _check_object_keys(
        top.get("product"),
        "$.product",
        ("id", "version", "name"),
        ("id", "version", "name"),
        errors,
    )
    if product is not None:
        _check_id(product.get("id"), "$.product.id", errors)
        version = product.get("version")
        if _check_nonempty_string(version, "$.product.version", errors, 48):
            if not SEMVER_RE.fullmatch(version):
                _error(
                    errors,
                    "$.product.version",
                    "must use stable X.Y.Z without leading zeros, prerelease, or build metadata",
                )
        _check_localized(product.get("name"), "$.product.name", errors)

    adapter_source_path: Path | None = None
    board_config_getter: Any = None
    common_source_paths: list[Path] = []
    adapter = _check_object_keys(
        top.get("adapter"),
        "$.adapter",
        ("abi_version", "source", "header", "getter", "descriptor_getter", "capabilities"),
        (
            "abi_version",
            "source",
            "header",
            "getter",
            "descriptor_getter",
            "board_config_getter",
            "capabilities",
        ),
        errors,
    )
    if adapter is not None:
        if adapter.get("abi_version") != PRODUCT_ADAPTER_ABI:
            _error(
                errors,
                "$.adapter.abi_version",
                f"must equal {PRODUCT_ADAPTER_ABI}",
            )
        source_path = _safe_resource_path(
            root, adapter.get("source"), "$.adapter.source", errors
        )
        adapter_source_path = source_path
        header_path = _safe_resource_path(
            root, adapter.get("header"), "$.adapter.header", errors
        )
        _validate_file_suffix(
            source_path, ADAPTER_SOURCE_SUFFIXES, "$.adapter.source", "C/C++ source", errors
        )
        _validate_file_suffix(
            header_path, ADAPTER_HEADER_SUFFIXES, "$.adapter.header", "C/C++ header", errors
        )
        getter = adapter.get("getter")
        if not isinstance(getter, str) or not C_IDENTIFIER_RE.fullmatch(getter):
            _error(errors, "$.adapter.getter", "must be a C identifier")
        descriptor_getter = adapter.get("descriptor_getter")
        if (
            not isinstance(descriptor_getter, str)
            or not C_IDENTIFIER_RE.fullmatch(descriptor_getter)
        ):
            _error(errors, "$.adapter.descriptor_getter", "must be a C identifier")
        board_config_getter = adapter.get("board_config_getter")
        if board_config_getter is not None and (
            not isinstance(board_config_getter, str)
            or not C_IDENTIFIER_RE.fullmatch(board_config_getter)
        ):
            _error(errors, "$.adapter.board_config_getter", "must be a C identifier")
        if source_path is not None and source_path.suffix in ADAPTER_SOURCE_SUFFIXES:
            _source_defines_getter(
                source_path,
                getter,
                "mosaico_content_adapter_t",
                "$.adapter.getter",
                errors,
            )
            _source_defines_getter(
                source_path,
                descriptor_getter,
                "mosaico_product_descriptor_t",
                "$.adapter.descriptor_getter",
                errors,
            )
        capabilities = adapter.get("capabilities")
        if not isinstance(capabilities, list):
            _error(errors, "$.adapter.capabilities", "must be an array")
        else:
            seen_capabilities: set[str] = set()
            for index, capability in enumerate(capabilities):
                location = f"$.adapter.capabilities[{index}]"
                if capability not in PRODUCT_CAPABILITIES:
                    _error(errors, location, f"must be one of {sorted(PRODUCT_CAPABILITIES)}")
                elif capability in seen_capabilities:
                    _error(errors, location, "must be unique")
                else:
                    seen_capabilities.add(capability)

    if "build" in top:
        build_value = top.get("build")
        build = _check_object_keys(
            build_value,
            "$.build",
            (
                "firmware_sources",
                "simulator_sources",
                "include_dirs",
                "private_requires",
            ),
            (
                "common_sources",
                "firmware_sources",
                "simulator_sources",
                "include_dirs",
                "private_requires",
            ),
            errors,
        )
        if build is not None:
            common_source_paths = _validate_build_source_list(
                root,
                build.get("common_sources", []),
                "$.build.common_sources",
                adapter_source_path,
                errors,
            )
            firmware_source_paths = _validate_build_source_list(
                root,
                build.get("firmware_sources"),
                "$.build.firmware_sources",
                adapter_source_path,
                errors,
            )
            simulator_source_paths = _validate_build_source_list(
                root,
                build.get("simulator_sources"),
                "$.build.simulator_sources",
                adapter_source_path,
                errors,
            )
            source_owners: dict[Path, str] = {}
            for owner, paths in (
                ("common_sources", common_source_paths),
                ("firmware_sources", firmware_source_paths),
                ("simulator_sources", simulator_source_paths),
            ):
                for source_path in paths:
                    previous = source_owners.get(source_path)
                    if previous is not None and previous != owner:
                        _error(
                            errors,
                            f"$.build.{owner}",
                            f"{source_path.name} is already declared in $.build.{previous}",
                        )
                    else:
                        source_owners[source_path] = owner
            _validate_include_dirs(
                root, build.get("include_dirs"), "$.build.include_dirs", errors
            )
            _validate_private_requires(
                build.get("private_requires"), "$.build.private_requires", errors
            )

    if (board_config_getter is not None and
        adapter_source_path is not None and
        adapter_source_path.suffix in ADAPTER_SOURCE_SUFFIXES):
        _sources_define_getter(
            [adapter_source_path, *common_source_paths],
            board_config_getter,
            "mosaico_board_config_t",
            "$.adapter.board_config_getter",
            errors,
        )

    modes = top.get("modes")
    if not isinstance(modes, list) or not 1 <= len(modes) <= 6:
        _error(errors, "$.modes", "must contain between 1 and 6 modes")
    else:
        mode_ids: set[str] = set()
        for mode_index, value in enumerate(modes):
            location = f"$.modes[{mode_index}]"
            mode = _check_object_keys(
                value, location, ("id", "label", "styles"), ("id", "label", "styles"), errors
            )
            if mode is None:
                continue
            mode_id = mode.get("id")
            if _check_id(mode_id, f"{location}.id", errors):
                if mode_id in mode_ids:
                    _error(errors, f"{location}.id", "must be unique")
                mode_ids.add(mode_id)
            _check_localized(mode.get("label"), f"{location}.label", errors)
            styles = mode.get("styles")
            if not isinstance(styles, list) or not 1 <= len(styles) <= 8:
                _error(errors, f"{location}.styles", "must contain between 1 and 8 styles")
                continue
            style_ids: set[str] = set()
            for style_index, style_value in enumerate(styles):
                style_location = f"{location}.styles[{style_index}]"
                style = _check_object_keys(
                    style_value,
                    style_location,
                    ("id", "label"),
                    ("id", "label"),
                    errors,
                )
                if style is None:
                    continue
                style_id = style.get("id")
                if _check_id(style_id, f"{style_location}.id", errors):
                    if style_id in style_ids:
                        _error(
                            errors,
                            f"{style_location}.id",
                            "must be unique within its mode",
                        )
                    style_ids.add(style_id)
                _check_localized(style.get("label"), f"{style_location}.label", errors)

    ui = _check_object_keys(top.get("ui"), "$.ui", ("gsp",), ("gsp",), errors)
    if ui is not None:
        gsp = _check_object_keys(ui.get("gsp"), "$.ui.gsp",
                                 ("namespace", "fragments", "budgets"),
                                 ('namespace', 'fragments', 'budgets', 'font_proxy_manifest', 'touch_target_profile'), errors)
        if gsp is not None:
            if gsp.get("touch_target_profile", "standard") not in ("standard", "large"):
                _error(errors, "$.ui.gsp.touch_target_profile", "must be standard or large")
            if "font_proxy_manifest" in gsp:
                resource = _safe_resource_path(root, gsp["font_proxy_manifest"], "$.ui.gsp.font_proxy_manifest", errors)
                if resource is not None and resource.suffix != ".json":
                    _error(errors, "$.ui.gsp.font_proxy_manifest", "must reference a JSON font proxy manifest")
            namespace = gsp.get("namespace")
            if not isinstance(namespace, str) or not re.fullmatch(r"[a-z][a-z0-9_]{0,47}", namespace):
                _error(errors, "$.ui.gsp.namespace", "must be a lowercase C identifier of at most 48 characters")
            fragments = gsp.get("fragments")
            if not isinstance(fragments, list) or not 1 <= len(fragments) <= 6:
                _error(errors, "$.ui.gsp.fragments", "must contain one fragment per mode (1..6)")
            else:
                if isinstance(modes, list) and len(fragments) != len(modes):
                    _error(errors, "$.ui.gsp.fragments", "must contain exactly one fragment per mode")
                seen_fragments: set[Path] = set()
                for index, fragment in enumerate(fragments):
                    location = f"$.ui.gsp.fragments[{index}]"
                    resource = _safe_resource_path(root, fragment, location, errors)
                    if resource is not None:
                        if resource.suffix != ".json":
                            _error(errors, location, "must reference a JSON scene fragment")
                        elif resource in seen_fragments:
                            _error(errors, location, "must be unique")
                        else:
                            seen_fragments.add(resource)
                            try:
                                scene = _load_json(resource)
                                if not isinstance(scene, dict) or not isinstance(scene.get("objects"), list) or not scene["objects"]:
                                    _error(errors, location, "must contain a non-empty objects array")
                            except (OSError, UnicodeError, ValueError) as exc:
                                _error(errors, location, f"cannot read scene fragment: {exc}")
            budgets = _check_object_keys(gsp.get("budgets"), "$.ui.gsp.budgets",
                                         ("font_bytes", "tile_bytes"), ("font_bytes", "tile_bytes"), errors)
            if budgets is not None:
                for key, value in budgets.items():
                    if type(value) is not int or not 1 <= value <= 16777216:
                        _error(errors, f"$.ui.gsp.budgets.{key}", "must be an integer within 1..16777216")

    actual_asset_bytes = 0
    working_asset_bytes = {"internal_ram": 0, "psram": 0}
    declared_asset_paths: set[Path] = set()
    content = _check_object_keys(
        top.get("content"),
        "$.content",
        ("copy", "layout", "assets"),
        ("copy", "layout", "assets"),
        errors,
    )
    if content is not None:
        copy_path = _safe_resource_path(root, content.get("copy"), "$.content.copy", errors)
        if copy_path is not None:
            _validate_copy(copy_path, "$.content.copy", errors)
        layout_path = _safe_resource_path(root, content.get("layout"), "$.content.layout", errors)
        if layout_path is not None:
            _validate_layout(
                layout_path,
                "$.content.layout",
                errors,
                require_480_profile=require_480_profile,
            )
        assets = content.get("assets")
        if not isinstance(assets, list):
            _error(errors, "$.content.assets", "must be an array")
        else:
            if len(assets) > MAX_PRODUCT_ASSETS:
                _error(
                    errors,
                    "$.content.assets",
                    f"must contain at most {MAX_PRODUCT_ASSETS} assets",
                )
            asset_ids: set[str] = set()
            for index, value in enumerate(assets):
                location = f"$.content.assets[{index}]"
                asset = _check_object_keys(
                    value,
                    location,
                    ("id", "path", "type", "storage"),
                    ("id", "path", "type", "storage", "working_bytes"),
                    errors,
                )
                if asset is None:
                    continue
                asset_id = asset.get("id")
                if _check_id(asset_id, f"{location}.id", errors):
                    if asset_id in asset_ids:
                        _error(errors, f"{location}.id", "must be unique")
                    asset_ids.add(asset_id)
                asset_size = 0
                asset_path = _safe_resource_path(root, asset.get("path"), f"{location}.path", errors)
                if asset_path is not None:
                    if not ASSET_SUFFIX_RE.fullmatch(asset_path.suffix):
                        _error(
                            errors,
                            f"{location}.path",
                            "must end in a safe ASCII extension such as .bin or .png",
                        )
                    try:
                        asset_relative = asset_path.relative_to((root / "assets").resolve())
                    except ValueError:
                        _error(errors, f"{location}.path", "must be stored under assets/")
                    else:
                        if not asset_relative.parts:
                            _error(errors, f"{location}.path", "must reference an asset file")
                    if asset_path in declared_asset_paths:
                        _error(errors, f"{location}.path", "must not be listed more than once")
                    declared_asset_paths.add(asset_path)
                    asset_size = asset_path.stat().st_size
                    if asset_size == 0:
                        _error(errors, f"{location}.path", "asset file must not be empty")
                    actual_asset_bytes += asset_size
                if asset.get("type") not in ASSET_TYPES:
                    _error(errors, f"{location}.type", f"must be one of {sorted(ASSET_TYPES)}")
                storage = asset.get("storage")
                if storage not in ASSET_STORAGE:
                    _error(errors, f"{location}.storage", f"must be one of {sorted(ASSET_STORAGE)}")
                else:
                    working_bytes = asset.get("working_bytes")
                    if storage == "flash":
                        if working_bytes not in (None, 0):
                            _error(
                                errors,
                                f"{location}.working_bytes",
                                "must be omitted or zero for flash working storage",
                            )
                    elif not isinstance(working_bytes, int) or isinstance(
                        working_bytes, bool
                    ) or working_bytes <= 0:
                        _error(
                            errors,
                            f"{location}.working_bytes",
                            f"must be a positive integer for {storage} working storage",
                        )
                    else:
                        working_asset_bytes[storage] += working_bytes

    asset_root = root / "assets"
    ideas_asset_root = (
        (asset_root / "ideas").resolve()
        if (root / "mosaico-ideas.json").is_file()
        else None
    )
    if asset_root.is_dir():
        for candidate in sorted(asset_root.rglob("*")):
            if not candidate.is_file() or candidate.name == ".gitkeep":
                continue
            resolved = candidate.resolve()
            if ideas_asset_root is not None and (
                resolved == ideas_asset_root or ideas_asset_root in resolved.parents
            ):
                continue
            try:
                resolved.relative_to(root.resolve())
            except ValueError:
                _error(errors, "$.content.assets", f"asset resolves outside product: {candidate}")
                continue
            if resolved not in declared_asset_paths:
                relative = candidate.relative_to(root).as_posix()
                _error(errors, "$.content.assets", f"undeclared asset file: {relative}")

    if "tests" in top:
        declared_modes = top.get("modes")
        mode_style_counts: list[int] | None = None
        if isinstance(declared_modes, list) and all(
            isinstance(mode, dict) and isinstance(mode.get("styles"), list)
            for mode in declared_modes
        ):
            mode_style_counts = [len(mode["styles"]) for mode in declared_modes]
        _validate_simulator_tests(
            root,
            top.get("tests"),
            errors,
            require_versioned_evidence=require_versioned_sim_evidence,
            mode_style_counts=mode_style_counts,
        )

    resources = _check_object_keys(
        top.get("resources"),
        "$.resources",
        ("budgets", "estimates"),
        ("budgets", "estimates"),
        errors,
    )
    if resources is not None:
        partition_limits = _partition_budget_limits(root)
        budgets = _validate_resource_set(
            resources.get("budgets"), "$.resources.budgets", errors, partition_limits
        )
        estimates = _validate_resource_set(
            resources.get("estimates"), "$.resources.estimates", errors, partition_limits
        )
        if budgets is not None and estimates is not None:
            for key in RESOURCE_KEYS:
                if key in budgets and key in estimates and estimates[key] > budgets[key]:
                    _error(errors, f"$.resources.estimates.{key}", "exceeds its declared budget")
            asset_budget = budgets.get("asset_flash_bytes")
            if asset_budget is not None and actual_asset_bytes > asset_budget:
                _error(
                    errors,
                    "$.resources.budgets.asset_flash_bytes",
                    f"listed assets use {actual_asset_bytes} bytes, exceeding the budget",
                )
            asset_estimate = estimates.get("asset_flash_bytes")
            if asset_estimate is not None and actual_asset_bytes > asset_estimate:
                _error(
                    errors,
                    "$.resources.estimates.asset_flash_bytes",
                    f"listed assets use {actual_asset_bytes} bytes, exceeding the estimate",
                )
            for storage, resource_key in (
                ("internal_ram", "internal_ram_bytes"),
                ("psram", "psram_bytes"),
            ):
                working_bytes = working_asset_bytes[storage]
                working_budget = budgets.get(resource_key)
                if working_budget is not None and working_bytes > working_budget:
                    _error(
                        errors,
                        f"$.resources.budgets.{resource_key}",
                        f"assets requesting {storage} need {working_bytes} bytes, "
                        "exceeding the budget",
                    )
                working_estimate = estimates.get(resource_key)
                if working_estimate is not None and working_bytes > working_estimate:
                    _error(
                        errors,
                        f"$.resources.estimates.{resource_key}",
                        f"assets requesting {storage} need {working_bytes} bytes, "
                        "exceeding the estimate",
                    )

    return errors


def font_coverage_warnings(
    manifest_path: Path | str,
    font_manifest_path: Path | str | None = None,
) -> list[str]:
    """Report product strings the baseline system chrome cannot render.

    Mode/style labels and the product display name are drawn by baseline UI
    (mode/style toasts, settings panel, boot brand line) with the baseline
    font tiers, so characters outside the baseline charset appear as missing
    glyphs on device regardless of any product-owned fonts.

    This used to end with "Product copy is not checked here because products
    render it with fonts they declare themselves." That was false, and the
    false half is where a bug lived. The first-boot guide overlay is built
    from `ad->guide_lines` — strings the PRODUCT supplies across the content
    ABI — and every one of them is drawn with `&mosaico_body_24`, a baseline
    chrome font (components/mosaico_core/src/mosaico_runtime_init.c). A product
    whose guide line uses a glyph outside the baseline charset gets a tofu
    box it has no way to fix: no product-owned font is consulted on that
    path. A product-specific guide label can therefore expose this immediately
    during manifest validation.

    So the chrome-rendered surface is enumerated below and checked too. A
    product declares which of its copy ids cross the ABI into chrome via an
    optional `chrome_strings` list in product.json; anything listed is held
    to the baseline charset.
    """

    source = Path(
        font_manifest_path if font_manifest_path is not None
        else BASELINE_FONT_MANIFEST
    )
    warnings: list[str] = []
    try:
        charset = set(_load_json(source)["fullCharset"])
        conv_store = source.parent / "glyphs" / "font_noto_common_24_4.mgf"
        if font_manifest_path is None and conv_store.is_file():
            sys.path.insert(0, str(source.parent / "tools"))
            import glyph_store  # noqa: E402
            stored = glyph_store.decode_font(conv_store.read_bytes(), conv_store.name)
            charset.update(chr(cp) for cp in stored.cmap)
    except (OSError, UnicodeError, json.JSONDecodeError, DuplicateKeyError,
            KeyError, TypeError) as exc:
        return [f"$: cannot read baseline font charset {source}: {exc}"]
    try:
        manifest = _load_json(Path(manifest_path).resolve())
    except (OSError, UnicodeError, json.JSONDecodeError, DuplicateKeyError):
        return []  # validate_manifest() already reported the parse failure.
    if not isinstance(manifest, dict):
        return []

    def check(value: Any, location: str) -> None:
        if not isinstance(value, str):
            return
        uncovered = sorted({ch for ch in value if ch not in charset})
        if uncovered:
            warnings.append(
                f"{location}: {value!r} needs system-font characters not in "
                f"the baseline charset: {''.join(uncovered)} (regenerate the "
                "baseline font charset or change the label; product-owned "
                "fonts cannot cover baseline-rendered chrome)"
            )

    product = manifest.get("product")
    if isinstance(product, dict) and isinstance(product.get("name"), dict):
        for lang in ("zh", "en"):
            check(product["name"].get(lang), f"$.product.name.{lang}")
    modes = manifest.get("modes")
    if isinstance(modes, list):
        for mode_index, mode in enumerate(modes):
            if not isinstance(mode, dict):
                continue
            label = mode.get("label")
            if isinstance(label, dict):
                for lang in ("zh", "en"):
                    check(label.get(lang), f"$.modes[{mode_index}].label.{lang}")
            styles = mode.get("styles")
            if not isinstance(styles, list):
                continue
            for style_index, style in enumerate(styles):
                if not isinstance(style, dict):
                    continue
                style_label = style.get("label")
                if isinstance(style_label, dict):
                    for lang in ("zh", "en"):
                        check(
                            style_label.get(lang),
                            f"$.modes[{mode_index}].styles[{style_index}]"
                            f".label.{lang}",
                        )
    # Copy ids the product hands to baseline chrome. Everything reachable
    # from mosaico_content_adapter_t that a baseline font draws belongs here:
    # the boot tagline, the guide title, and every guide line's main and
    # detail text. The ids are the product's to declare — the framework
    # cannot know them — but the CHECK is not optional once declared.
    chrome_ids = manifest.get("chrome_strings")
    if chrome_ids is not None:
        if not isinstance(chrome_ids, list):
            warnings.append(
                "$.chrome_strings: must be a list of copy ids drawn by "
                "baseline chrome (guide lines, boot tagline)"
            )
        else:
            copy_path = None
            content = manifest.get("content")
            if isinstance(content, dict):
                copy_path = content.get("copy")
            copy_data: dict = {}
            if isinstance(copy_path, str):
                candidate = Path(manifest_path).resolve().parent / copy_path
                try:
                    copy_data = _load_json(candidate)
                except (OSError, UnicodeError, json.JSONDecodeError,
                        DuplicateKeyError) as exc:
                    warnings.append(
                        f"$.chrome_strings: cannot read {candidate}: {exc}")
            for copy_id in chrome_ids:
                entry = copy_data.get(copy_id) if isinstance(copy_id, str) \
                    else None
                if not isinstance(entry, dict):
                    warnings.append(
                        f"$.chrome_strings: {copy_id!r} is not a copy id in "
                        f"{copy_path}")
                    continue
                for lang in ("zh", "en"):
                    check(entry.get(lang), f"$.chrome_strings[{copy_id}].{lang}")

    return warnings


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path, help="Path to product.json")
    parser.add_argument(
        "--emit-cmake",
        type=Path,
        help="Write validated adapter source/getter selections as a CMake include",
    )
    parser.add_argument(
        "--strict-fonts",
        action="store_true",
        help="Fail when system-rendered labels fall outside the baseline "
        "font charset instead of warning",
    )
    parser.add_argument(
        "--require-480-profile",
        action="store_true",
        help="Require content/layout.json to use the native 480 x 480 profile",
    )
    parser.add_argument(
        "--require-versioned-sim-evidence",
        action="store_true",
        help="Require selected simulator flow/fixture names to end in .vN.json",
    )
    parser.add_argument(
        "--font-manifest",
        type=Path,
        help="Override the baseline font manifest used for charset coverage",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    errors = validate_manifest(
        args.manifest,
        require_480_profile=args.require_480_profile,
        require_versioned_sim_evidence=args.require_versioned_sim_evidence,
    )
    if errors:
        for item in errors:
            print(f"ERROR {item}", file=sys.stderr)
        return 1
    coverage = font_coverage_warnings(args.manifest, args.font_manifest)
    for item in coverage:
        prefix = "ERROR" if args.strict_fonts else "WARNING"
        print(f"{prefix} {item}", file=sys.stderr)
    if coverage and args.strict_fonts:
        return 1
    if args.emit_cmake is not None:
        try:
            emit_cmake(args.manifest, args.emit_cmake)
        except (OSError, ValueError, KeyError, json.JSONDecodeError) as exc:
            print(f"ERROR cannot emit CMake: {exc}", file=sys.stderr)
            return 1
    print(f"PRODUCT MANIFEST PASS: {args.manifest.resolve()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
