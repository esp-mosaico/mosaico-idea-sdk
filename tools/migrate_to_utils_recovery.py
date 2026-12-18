#!/usr/bin/env python3
"""Provision or migrate a board onto the esp-mosaico-utils retained Recovery.

Writes the reviewed esp-mosaico-utils Recovery bundle (bootloader, initial
otadata, vibe_mode Recovery) together with this framework's
mosaico-retained-test-2m-v2 partition table and its model/font/
product_assets resource images, in ROM download mode and without a
whole-flash erase. Boards on the framework's former 1m-v1 layout have the
stale regions the Recovery would reject erased first, and their NVS copied to
the new location. Routine application updates belong to
`mosaico.py iris app-update`.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import struct
import subprocess
import sys
import time
from typing import Any, Sequence

from mosaico_utils_paths import TOOLS_PY_ROOT
from verify_release_environment import ESP_IDF_MASTER_COMMIT


PARTITION_TABLE_OFFSET = 0x8000
PARTITION_TABLE_SIZE = 0x1000
BOOTLOADER_OFFSET = 0x2000
ESP_IMAGE_MAGIC = b"\xe9"
# esp_app_desc_t follows the image header and first segment header.
APP_DESC_OFFSET = 32
APP_DESC_MAGIC = 0xABCD5432
APP_DESC_IDF_VER = slice(APP_DESC_OFFSET + 112, APP_DESC_OFFSET + 144)
IDF_DESCRIBE_COMMIT = re.compile(r"-g([0-9a-f]{7,40})")
PARTITION_ENTRY = struct.Struct("<HBBII16sI")
PARTITION_MAGIC = 0x50AA
PARTITION_MD5_MAGIC = 0xEBEB
PARTITION_MD5_PREFIX = b"\xeb\xeb" + b"\xff" * 14
APP_TYPE = 0x00
DATA_TYPE = 0x01
APP_FACTORY_SUBTYPE = 0x00
APP_TEST_SUBTYPE = 0x20
APP_OTA0_SUBTYPE = 0x10
DATA_OTADATA_SUBTYPE = 0x00
DATA_NVS_SUBTYPE = 0x02
DATA_COREDUMP_SUBTYPE = 0x03
EXPECTED_OTADATA_SIZE = 0x2000
DATA_PHY_SUBTYPE = 0x01
DATA_SPIFFS_SUBTYPE = 0x82
DATA_FONT_SUBTYPE = 0x40
# esp-mosaico-utils Recovery owns these five entries (layout test-2m-v2).
RECOVERY_PREFIX = (
    ("otadata", DATA_TYPE, DATA_OTADATA_SUBTYPE, 0x9000, 0x2000),
    ("phy_init", DATA_TYPE, DATA_PHY_SUBTYPE, 0xB000, 0x1000),
    ("sysmeta", DATA_TYPE, DATA_NVS_SUBTYPE, 0xC000, 0x14000),
    ("vibe_mode", APP_TYPE, APP_TEST_SUBTYPE, 0x20000, 0x1C0000),
    ("coredump", DATA_TYPE, DATA_COREDUMP_SUBTYPE, 0x1E0000, 0x20000),
)
# Recovery 0.1 used the same retained geometry with a factory app. Recognize
# this exact prefix for an explicitly approved transition to Recovery 0.2;
# its sysmeta, coredump and in-place application NVS remain valid data.
RECOVERY_2M_V1_PREFIX = (
    *RECOVERY_PREFIX[:3],
    ("factory", APP_TYPE, APP_FACTORY_SUBTYPE, 0x20000, 0x1C0000),
    *RECOVERY_PREFIX[4:],
)
TARGET_LAYOUT = (
    *RECOVERY_PREFIX,
    ("nvs", DATA_TYPE, DATA_NVS_SUBTYPE, 0x200000, 0x10000),
    ("main_app", APP_TYPE, APP_OTA0_SUBTYPE, 0x210000, 0x700000),
    ("model", DATA_TYPE, DATA_SPIFFS_SUBTYPE, 0x910000, 0x60000),
    ("font", DATA_TYPE, DATA_FONT_SUBTYPE, 0x970000, 0x3A0000),
    ("product_assets", DATA_TYPE, DATA_SPIFFS_SUBTYPE, 0xD10000, 0x2F0000),
)
# Earlier framework tables used IDF's subtype name as the partition label.
# Recovery System Update requires main_app; retain source-layout recognition.
FRAMEWORK_2M_OTA0_LABEL_LAYOUT = tuple(
    ("ota_0", *entry[1:]) if entry[0] == "main_app" else entry
    for entry in TARGET_LAYOUT
)
# The same layout before decision O13 re-split the application region
# (`model` 2 MiB, `font` 2 MiB at 0xB10000). Boards in the field carry it;
# everything from `nvs` up to `ota_0` is unchanged, so their nvs and sysmeta
# survive re-provisioning exactly as a current board's do.
FRAMEWORK_2M_WIDE_MODEL_LAYOUT = (
    *FRAMEWORK_2M_OTA0_LABEL_LAYOUT[:7],
    ("model", DATA_TYPE, DATA_SPIFFS_SUBTYPE, 0x910000, 0x200000),
    ("font", DATA_TYPE, DATA_FONT_SUBTYPE, 0xB10000, 0x200000),
    ("product_assets", DATA_TYPE, DATA_SPIFFS_SUBTYPE, 0xD10000, 0x2F0000),
)
# Layouts this framework shipped before adopting the utils Recovery.
FRAMEWORK_1M_LAYOUT = (
    ("nvs", DATA_TYPE, DATA_NVS_SUBTYPE, 0x9000, 0x6000),
    ("phy_init", DATA_TYPE, DATA_PHY_SUBTYPE, 0xF000, 0x1000),
    ("ota_0", APP_TYPE, APP_OTA0_SUBTYPE, 0x10000, 0x700000),
    ("coredump", DATA_TYPE, DATA_COREDUMP_SUBTYPE, 0x710000, 0x100000),
    ("model", DATA_TYPE, DATA_SPIFFS_SUBTYPE, 0x810000, 0x200000),
    ("factory", APP_TYPE, APP_FACTORY_SUBTYPE, 0xA10000, 0xFE000),
    ("otadata", DATA_TYPE, DATA_OTADATA_SUBTYPE, 0xB0E000, 0x2000),
    ("font", DATA_TYPE, DATA_FONT_SUBTYPE, 0xB10000, 0x200000),
    ("product_assets", DATA_TYPE, DATA_SPIFFS_SUBTYPE, 0xD10000, 0x2F0000),
)
LEGACY_LAYOUT = (
    ("nvs", DATA_TYPE, DATA_NVS_SUBTYPE, 0x9000, 0x6000),
    ("phy_init", DATA_TYPE, DATA_PHY_SUBTYPE, 0xF000, 0x1000),
    ("factory", APP_TYPE, APP_FACTORY_SUBTYPE, 0x10000, 0x800000),
    ("model", DATA_TYPE, DATA_SPIFFS_SUBTYPE, 0x810000, 0x200000),
    ("font", DATA_TYPE, DATA_FONT_SUBTYPE, 0xB10000, 0x200000),
    ("product_assets", DATA_TYPE, DATA_SPIFFS_SUBTYPE, 0xD10000, 0x2F0000),
)
# A layout that does not already carry the Recovery prefix leaves bytes the
# Recovery would reject (it aborts on a bad nvs or sysmeta), so these ranges
# are erased: otadata/phy_init/sysmeta, and coredump plus the new nvs.
STALE_REGIONS = ((0x9000, 0x20000 - 0x9000), (0x1E0000, 0x210000 - 0x1E0000))
REQUIRED_RESOURCE_LABELS = frozenset({"model", "font"})
OPTIONAL_RESOURCE_LABELS = frozenset({"product_assets"})
PROVISION_ROLE_PRIORITY = {
    "factory-recovery": 0,
    "resource:model": 10,
    "resource:font": 10,
    "resource:product_assets": 10,
    "nvs-migrated": 12,
    "otadata": 15,
    "bootloader": 20,
    "partition-table": 30,
}
RECOVERY_BUNDLE_IMAGES = {
    "bootloader": ("bootloader", BOOTLOADER_OFFSET),
    "ota_data": ("otadata", 0x9000),
    "recovery": ("factory-recovery", 0x20000),
    "partition_table": (None, PARTITION_TABLE_OFFSET),
}
DEFAULT_RECOVERY_BUNDLE: Path | None = None
FLASH_TIMEOUT_SECONDS = 240.0
READ_TIMEOUT_SECONDS = 60.0
TERMINATE_GRACE_SECONDS = 2.0
SERIAL_REENUMERATION_DELAY_SECONDS = 0.5
SERIAL_PORT_READY_TIMEOUT_SECONDS = 5.0
SERIAL_PORT_STABLE_SECONDS = 0.5
SERIAL_PORT_POLL_SECONDS = 0.05
HASH_VERIFIED_MARKER = "Hash of data verified."
MAC_PATTERN = re.compile(
    r"(?im)^\s*MAC(?:\s+address)?\s*:\s*"
    r"([0-9a-f]{2}(?::[0-9a-f]{2}){5})\s*$"
)
EXPECTED_WRITE_FLASH_ARGS = (
    "--flash-mode",
    "dio",
    "--flash-size",
    "16MB",
    "--flash-freq",
    "80m",
)


class ProvisionError(RuntimeError):
    """A preflight or deterministic provisioning failure."""


class OutcomeUnknown(ProvisionError):
    """A mutating command started but did not produce a trustworthy result."""


@dataclass(frozen=True)
class Partition:
    name: str
    type: int
    subtype: int
    offset: int
    size: int
    flags: int

    @property
    def end(self) -> int:
        return self.offset + self.size


@dataclass(frozen=True)
class FlashImage:
    offset: int
    path: Path
    manifest_name: str
    role: str

    @property
    def end(self) -> int:
        return self.offset + self.path.stat().st_size


@dataclass(frozen=True)
class BuildPlan:
    application_build_dir: Path
    recovery_bundle_dir: Path
    application_manifest: dict[str, Any]
    recovery_bundle_manifest: dict[str, Any]
    recovery_version: str
    chip: str
    write_flash_args: tuple[str, ...]
    use_stub: bool
    partitions: tuple[Partition, ...]
    images: tuple[FlashImage, ...]
    gateway_ota_application: FlashImage
    nvs: Partition
    otadata: Partition
    factory: Partition
    ota0: Partition
    coredump: Partition
    sysmeta: Partition


@dataclass
class _ProvisionState:
    mutation_started: bool = False


def _integer(value: object, description: str) -> int:
    if isinstance(value, int):
        result = value
    elif isinstance(value, str):
        try:
            result = int(value, 0)
        except ValueError as error:
            raise ProvisionError(f"invalid {description}: {value!r}") from error
    else:
        raise ProvisionError(f"invalid {description}: {value!r}")
    if result < 0:
        raise ProvisionError(f"negative {description}: {result}")
    return result


def _read_json(path: Path) -> dict[str, Any]:
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise ProvisionError(f"cannot read {path}: {error}") from error
    if not isinstance(value, dict):
        raise ProvisionError(f"{path} root must be an object")
    return value


def parse_partition_table(data: bytes) -> tuple[Partition, ...]:
    """Parse ESP-IDF's binary partition table and reject ambiguous layouts."""
    if len(data) % PARTITION_ENTRY.size:
        raise ProvisionError("partition table length is not a multiple of 32 bytes")
    partitions: list[Partition] = []
    digest_source = bytearray()
    seen_md5 = False
    seen_end = False
    for offset in range(0, len(data) - PARTITION_ENTRY.size + 1, PARTITION_ENTRY.size):
        entry = data[offset : offset + PARTITION_ENTRY.size]
        magic = int.from_bytes(entry[:2], "little")
        if magic == 0xFFFF:
            if entry != b"\xff" * PARTITION_ENTRY.size:
                raise ProvisionError(
                    f"partition table has malformed end marker at 0x{offset:x}"
                )
            seen_end = True
            break
        if magic == PARTITION_MD5_MAGIC:
            if seen_md5:
                raise ProvisionError("partition table contains duplicate MD5 records")
            if entry[:16] != PARTITION_MD5_PREFIX:
                raise ProvisionError(
                    f"partition table has malformed MD5 record at 0x{offset:x}"
                )
            expected_digest = hashlib.md5(digest_source).digest()
            if entry[16:] != expected_digest:
                raise ProvisionError(
                    f"partition table MD5 mismatch at 0x{offset:x}: "
                    f"expected {expected_digest.hex()}, found {entry[16:].hex()}"
                )
            seen_md5 = True
            continue
        if seen_md5:
            raise ProvisionError("partition table contains an entry after its MD5 record")
        if magic != PARTITION_MAGIC:
            raise ProvisionError(
                f"partition table has invalid magic 0x{magic:04x} at 0x{offset:x}"
            )
        digest_source.extend(entry)
        _, part_type, subtype, part_offset, size, raw_name, flags = (
            PARTITION_ENTRY.unpack(entry)
        )
        name = raw_name.split(b"\0", 1)[0].decode("utf-8", "strict")
        if not name or not size:
            raise ProvisionError(f"partition table has empty entry at 0x{offset:x}")
        partitions.append(
            Partition(name, part_type, subtype, part_offset, size, flags)
        )
    if not seen_end:
        raise ProvisionError("partition table is missing an end-of-table marker")
    if not partitions:
        raise ProvisionError("partition table contains no entries")

    names: set[str] = set()
    previous: Partition | None = None
    for partition in sorted(partitions, key=lambda item: item.offset):
        if partition.name in names:
            raise ProvisionError(f"duplicate partition label: {partition.name}")
        names.add(partition.name)
        if previous is not None and partition.offset < previous.end:
            raise ProvisionError(
                f"partitions overlap: {previous.name} and {partition.name}"
            )
        previous = partition
    return tuple(partitions)


