#!/usr/bin/env python3
"""Stage an ESP-Iris System Update for the esp-mosaico-utils Recovery.

Ported from esp-mosaico-vibe tools/prepare_system_update.py. The fixed
Recovery prefix is read from esp-mosaico-utils' own partitions.csv instead of
being copied, and bundles are kept within the Recovery's component limit.
"""

from __future__ import annotations

import argparse
import csv
import hashlib
import json
import re
import shutil
from pathlib import Path
from typing import NamedTuple

from mosaico_utils_paths import PRODUCT_CONTRACT
from mosaico_wake_model import application_model_seal, model_seal

PARTITION_TABLE_REGION_BYTES = 0x1000
PARTITION_TABLE_OFFSET = 0x8000
APPLICATION_REGION_START = 0x200000
# CONFIG_ESP_IRIS_SYSTEM_UPDATE_MAX_COMPONENTS in the reviewed Recovery.
RECOVERY_MAX_COMPONENTS = 8
RECOVERY_PREFIX = ("otadata", "phy_init", "sysmeta", "vibe_mode", "coredump")
SYSTEM_UPDATE_SCHEMA = "esp-iris-system-update/0.2"


def _load_minimum_recovery_version() -> str:
    contract = json.loads(PRODUCT_CONTRACT.read_text(encoding="utf-8"))
    version = contract.get("minimum_recovery_version")
    if not isinstance(version, str) or not version.strip():
        raise ValueError(
            f"product_contract.json must define a non-empty minimum_recovery_version: {PRODUCT_CONTRACT}"
        )
    return version.strip()


# Follow the pinned esp-mosaico-utils product_contract.json minimum Recovery floor.
MINIMUM_RECOVERY_VERSION = _load_minimum_recovery_version()


class Partition(NamedTuple):
    type: str
    subtype: str
    offset: int
    size: int
    flags: str


def _integer(value: str) -> int:
    value = value.strip()
    if value.upper().endswith("K"):
        return int(value[:-1].strip(), 0) * 1024
    if value.upper().endswith("M"):
        return int(value[:-1].strip(), 0) * 1024 * 1024
    return int(value, 0)


def read_layout(path: Path) -> dict[str, Partition]:
    rows: dict[str, Partition] = {}
    with path.open(encoding="utf-8", newline="") as handle:
        reader = csv.reader(
            line for line in handle if not line.lstrip().startswith("#")
        )
        for row in reader:
            if not row or not row[0].strip():
                continue
            if len(row) < 5:
                raise ValueError(f"invalid partition row: {row!r}")
            name = row[0].strip()
            if name in rows:
                raise ValueError(f"duplicate partition name: {name}")
            rows[name] = Partition(
                row[1].strip().lower(),
                row[2].strip().lower(),
                _integer(row[3]),
                _integer(row[4]),
                row[5].strip().lower() if len(row) > 5 else "",
            )
    return rows


def check_recovery_prefix(layout: dict[str, Partition],
                          recovery_layout: dict[str, Partition]) -> None:
    for name in RECOVERY_PREFIX:
        expected = recovery_layout.get(name)
        if expected is None:
            raise ValueError(f"Recovery table has no {name} partition")
        if layout.get(name) != expected:
            raise ValueError(
                f"unexpected {name} layout: {layout.get(name)!r}, "
                f"Recovery requires {expected!r}"
            )


def _require_image(path: Path, name: str, capacity: int) -> None:
    if not path.is_file() or path.stat().st_size == 0:
        raise ValueError(f"{name} image is missing or empty: {path}")
    if path.stat().st_size > capacity:
        raise ValueError(
            f"{name} image is {path.stat().st_size} bytes, capacity is {capacity}"
        )


def layout_sha256(path: Path) -> str:
    data = path.read_bytes()
    if not data or len(data) > PARTITION_TABLE_REGION_BYTES:
        raise ValueError("partition table must fit its 4 KiB Flash sector")
    return hashlib.sha256(
        data.ljust(PARTITION_TABLE_REGION_BYTES, b"\xff")
    ).hexdigest()


def parse_data(declarations: list[str]) -> dict[str, Path]:
    images: dict[str, Path] = {}
    for declaration in declarations:
        label, separator, image = declaration.partition("=")
        if (not separator or not image
                or not re.fullmatch(r"[A-Za-z0-9_-]{1,16}", label)):
            raise ValueError(
                "data image must be LABEL=IMAGE with a valid partition label"
            )
        if label in images:
            raise ValueError(f"duplicate data image: {label}")
        images[label] = Path(image)
    return images