def read_partition_table(path: Path) -> tuple[Partition, ...]:
    try:
        data = path.read_bytes()
    except OSError as error:
        raise ProvisionError(f"cannot read partition table {path}: {error}") from error
    return parse_partition_table(data)


def is_blank_partition_table(data: bytes) -> bool:
    return (
        len(data) == PARTITION_TABLE_SIZE
        and all(byte == 0xFF for byte in data)
    )


def _require_file_size(path: Path, expected: int, description: str) -> None:
    try:
        actual = path.stat().st_size
    except OSError as error:
        raise ProvisionError(f"cannot inspect {description} {path}: {error}") from error
    if actual != expected:
        raise ProvisionError(
            f"{description} has wrong size: {actual} bytes, expected {expected}"
        )


def _make_private(path: Path) -> None:
    path.chmod(0o600)


def _write_private_text(path: Path, content: str) -> None:
    path.write_text(content, encoding="utf-8")
    _make_private(path)


def _partition(
    partitions: Sequence[Partition],
    *,
    name: str | None = None,
    part_type: int | None = None,
    subtype: int | None = None,
) -> Partition:
    matches = [
        item
        for item in partitions
        if (name is None or item.name == name)
        and (part_type is None or item.type == part_type)
        and (subtype is None or item.subtype == subtype)
    ]
    if len(matches) != 1:
        selector = name or f"type=0x{part_type:02x}/subtype=0x{subtype:02x}"
        raise ProvisionError(
            f"expected exactly one {selector} partition, found {len(matches)}"
        )
    return matches[0]


def _manifest_path(build_dir: Path, value: object, description: str) -> Path:
    if not isinstance(value, str) or not value:
        raise ProvisionError(f"invalid {description}: {value!r}")
    path = (build_dir / value).resolve(strict=False)
    if not path.is_file():
        raise ProvisionError(f"{description} does not exist: {path}")
    return path


def _partition_table_path(build_dir: Path, manifest: dict[str, Any]) -> Path:
    section = manifest.get("partition-table")
    if isinstance(section, dict):
        if _integer(section.get("offset"), "partition-table offset") != PARTITION_TABLE_OFFSET:
            raise ProvisionError("partition table is not staged at 0x8000")
        return _manifest_path(build_dir, section.get("file"), "partition table")

    flash_files = manifest.get("flash_files")
    if not isinstance(flash_files, dict):
        raise ProvisionError("flasher_args.json has no flash_files object")
    for raw_offset, filename in flash_files.items():
        if _integer(raw_offset, "flash offset") == PARTITION_TABLE_OFFSET:
            return _manifest_path(build_dir, filename, "partition table")
    raise ProvisionError("flasher_args.json does not stage a partition table at 0x8000")


def _application_profile(build_dir: Path) -> None:
    cache = build_dir / "CMakeCache.txt"
    try:
        text = cache.read_text(encoding="utf-8", errors="replace")
    except OSError as error:
        raise ProvisionError(
            f"cannot prove MOSAICO_BUILD_PROFILE=application; missing {cache}"
        ) from error
    match = re.search(
        r"^MOSAICO_BUILD_PROFILE:[^=]*=(.+)$", text, re.MULTILINE
    )
    actual = match.group(1).strip().lower() if match else "unresolved"
    if actual != "application":
        raise ProvisionError(
            "application staging input must be a fresh "
            f"MOSAICO_BUILD_PROFILE=application build, found {actual!r}"
        )


def _security_profile(build_dir: Path, description: str) -> tuple[bool, bool]:
    header = build_dir / "config" / "sdkconfig.h"
    try:
        text = header.read_text(encoding="utf-8", errors="replace")
    except OSError as error:
        raise ProvisionError(
            f"cannot verify {description} security profile; missing {header}"
        ) from error
    enabled = set(
        re.findall(r"^#define\s+(CONFIG_[A-Za-z0-9_]+)\s+1$", text, re.MULTILINE)
    )
    return (
        "CONFIG_SECURE_BOOT" in enabled,
        "CONFIG_SECURE_FLASH_ENC_ENABLED" in enabled,
    )


def _manifest_boolean(value: object, description: str) -> bool:
    if isinstance(value, bool):
        return value
    if isinstance(value, str) and value.lower() in {"true", "false"}:
        return value.lower() == "true"
    raise ProvisionError(f"invalid {description}: {value!r}")


def _manifest_image_encrypted(
    manifest: dict[str, Any], section_name: str, description: str
) -> bool:
    section = manifest.get(section_name)
    if not isinstance(section, dict):
        raise ProvisionError(f"{description} manifest has no {section_name} section")
    return _manifest_boolean(
        section.get("encrypted"), f"{description} {section_name} encryption flag"
    )


def _layout_rows(partitions: Sequence[Partition]) -> tuple[tuple[Any, ...], ...]:
    return tuple(
        (part.name, part.type, part.subtype, part.offset, part.size, part.flags)
        for part in partitions
    )


def _is_valid_target_layout(partitions: Sequence[Partition]) -> bool:
    if any(part.flags != 0 for part in partitions):
        return False
    prefix = tuple((*entry, 0) for entry in TARGET_LAYOUT[:6])
    rows = _layout_rows(partitions)
    if len(rows) < len(prefix) + 4 or rows[: len(prefix)] != prefix:
        return False
    cursor = 0x210000
    seen: dict[str, Partition] = {}
    for part in partitions[len(prefix) :]:
        align = 0x10000 if part.type == APP_TYPE else 0x1000
        if (
            part.size <= 0
            or part.offset < cursor
            or part.offset % align != 0
            or part.size % align != 0
            or part.end > 0x1000000
        ):
            return False
        cursor = part.end
        seen[part.name] = part
    required = {
        "main_app": (APP_TYPE, APP_OTA0_SUBTYPE),
        "model": (DATA_TYPE, DATA_SPIFFS_SUBTYPE),
        "font": (DATA_TYPE, DATA_FONT_SUBTYPE),
        "product_assets": (DATA_TYPE, DATA_SPIFFS_SUBTYPE),
    }
    for name, expected_kind in required.items():
        part = seen.get(name)
        if part is None or (part.type, part.subtype) != expected_kind:
            return False
    return seen["main_app"].offset == 0x210000


def _validate_target_layout(
    partitions: Sequence[Partition],
    description: str,
) -> None:
    if _is_valid_target_layout(partitions):
        return
    actual = _layout_rows(partitions)
    expected = tuple((*entry, 0) for entry in TARGET_LAYOUT)
    raise ProvisionError(
        f"{description} does not match the mosaico-retained-test-2m-v2 "
        f"geometry, order, and zero flags: expected={expected!r}; "
        f"actual={actual!r}"
    )


def _live_nvs_partition(partitions: Sequence[Partition]) -> Partition:
    """Return the live runtime NVS partition, including on a foreign layout.

    A foreign layout may carry several NVS-subtype partitions (for example a
    factory-data store), so the one named ``nvs`` wins. A layout that renamed
    its only NVS partition is still found by subtype.
    """

    sysmeta = RECOVERY_PREFIX[2]
    candidates = [
        part
        for part in partitions
        if part.type == DATA_TYPE and part.subtype == DATA_NVS_SUBTYPE
        # The Recovery's own store is never the application NVS.
        and (part.name, part.offset, part.size)
        != (sysmeta[0], sysmeta[3], sysmeta[4])
    ]
    named = [part for part in candidates if part.name == "nvs"]
    if len(named) == 1:
        return named[0]
    if len(candidates) == 1:
        return candidates[0]
    raise ProvisionError(
        "live partition table has no unambiguous NVS partition "
        f"({len(candidates)} NVS-subtype entries, {len(named)} named 'nvs')"
    )


def _has_recovery_prefix(
    partitions: Sequence[Partition],
    entries: Sequence[tuple[Any, ...]] = RECOVERY_PREFIX,
) -> bool:
    prefix = tuple((*entry, 0) for entry in entries)
    return _layout_rows(partitions)[: len(prefix)] == prefix


def _live_layout_name(partitions: Sequence[Partition]) -> str:
    rows = _layout_rows(partitions)
    if rows in (tuple((*entry, 0) for entry in TARGET_LAYOUT),
                tuple((*entry, 0) for entry in FRAMEWORK_2M_OTA0_LABEL_LAYOUT),
                tuple((*entry, 0) for entry in FRAMEWORK_2M_WIDE_MODEL_LAYOUT)):
        return "framework-2m"
    if _has_recovery_prefix(partitions):
        # Any esp-mosaico-utils application layout (vibe projects, other
        # products): the Recovery prefix and its sysmeta/nvs are reusable.
        return "recovery-2m-compatible"
    if (_has_recovery_prefix(partitions, RECOVERY_2M_V1_PREFIX)
            and all(part.flags == 0 for part in partitions)):
        return "recovery-2m-v1"
    if rows == tuple((*entry, 0) for entry in FRAMEWORK_1M_LAYOUT):
        return "framework-1m"
    if rows == tuple((*entry, 0) for entry in LEGACY_LAYOUT):
        return "legacy-single-factory"
    raise ProvisionError(
        "live partition table is none of the known layouts (framework 1m-v1, "
        "legacy single-factory, or an esp-mosaico-utils retained 2m layout); entry "
        "order and zero flags are required"
    )