def check_data_partition(layout: dict[str, Partition], label: str) -> Partition:
    partition = layout.get(label)
    subtype = partition.subtype if partition else ""
    try:
        private_data = int(subtype, 0) in (2, 4)
    except ValueError:
        private_data = subtype in ("nvs", "nvs_keys")
    if (partition is None or partition.type != "data" or partition.flags
            or partition.offset < APPLICATION_REGION_START
            or label in RECOVERY_PREFIX or private_data):
        raise ValueError(
            f"{label} must be a writable application resource partition: "
            f"{partition!r}"
        )
    return partition


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--partition-csv", type=Path, required=True)
    parser.add_argument("--recovery-partition-csv", type=Path, required=True,
                        help="esp-mosaico-utils mosaico-tools/recovery/partitions.csv")
    parser.add_argument("--partition-table", type=Path, required=True)
    parser.add_argument("--application", type=Path, required=True)
    parser.add_argument("--data", action="append", default=[],
                        metavar="LABEL=IMAGE",
                        help="include a resource partition image (repeatable)")
    parser.add_argument("--stage-dir", type=Path, required=True)
    parser.add_argument("--release", required=True)
    parser.add_argument(
        "--minimum-recovery-version",
        default=MINIMUM_RECOVERY_VERSION,
        help=f"minimum_recovery_version written to manifest.json (default: {MINIMUM_RECOVERY_VERSION})",
    )
    args = parser.parse_args()
    if not re.fullmatch(r"\d+\.\d+(?:\.\d+)?(?:-[0-9A-Za-z.-]+)?", args.minimum_recovery_version):
        raise ValueError(f"invalid minimum_recovery_version: {args.minimum_recovery_version!r}")

    layout = read_layout(args.partition_csv)
    check_recovery_prefix(layout, read_layout(args.recovery_partition_csv))

    ota_partition = layout.get("main_app")
    if (ota_partition is None or ota_partition.type != "app"
            or ota_partition.subtype != "ota_0" or ota_partition.flags):
        raise ValueError(
            f"Recovery requires a writable main_app app/ota_0 partition: {ota_partition!r}"
        )

    data_images = parse_data(args.data)
    if 2 + len(data_images) > RECOVERY_MAX_COMPONENTS:
        raise ValueError(
            f"the Recovery accepts {RECOVERY_MAX_COMPONENTS} components per "
            f"System Update (partition table, application and at most "
            f"{RECOVERY_MAX_COMPONENTS - 2} data images); split "
            f"{', '.join(sorted(data_images))} across two updates"
        )
    for label, image in data_images.items():
        _require_image(image, label, check_data_partition(layout, label).size)

    target_layout = layout_sha256(args.partition_table)
    _require_image(args.application, "application", ota_partition.size)
    application = args.application.read_bytes()
    expected_model = application_model_seal(application)
    if expected_model is not None and "model" not in data_images:
        raise ValueError("the application requires its sealed WakeNet model image")
    model = None
    if "model" in data_images:
        model = data_images["model"].read_bytes()
        if expected_model is None or model_seal(model) != expected_model:
            raise ValueError("WakeNet model image does not match the application seal")

    stage_dir = args.stage_dir.resolve()
    stage_dir.mkdir(parents=True, exist_ok=True)
    (stage_dir / "ota_0.bin").write_bytes(application)
    shutil.copyfile(args.partition_table, stage_dir / "partition-table.bin")
    if model is not None:
        (stage_dir / "model.bin").write_bytes(model)
    for label, image in data_images.items():
        if label != "model":
            shutil.copyfile(image, stage_dir / f"{label}.bin")

    components = [
        {"id": 1, "kind": "partition_table",
         "target_offset": PARTITION_TABLE_OFFSET,
         "file": "partition-table.bin"},
        {"id": 2, "kind": "application",
         "target_offset": ota_partition.offset, "file": "ota_0.bin"},
    ]
    for label in data_images:
        components.append({"id": len(components) + 1, "kind": "data",
                           "target_offset": layout[label].offset,
                           "file": f"{label}.bin"})

    manifest = {
        "schema": SYSTEM_UPDATE_SCHEMA,
        "release": args.release,
        "minimum_recovery_version": args.minimum_recovery_version,
        "target": {"chip_id": 0x20, "flash_size": 16 * 1024 * 1024},
        "target_layout_sha256": target_layout,
        "components": components,
    }
    (stage_dir / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