def _manifest_flash_data(
    build_dir: Path,
    manifest: dict[str, Any],
) -> tuple[str, bool, tuple[str, ...], dict[int, tuple[str, Path]]]:
    extra = manifest.get("extra_esptool_args")
    if not isinstance(extra, dict):
        raise ProvisionError("flasher_args.json has invalid extra_esptool_args")
    chip = extra.get("chip")
    if not isinstance(chip, str) or not chip:
        raise ProvisionError("flasher_args.json does not identify the target chip")
    stub = extra.get("stub", True)
    use_stub = not (
        stub is False or (isinstance(stub, str) and stub.lower() == "false")
    )
    write_args = manifest.get("write_flash_args")
    if not isinstance(write_args, list) or not all(
        isinstance(value, str) for value in write_args
    ):
        raise ProvisionError("flasher_args.json has invalid write_flash_args")
    if any("erase" in value.lower() for value in write_args):
        raise ProvisionError("write_flash_args contains an erase operation")
    if tuple(write_args) != EXPECTED_WRITE_FLASH_ARGS:
        raise ProvisionError(
            "write_flash_args must exactly match the reviewed ESP32-S31 "
            f"profile {EXPECTED_WRITE_FLASH_ARGS!r}; found {tuple(write_args)!r}"
        )
    flash_files = manifest.get("flash_files")
    if not isinstance(flash_files, dict) or not flash_files:
        raise ProvisionError("flasher_args.json has no flash_files")
    files: dict[int, tuple[str, Path]] = {}
    for raw_offset, filename in flash_files.items():
        offset = _integer(raw_offset, "flash offset")
        if offset in files:
            raise ProvisionError(f"duplicate flash offset 0x{offset:x}")
        files[offset] = (
            str(filename),
            _manifest_path(build_dir, filename, "flash image"),
        )
    return chip, use_stub, tuple(write_args), files


def _manifest_app(
    build_dir: Path,
    manifest: dict[str, Any],
    description: str,
) -> tuple[int, Path]:
    app = manifest.get("app")
    if not isinstance(app, dict):
        raise ProvisionError(f"{description} flasher_args.json has no app section")
    return (
        _integer(app.get("offset"), f"{description} app offset"),
        _manifest_path(build_dir, app.get("file"), f"{description} application"),
    )


def _ranges_overlap(
    left_offset: int,
    left_end: int,
    right_offset: int,
    right_end: int,
) -> bool:
    return left_offset < right_end and right_offset < left_end


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _load_recovery_bundle(
    bundle_dir: Path,
) -> tuple[dict[str, Any], str, dict[str, Path]]:
    """Validate the reviewed Recovery bundle against its own manifest."""

    manifest = _read_json(bundle_dir / "manifest.json")
    if manifest.get("schema_version") not in (2, 3) or manifest.get("profile") != "recovery":
        raise ProvisionError("recovery bundle manifest must be a schema 2 or 3 recovery bundle")
    if manifest.get("target") != "esp32s31":
        raise ProvisionError(
            f"recovery bundle targets {manifest.get('target')!r}, not esp32s31"
        )
    security = manifest.get("security")
    if not isinstance(security, dict) or any(
        _manifest_boolean(security.get(name), f"bundle {name}")
        for name in ("secure_boot", "flash_encryption")
    ):
        raise ProvisionError(
            "secure-boot or flash-encrypted Recovery bundles need a reviewed "
            "production provisioning plan"
        )
    version = manifest.get("version")
    if not isinstance(version, str) or not version:
        raise ProvisionError("recovery bundle manifest has no version")
    images = manifest.get("images")
    if not isinstance(images, dict):
        raise ProvisionError("recovery bundle manifest has no images")
    paths: dict[str, Path] = {}
    for key, (_role, offset) in RECOVERY_BUNDLE_IMAGES.items():
        entry = images.get(key)
        if not isinstance(entry, dict):
            raise ProvisionError(f"recovery bundle has no {key} image")
        if _integer(entry.get("offset"), f"bundle {key} offset") != offset:
            raise ProvisionError(
                f"recovery bundle {key} must be at 0x{offset:x}"
            )
        path = _manifest_path(bundle_dir, entry.get("file"), f"bundle {key}")
        size = _integer(entry.get("size"), f"bundle {key} size")
        if path.stat().st_size != size:
            raise ProvisionError(
                f"recovery bundle {key} is {path.stat().st_size} bytes, "
                f"manifest says {size}"
            )
        expected = entry.get("sha256")
        if not isinstance(expected, str) or _sha256_file(path) != expected.lower():
            raise ProvisionError(
                f"recovery bundle {key} does not match its manifest SHA-256"
            )
        paths[key] = path
    return manifest, version, paths


def _idf_commit(describe: str) -> str | None:
    """Read tagged or bare shallow-checkout `git describe` commit metadata."""

    if re.fullmatch(r"[0-9a-f]{7,40}", describe):
        return describe
    match = IDF_DESCRIBE_COMMIT.search(describe)
    return match.group(1) if match else None


def application_idf_version(image: Path) -> str:
    """Read the ESP-IDF version recorded in an application image."""

    data = image.read_bytes()[:APP_DESC_IDF_VER.stop]
    if (len(data) < APP_DESC_IDF_VER.stop
            or struct.unpack_from("<I", data, APP_DESC_OFFSET)[0] != APP_DESC_MAGIC):
        raise ProvisionError(f"application image has no ESP app description: {image}")
    return data[APP_DESC_IDF_VER].split(b"\0", 1)[0].decode("ascii", "replace")


def require_pinned_idf(application: str, pinned: str = ESP_IDF_MASTER_COMMIT) -> None:
    """The application must be built with the framework's pinned ESP-IDF.

    board_supply.c follows that ESP-IDF's S31 supply and restart code, and a
    board is verified with it. The Recovery's own ESP-IDF is not compared
    (docs/DEVELOPMENT.md, "Toolchain"). `git describe` prefixes differ between
    checkouts with different tags, so only the commits are compared.
    """

    app_commit = _idf_commit(application)
    if app_commit is None:
        raise ProvisionError(
            f"cannot read the application's ESP-IDF commit: {application!r}"
        )
    if not pinned.startswith(app_commit):
        raise ProvisionError(
            f"application was built with ESP-IDF {application}, but the framework "
            f"is pinned to {pinned}; build with the pinned ESP-IDF "
            f"(tools/setup_pinned_idf.py --commit {pinned})"
        )


def resolve_recovery_bundle_dir(
    bundle_dir: Path | None = None,
    *,
    recovery_version: str | None = None,
    recovery_api_urls: Sequence[str] | None = None,
    offline: bool = False,
) -> Path:
    """Resolve a reviewed Vibe Mode Recovery bundle directory.

    Explicit ``bundle_dir`` or ``MOSAICO_RECOVERY_DIR`` is used directly.
    Otherwise delegates to ``esp-mosaico-utils``' multi-source Recovery feed
    (``mosaico_cli.recovery_feed.resolve_reviewed_bundle``), which verifies and
    caches reviewed Vibe Mode releases under ``~/.espressif/esp-mosaico/``.
    """

    if bundle_dir is not None:
        return bundle_dir.expanduser().resolve()
    env_dir = os.environ.get("MOSAICO_RECOVERY_DIR")
    if env_dir:
        return Path(env_dir).expanduser().resolve()

    tools_py = str(TOOLS_PY_ROOT)
    inserted = False
    if tools_py not in sys.path:
        sys.path.insert(0, tools_py)
        inserted = True
    try:
        from mosaico_cli.errors import MosaicoError
        from mosaico_cli.recovery_feed import resolve_reviewed_bundle
    except ImportError as error:
        raise ProvisionError(
            "esp-mosaico-utils recovery_feed is unavailable; run "
            "`git submodule update --init --recursive` or pass --recovery-bundle PATH"
        ) from error
    finally:
        if inserted and tools_py in sys.path:
            sys.path.remove(tools_py)

    try:
        resolved_dir, _manifest = resolve_reviewed_bundle(
            "esp32s31",
            version=recovery_version,
            api_urls=recovery_api_urls,
            offline=offline,
        )
    except MosaicoError as error:
        raise ProvisionError(str(error)) from error
    return resolved_dir.expanduser().resolve()


def load_build_plan(
    application_build_dir: Path,
    recovery_bundle_dir: Path | None = DEFAULT_RECOVERY_BUNDLE,
    *,
    recovery_version: str | None = None,
    recovery_api_urls: Sequence[str] | None = None,
    offline: bool = False,
) -> BuildPlan:
    application_build_dir = application_build_dir.expanduser().resolve()
    recovery_bundle_dir = resolve_recovery_bundle_dir(
        recovery_bundle_dir,
        recovery_version=recovery_version,
        recovery_api_urls=recovery_api_urls,
        offline=offline,
    )
    _application_profile(application_build_dir)
    bundle_manifest, recovery_version, bundle_paths = _load_recovery_bundle(
        recovery_bundle_dir
    )

    application_manifest = _read_json(
        application_build_dir / "flasher_args.json"
    )
    table_path = _partition_table_path(
        application_build_dir, application_manifest
    )
    partitions = read_partition_table(table_path)
    _validate_target_layout(partitions, "application partition table")

    # The Recovery prefix must be byte-identical, not merely equivalent.
    entry_bytes = PARTITION_ENTRY.size * len(RECOVERY_PREFIX)
    bundle_table = bundle_paths["partition_table"].read_bytes()
    if table_path.read_bytes()[:entry_bytes] != bundle_table[:entry_bytes]:
        raise ProvisionError(
            "application partition table does not start with the Recovery "
            "bundle's five fixed entries"
        )

    nvs = _partition(partitions, name="nvs")
    otadata = _partition(partitions, name="otadata")
    factory = _partition(partitions, name="vibe_mode")
    ota0 = _partition(partitions, name="main_app")
    coredump = _partition(partitions, name="coredump")
    sysmeta = _partition(partitions, name="sysmeta")

    app_chip, use_stub, write_args, app_files = _manifest_flash_data(
        application_build_dir, application_manifest
    )
    if app_chip != "esp32s31":
        raise ProvisionError(
            f"migrate_to_utils_recovery supports only esp32s31, found {app_chip!r}"
        )
    if any(_security_profile(application_build_dir, "application")):
        raise ProvisionError(
            "migrate_to_utils_recovery does not write production secure-boot or "
            "flash-encrypted artifacts; use a reviewed signed/encrypted "
            "provisioning plan that matches device eFuses"
        )
    if _manifest_image_encrypted(application_manifest, "app", "application"):
        raise ProvisionError(
            "encrypted build images require a reviewed production provisioning plan"
        )
    normal_offset, normal_path = _manifest_app(
        application_build_dir, application_manifest, "application"
    )
    if normal_offset != ota0.offset:
        raise ProvisionError(
            "application flasher manifest must report IDF's default ota_0 "
            f"offset 0x{ota0.offset:x}, found 0x{normal_offset:x}"
        )
    if normal_path.stat().st_size == 0:
        raise ProvisionError(f"normal application image is empty: {normal_path}")
    if normal_path.read_bytes()[:1] != ESP_IMAGE_MAGIC:
        raise ProvisionError(
            f"normal application is not an ESP image: {normal_path}"
        )
    if normal_path.stat().st_size > ota0.size:
        raise ProvisionError(
            f"normal application exceeds ota_0 partition: "
            f"{normal_path.stat().st_size} > {ota0.size}"
        )
    app_idf = application_idf_version(normal_path)
    require_pinned_idf(app_idf)
    # IDF maps its default app to ota_0. Never stage that mapping here.
    # The binary installs through `mosaico.py iris app-update` into main_app.

    images: list[FlashImage] = []
    for key, (role, offset) in RECOVERY_BUNDLE_IMAGES.items():
        if role is None:
            continue
        path = bundle_paths[key]
        if path.read_bytes()[:1] != ESP_IMAGE_MAGIC and role != "otadata":
            raise ProvisionError(f"recovery bundle {key} is not an ESP image")
        images.append(FlashImage(offset, path, path.name, role))
    images.append(
        FlashImage(
            PARTITION_TABLE_OFFSET,
            table_path,
            app_files.get(PARTITION_TABLE_OFFSET, (table_path.name,))[0],
            "partition-table",
        )
    )
    for label in sorted(REQUIRED_RESOURCE_LABELS | OPTIONAL_RESOURCE_LABELS):
        partition = _partition(partitions, name=label)
        staged = app_files.get(partition.offset)
        if staged is None:
            if label in REQUIRED_RESOURCE_LABELS:
                raise ProvisionError(
                    f"application build does not stage required {label} resource image"
                )
            continue
        filename, path = staged
        images.append(
            FlashImage(partition.offset, path, filename, f"resource:{label}")
        )

    allowed_regions = {
        "bootloader": (BOOTLOADER_OFFSET, PARTITION_TABLE_OFFSET),
        "partition-table": (
            PARTITION_TABLE_OFFSET,
            PARTITION_TABLE_OFFSET + PARTITION_TABLE_SIZE,
        ),
        "otadata": (otadata.offset, otadata.end),
        "factory-recovery": (factory.offset, factory.end),
        **{
            f"resource:{label}": (
                _partition(partitions, name=label).offset,
                _partition(partitions, name=label).end,
            )
            for label in REQUIRED_RESOURCE_LABELS | OPTIONAL_RESOURCE_LABELS
        },
    }
    for image in images:
        image_size = image.path.stat().st_size
        if image_size == 0:
            raise ProvisionError(f"{image.role} image is empty: {image.path}")
        allowed = allowed_regions.get(image.role)
        if allowed is None:
            raise ProvisionError(f"unreviewed staged image role: {image.role}")
        allowed_offset, allowed_end = allowed
        if image.offset != allowed_offset or image.end > allowed_end:
            raise ProvisionError(
                f"{image.role} image must stay within its reviewed region "
                f"0x{allowed_offset:x}-0x{allowed_end:x}"
            )
        for protected in (nvs, sysmeta, ota0, coredump):
            if _ranges_overlap(image.offset, image.end,
                               protected.offset, protected.end):
                raise ProvisionError(
                    f"{image.role} image overlaps {protected.name}"
                )
    for index, left in enumerate(images):
        for right in images[index + 1 :]:
            if _ranges_overlap(left.offset, left.end, right.offset, right.end):
                raise ProvisionError(
                    f"staged images overlap: {left.role} and {right.role}"
                )

    # Write the Recovery before the partition table so an interrupted write
    # is less likely to leave the new table without its bootable Recovery.
    # The bootloader update remains a non-atomic first-provision risk.
    ordered_images = tuple(
        sorted(
            images,
            key=lambda image: (
                PROVISION_ROLE_PRIORITY.get(image.role, 15),
                image.offset,
            ),
        )
    )

    return BuildPlan(
        application_build_dir=application_build_dir,
        recovery_bundle_dir=recovery_bundle_dir,
        application_manifest=application_manifest,
        recovery_bundle_manifest=bundle_manifest,
        recovery_version=recovery_version,
        chip=app_chip,
        write_flash_args=write_args,
        use_stub=use_stub,
        partitions=partitions,
        images=ordered_images,
        gateway_ota_application=FlashImage(
            ota0.offset,
            normal_path,
            normal_path.name,
            "gateway-ota-application",
        ),
        nvs=nvs,
        otadata=otadata,
        factory=factory,
        ota0=ota0,
        coredump=coredump,
        sysmeta=sysmeta,
    )


def build_write_command(
    plan: BuildPlan,
    port: str,
    *,
    extra_images: Sequence[FlashImage] = (),
    before: str = "no-reset",
    after: str = "hard-reset",
) -> list[str]:
    command = [
        sys.executable,
        "-m",
        "esptool",
        "--chip",
        plan.chip,
        "--port",
        port,
        "--before",
        before,
        "--after",
        after,
    ]
    if not plan.use_stub:
        command.append("--no-stub")
    command.extend(["write-flash", *plan.write_flash_args])
    images = sorted(
        (*plan.images, *extra_images),
        key=lambda image: (PROVISION_ROLE_PRIORITY.get(image.role, 15),
                           image.offset),
    )
    for image in images:
        command.extend([f"0x{image.offset:x}", str(image.path)])
    return command


def build_erase_region_command(
    plan: BuildPlan,
    port: str,
    offset: int,
    size: int,
) -> list[str]:
    command = [
        sys.executable,
        "-m",
        "esptool",
        "--chip",
        plan.chip,
        "--port",
        port,
        "--before",
        "no-reset",
        "--after",
        "no-reset",
    ]
    if not plan.use_stub:
        command.append("--no-stub")
    command.extend(
        [
            "erase-region",
            f"0x{offset:x}",
            f"0x{size:x}",
        ]
    )
    return command


def erase_regions_for(
    layout_name: str | None,
    plan: BuildPlan,
    live_nvs: Partition | None = None,
) -> tuple[tuple[int, int], ...]:
    """Return the (offset, size) ranges to erase before writing.

    A layout with the current or previous retained 2m prefix keeps its sysmeta
    (Recovery Wi-Fi, crash records); only otadata is cleared so the next boot
    enters the Recovery. Its nvs survives only where this framework's table
    puts it: anywhere else the new nvs range holds foreign bytes, and the
    Recovery aborts when nvs_flash_init() fails. Every other source leaves
    such bytes in the whole Recovery prefix and the new nvs.
    """

    otadata = (plan.otadata.offset, plan.otadata.size)
    if layout_name == "framework-2m":
        return (otadata,)
    if layout_name in {"recovery-2m-compatible", "recovery-2m-v1"}:
        target_nvs = (plan.nvs.offset, plan.nvs.size)
        if live_nvs is not None and (live_nvs.offset, live_nvs.size) == target_nvs:
            return (otadata,)
        return (otadata, target_nvs)
    return STALE_REGIONS


def _esptool_read_command(
    *,
    chip: str,
    port: str,
    offset: int,
    size: int,
    output: Path,
    before: str,
    after: str,
    use_stub: bool,
) -> list[str]:
    command = [
        sys.executable,
        "-m",
        "esptool",
        "--chip",
        chip,
        "--port",
        port,
        "--before",
        before,
        "--after",
        after,
    ]
    if not use_stub:
        command.append("--no-stub")
    command.extend(
        ["read-flash", f"0x{offset:x}", f"0x{size:x}", str(output)]
    )
    return command


def _flash_read_timeout(size: int, *, use_stub: bool) -> float:
    # S31 ROM USB reads can sustain only about 1 KiB/s without a flasher stub.
    # Keep identity/small reads bounded while allowing a complete NVS backup.
    if use_stub:
        return READ_TIMEOUT_SECONDS
    return max(READ_TIMEOUT_SECONDS, 30.0 + size / 768.0)


def _esptool_read_mac_command(
    *, chip: str, port: str, before: str, after: str, use_stub: bool
) -> list[str]:
    command = [
        sys.executable,
        "-m",
        "esptool",
        "--chip",
        chip,
        "--port",
        port,
        "--before",
        before,
        "--after",
        after,
    ]
    if not use_stub:
        command.append("--no-stub")
    command.append("read-mac")
    return command


def _normalize_mac(value: str) -> str:
    normalized = value.strip().lower()
    if not re.fullmatch(r"[0-9a-f]{2}(?::[0-9a-f]{2}){5}", normalized):
        raise ProvisionError(f"invalid expected device MAC: {value!r}")
    return normalized


def _read_device_mac(
    plan: BuildPlan,
    *,
    port: str,
    before: str,
    log_path: Path,
) -> str:
    result = _bounded_command(
        _esptool_read_mac_command(
            chip=plan.chip,
            port=port,
            before=before,
            after="no-reset",
            use_stub=plan.use_stub,
        ),
        log_path=log_path,
        timeout_seconds=READ_TIMEOUT_SECONDS,
        mutation=False,
    )
    matches = {match.lower() for match in MAC_PATTERN.findall(result.stdout)}
    if len(matches) != 1:
        raise ProvisionError(
            f"cannot resolve exactly one device MAC; evidence: {log_path}"
        )
    return matches.pop()


def _require_device_mac(
    plan: BuildPlan,
    *,
    port: str,
    expected_mac: str,
    log_path: Path,
) -> None:
    actual = _read_device_mac(
        plan, port=port, before="no-reset", log_path=log_path
    )
    if actual != expected_mac:
        raise ProvisionError(
            f"device MAC changed on {port}: expected {expected_mac}, found {actual}"
        )


def _no_reset_serial_port(command: Sequence[str]) -> str | None:
    try:
        port_index = command.index("--port")
        after_index = command.index("--after")
    except ValueError:
        return None
    valid = (
        port_index + 1 < len(command)
        and after_index + 1 < len(command)
        and os.path.isabs(command[port_index + 1])
        and command[after_index + 1] == "no-reset"
    )
    return command[port_index + 1] if valid else None


def _wait_for_no_reset_serial_port(
    command: Sequence[str],
    *,
    delay_seconds: float = SERIAL_REENUMERATION_DELAY_SECONDS,
    timeout_seconds: float = SERIAL_PORT_READY_TIMEOUT_SECONDS,
    stable_seconds: float = SERIAL_PORT_STABLE_SECONDS,
    poll_seconds: float = SERIAL_PORT_POLL_SECONDS,
) -> None:
    port = _no_reset_serial_port(command)
    if port is None:
        return

    # ESP32-S31 native USB can disappear shortly after esptool closes the
    # descriptor, so allow that delayed transition before checking stability.
    time.sleep(delay_seconds)
    deadline = time.monotonic() + timeout_seconds
    stable_since: float | None = None
    while True:
        now = time.monotonic()
        if Path(port).exists():
            if stable_since is None:
                stable_since = now
            elif now - stable_since >= stable_seconds:
                return
        else:
            stable_since = None
        if now >= deadline:
            raise ProvisionError(
                f"serial port did not re-enumerate stably within "
                f"{timeout_seconds:g}s: {port}"
            )
        time.sleep(min(poll_seconds, max(0.0, deadline - now)))


def _bounded_command(
    command: Sequence[str],
    *,
    log_path: Path,
    timeout_seconds: float,
    mutation: bool,
) -> subprocess.CompletedProcess[str]:
    try:
        process = subprocess.Popen(
            list(command),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            start_new_session=True,
        )
    except OSError as error:
        raise ProvisionError(f"cannot start {command[0]}: {error}") from error
    try:
        output, _ = process.communicate(timeout=timeout_seconds)
    except (subprocess.TimeoutExpired, KeyboardInterrupt) as error:
        try:
            os.killpg(process.pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        try:
            output, _ = process.communicate(timeout=TERMINATE_GRACE_SECONDS)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            output, _ = process.communicate()
        _write_private_text(log_path, output or "")
        interrupted = isinstance(error, KeyboardInterrupt)
        message = (
            f"command {'was interrupted' if interrupted else 'timed out'}; "
            f"evidence: {log_path}. "
            "Do not replay it until live state is queried."
        )
        if mutation:
            raise OutcomeUnknown("outcome_unknown: " + message) from error
        if interrupted:
            # Preserve the asynchronous-interruption signal so provision()
            # can classify it against the whole-plan mutation fence. A read
            # command can run after an erase has already changed the device.
            raise KeyboardInterrupt(message) from error
        raise ProvisionError(message) from error

    _write_private_text(log_path, output or "")
    completed = subprocess.CompletedProcess(
        list(command), process.returncode, output or "", ""
    )
    if completed.returncode:
        tail = "\n".join(completed.stdout.splitlines()[-8:])
        message = f"command failed ({completed.returncode}); evidence: {log_path}"
        if tail:
            message += f"\n{tail}"
        if mutation:
            raise OutcomeUnknown(
                "outcome_unknown: " + message
                + "\nDo not replay it until live state is queried."
            )
        raise ProvisionError(message)
    _wait_for_no_reset_serial_port(command)
    return completed


def _plan_summary(plan: BuildPlan) -> dict[str, Any]:
    return {
        "schema_version": 2,
        "application_build_dir": str(plan.application_build_dir),
        "recovery_bundle_dir": str(plan.recovery_bundle_dir),
        "recovery_version": plan.recovery_version,
        "layout_id": "mosaico-retained-test-2m-v2",
        "chip": plan.chip,
        "layout": {
            partition.name: {"offset": partition.offset, "size": partition.size}
            for partition in plan.partitions
        },
        "images": [
            {
                "offset": image.offset,
                "size": image.path.stat().st_size,
                "path": str(image.path),
                "role": image.role,
            }
            for image in plan.images
        ],
        "gateway_ota_application": {
            "path": str(plan.gateway_ota_application.path),
            "size": plan.gateway_ota_application.path.stat().st_size,
            "target": {
                "label": plan.ota0.name,
                "offset": plan.ota0.offset,
                "size": plan.ota0.size,
            },
            "staged_by_provision": False,
            "install_with": "python3 mosaico.py iris app-update",
        },
        "stale_regions_erased_unless_2m_source": [
            {"offset": offset, "size": size} for offset, size in STALE_REGIONS
        ],
        "operation_order": [
            "bind-port-to-device-mac-and-back-up-live-layout-nvs-otadata",
            "erase-stale-regions-without-reset",
            "write-recovery-resources-nvs-then-partition-table-last",
            "hard-reset-into-recovery-after-verified-write",
        ],
        "whole_flash_erase": False,
    }


def _default_evidence_dir() -> Path:
    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    root = Path(__file__).resolve().parents[1]
    return root / ".codex-runs" / "migrate-to-utils-recovery" / f"{stamp}-{os.getpid()}"


def _provision_impl(
    plan: BuildPlan,
    *,
    port: str,
    evidence_dir: Path,
    timeout_seconds: float,
    allow_blank_device: bool,
    allow_layout_migration: bool,
    fresh_nvs: bool = False,
    expected_mac: str | None = None,
    state: _ProvisionState,
) -> None:
    evidence_dir.mkdir(parents=True, exist_ok=False)
    evidence_dir.chmod(0o700)
    summary = _plan_summary(plan)
    _write_private_text(
        evidence_dir / "plan.json", json.dumps(summary, indent=2) + "\n"
    )

    device_mac = _read_device_mac(
        plan,
        port=port,
        before="no-reset",
        log_path=evidence_dir / "read-device-mac-initial.log",
    )
    if expected_mac is not None and device_mac != _normalize_mac(expected_mac):
        raise ProvisionError(
            f"device MAC on {port} is {device_mac}, not expected "
            f"{_normalize_mac(expected_mac)}"
        )

    live_table_path = evidence_dir / "partition-table-before.bin"
    _bounded_command(
        _esptool_read_command(
            chip=plan.chip,
            port=port,
            offset=PARTITION_TABLE_OFFSET,
            size=PARTITION_TABLE_SIZE,
            output=live_table_path,
            before="no-reset",
            after="no-reset",
            use_stub=plan.use_stub,
        ),
        log_path=evidence_dir / "read-partition-table.log",
        timeout_seconds=_flash_read_timeout(PARTITION_TABLE_SIZE, use_stub=plan.use_stub),
        mutation=False,
    )
    _require_file_size(
        live_table_path, PARTITION_TABLE_SIZE, "live partition-table backup"
    )
    _make_private(live_table_path)
    live_table_data = live_table_path.read_bytes()
    blank_device = is_blank_partition_table(live_table_data)
    if blank_device and not allow_blank_device:
        raise ProvisionError(
            "device partition table is blank; rerun only after verifying the "
            "target and adding --allow-blank-device"
        )

    layout_name: str | None = None
    live_nvs: Partition | None = None
    nvs_backup: Path | None = None
    if not blank_device:
        live_partitions = parse_partition_table(live_table_data)
        try:
            layout_name = _live_layout_name(live_partitions)
        except ProvisionError:
            if not allow_layout_migration:
                raise
            layout_name = "foreign"
        if layout_name == "recovery-2m-v1" and not allow_layout_migration:
            raise ProvisionError(
                "Recovery 2m-v1 (factory) to 2m-v2 (vibe_mode/test) requires "
                "--allow-layout-migration after verifying the device and "
                "the Recovery boot-contract change"
            )
        try:
            live_nvs = _live_nvs_partition(live_partitions)
        except ProvisionError:
            if layout_name not in {
                "foreign", "recovery-2m-compatible", "recovery-2m-v1"
            }:
                raise
            live_nvs = None  # no usable application NVS: start fresh
        if live_nvs is not None:
            nvs_backup = evidence_dir / "nvs-before.bin"
            _bounded_command(
                _esptool_read_command(
                    chip=plan.chip,
                    port=port,
                    offset=live_nvs.offset,
                    size=live_nvs.size,
                    output=nvs_backup,
                    before="no-reset",
                    after="no-reset",
                    use_stub=plan.use_stub,
                ),
                log_path=evidence_dir / "read-nvs.log",
                timeout_seconds=_flash_read_timeout(live_nvs.size, use_stub=plan.use_stub),
                mutation=False,
            )
            _require_file_size(nvs_backup, live_nvs.size, "live NVS backup")
            _make_private(nvs_backup)

        live_otadata = [
            partition
            for partition in live_partitions
            if partition.type == DATA_TYPE
            and partition.subtype == DATA_OTADATA_SUBTYPE
        ]
        if len(live_otadata) == 1:
            _bounded_command(
                _esptool_read_command(
                    chip=plan.chip,
                    port=port,
                    offset=live_otadata[0].offset,
                    size=live_otadata[0].size,
                    output=evidence_dir / "otadata-before.bin",
                    before="no-reset",
                    after="no-reset",
                    use_stub=plan.use_stub,
                ),
                log_path=evidence_dir / "read-otadata.log",
                timeout_seconds=_flash_read_timeout(live_otadata[0].size, use_stub=plan.use_stub),
                mutation=False,
            )
            _require_file_size(
                evidence_dir / "otadata-before.bin",
                live_otadata[0].size,
                "live otadata backup",
            )
            _make_private(evidence_dir / "otadata-before.bin")
        elif len(live_otadata) > 1:
            raise ProvisionError("live partition table has ambiguous otadata entries")

    erase_regions = erase_regions_for(layout_name, plan, live_nvs)
    # Carry settings and Wi-Fi credentials over when the NVS has to move.
    # NVS pages do not encode their Flash offset, so the old image is valid
    # at the start of the new partition when it fits.
    extra_images: list[FlashImage] = []
    moves_nvs = (erase_regions == STALE_REGIONS
                 or (plan.nvs.offset, plan.nvs.size) in erase_regions)
    if (moves_nvs and not fresh_nvs and nvs_backup is not None
            and nvs_backup.stat().st_size <= plan.nvs.size
            and set(nvs_backup.read_bytes()) != {0xFF}):
        extra_images.append(
            FlashImage(plan.nvs.offset, nvs_backup, nvs_backup.name,
                       "nvs-migrated")
        )
    _write_private_text(
        evidence_dir / "device.json",
        json.dumps(
            {
                "port": port,
                "mac": device_mac,
                "live_layout": "blank" if blank_device else layout_name,
                "erase_regions": [
                    {"offset": offset, "size": size}
                    for offset, size in erase_regions
                ],
                "nvs_migrated": bool(extra_images),
            },
            indent=2,
        )
        + "\n",
    )

    # From this point onward, an asynchronous interruption cannot prove
    # whether the device is unchanged. Set the fence before starting esptool
    # so even the tiny launch window fails closed.
    for index, (offset, size) in enumerate(erase_regions):
        _require_device_mac(
            plan,
            port=port,
            expected_mac=device_mac,
            log_path=evidence_dir / f"read-device-mac-before-erase-{index}.log",
        )
        state.mutation_started = True
        _bounded_command(
            build_erase_region_command(plan, port, offset, size),
            log_path=evidence_dir / f"erase-0x{offset:x}.log",
            timeout_seconds=timeout_seconds,
            mutation=True,
        )

    _require_device_mac(
        plan,
        port=port,
        expected_mac=device_mac,
        log_path=evidence_dir / "read-device-mac-before-write.log",
    )
    state.mutation_started = True
    write_result = _bounded_command(
        build_write_command(plan, port, extra_images=extra_images),
        log_path=evidence_dir / "write-staged-images.log",
        timeout_seconds=timeout_seconds,
        mutation=True,
    )
    expected_images = len(plan.images) + len(extra_images)
    if write_result.stdout.count(HASH_VERIFIED_MARKER) < expected_images:
        raise OutcomeUnknown(
            "outcome_unknown: esptool did not verify every staged image; "
            f"evidence: {evidence_dir / 'write-staged-images.log'}. "
            "Do not replay until live state is queried."
        )


def provision(
    plan: BuildPlan,
    *,
    port: str,
    evidence_dir: Path,
    timeout_seconds: float,
    allow_blank_device: bool,
    allow_layout_migration: bool = False,
    fresh_nvs: bool = False,
    expected_mac: str | None = None,
) -> None:
    state = _ProvisionState()
    try:
        _provision_impl(
            plan,
            port=port,
            evidence_dir=evidence_dir,
            timeout_seconds=timeout_seconds,
            allow_blank_device=allow_blank_device,
            allow_layout_migration=allow_layout_migration,
            fresh_nvs=fresh_nvs,
            expected_mac=expected_mac,
            state=state,
        )
    except OutcomeUnknown:
        raise
    except KeyboardInterrupt as error:
        marker = evidence_dir / "interrupted.json"
        marker_written = False
        if evidence_dir.is_dir():
            try:
                _write_private_text(
                    marker,
                    json.dumps(
                        {
                            "outcome": (
                                "unknown"
                                if state.mutation_started
                                else "not-started"
                            ),
                            "mutation_started": state.mutation_started,
                            "replay_allowed": False,
                        },
                        indent=2,
                    )
                    + "\n",
                )
                marker_written = True
            except OSError:
                pass
        evidence = f"; evidence: {marker}" if marker_written else ""
        if state.mutation_started:
            raise OutcomeUnknown(
                "outcome_unknown: provisioning was interrupted after the "
                "mutating phase began"
                f"{evidence}. Do not replay until live state is queried."
            ) from error
        raise ProvisionError(
            "provisioning was interrupted before any mutating command began"
            f"{evidence}"
        ) from error
    except Exception as error:
        if not state.mutation_started:
            raise
        marker = evidence_dir / "failed-after-mutation.json"
        marker_written = False
        if evidence_dir.is_dir():
            try:
                _write_private_text(
                    marker,
                    json.dumps(
                        {
                            "outcome": "unknown",
                            "mutation_started": True,
                            "replay_allowed": False,
                            "reason": "post-mutation-error",
                            "error_type": type(error).__name__,
                        },
                        indent=2,
                    )
                    + "\n",
                )
                marker_written = True
            except OSError:
                pass
        evidence = f"; evidence: {marker}" if marker_written else ""
        raise OutcomeUnknown(
            "outcome_unknown: provisioning failed after the mutating phase "
            f"began{evidence}. Do not replay until live state is queried."
        ) from error


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--application-build", type=Path, default=Path("build"),
                        help="application build directory (default: build)")
    parser.add_argument(
        "--recovery-bundle",
        type=Path,
        default=DEFAULT_RECOVERY_BUNDLE,
        help=(
            "local directory containing a reviewed Vibe Mode Recovery bundle "
            "(default: MOSAICO_RECOVERY_DIR or latest reviewed bundle via "
            "esp-mosaico-utils multi-source Recovery feed)"
        ),
    )
    parser.add_argument(
        "--recovery-version",
        help="optional reviewed Vibe Mode version to fetch or select",
    )
    parser.add_argument(
        "--recovery-api-url",
        action="append",
        help="override Recovery manifest API URLs (repeatable, in priority order)",
    )
    parser.add_argument(
        "--offline",
        action="store_true",
        help="do not contact network APIs; use the newest cached reviewed Vibe Mode bundle",
    )
    parser.add_argument(
        "--check-build",
        action="store_true",
        help="validate and print the migration plan without device I/O",
    )
    parser.add_argument("--port", help="exact ROM download-mode port")
    parser.add_argument(
        "--expected-mac",
        help="optional exact base MAC that must remain bound to the port",
    )
    parser.add_argument("--evidence-dir", type=Path)
    parser.add_argument(
        "--timeout",
        type=float,
        default=FLASH_TIMEOUT_SECONDS,
        help="bounded timeout for each mutating esptool command",
    )
    parser.add_argument(
        "--acknowledge-first-provision",
        action="store_true",
        help="confirm Gateway is stopped and this one-time/last-resort write is intended",
    )
    parser.add_argument(
        "--allow-blank-device",
        action="store_true",
        help="explicitly allow a verified device whose partition-table sector is all 0xff",
    )
    parser.add_argument(
        "--allow-layout-migration",
        action="store_true",
        help=(
            "explicitly allow a retained 2m-v1 factory Recovery transition "
            "or an unrecognized live layout; its NVS is backed up and "
            "carried over when unambiguous"
        ),
    )
    parser.add_argument(
        "--fresh-nvs",
        action="store_true",
        help="start with an empty NVS instead of copying the old one when it moves",
    )
    args = parser.parse_args(argv)

    try:
        plan = load_build_plan(
            args.application_build,
            args.recovery_bundle,
            recovery_version=args.recovery_version,
            recovery_api_urls=args.recovery_api_url,
            offline=args.offline,
        )
        if args.check_build:
            print(json.dumps(_plan_summary(plan), indent=2))
            print("MIGRATION PLAN: OK")
            return 0
        if not args.port:
            raise ProvisionError("--port is required; automatic USB selection is forbidden")
        if not args.acknowledge_first_provision:
            raise ProvisionError(
                "--acknowledge-first-provision is required after stopping "
                "ESP-Iris Gateway and entering ROM download mode"
            )
        if args.timeout <= 0:
            raise ProvisionError("--timeout must be greater than zero")
        evidence_dir = (
            args.evidence_dir.expanduser().resolve()
            if args.evidence_dir
            else _default_evidence_dir()
        )
        provision(
            plan,
            port=args.port,
            evidence_dir=evidence_dir,
            timeout_seconds=args.timeout,
            allow_blank_device=args.allow_blank_device,
            allow_layout_migration=args.allow_layout_migration,
            fresh_nvs=args.fresh_nvs,
            expected_mac=args.expected_mac,
        )
        print("RECOVERY MIGRATION WRITE: COMPLETE; VERIFICATION REQUIRED")
        print(f"evidence: {evidence_dir}")
        device = json.loads(
            (evidence_dir / "device.json").read_text(encoding="utf-8")
        )
        # Wi-Fi credentials and settings live in NVS; say plainly whether
        # they survived so nobody debugs a "lost" Wi-Fi setup later.
        print(
            f"source layout: {device['live_layout']}; application NVS: "
            + ("carried over" if device["nvs_migrated"]
               else "kept in place" if len(device["erase_regions"]) == 1
               else "starts empty")
        )
        print(
            "The board now boots the esp-mosaico-utils Recovery "
            f"{plan.recovery_version}. Verify the same Device ID, a new Boot "
            "ID and Recovery mode, then install the application with "
            "`python3 mosaico.py iris app-update`."
        )
        return 0
    except OutcomeUnknown as error:
        print(f"migrate_to_utils_recovery: {error}", file=sys.stderr)
        return 3
    except (ProvisionError, OSError, UnicodeError) as error:
        print(f"migrate_to_utils_recovery: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
