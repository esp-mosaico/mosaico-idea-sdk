#!/usr/bin/env python3
"""Host-only tests for the esp-mosaico-utils Recovery migration tool."""

from __future__ import annotations

import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import migrate_to_utils_recovery as migrate
from migrate_to_utils_recovery import ProvisionError


ENTRY = struct.Struct("<HBBII16sI")
TEST_MAC = "aa:bb:cc:dd:ee:ff"
TEST_MAC_OUTPUT = f"MAC: {TEST_MAC}\n"


class RomReadTimeoutTests(unittest.TestCase):
    def test_small_and_stub_reads_keep_the_short_deadline(self) -> None:
        self.assertEqual(migrate._flash_read_timeout(4096, use_stub=False),
                         migrate.READ_TIMEOUT_SECONDS)
        self.assertEqual(migrate._flash_read_timeout(65536, use_stub=True),
                         migrate.READ_TIMEOUT_SECONDS)

    def test_rom_backup_allows_measured_s31_usb_rate(self) -> None:
        for size in (65536, 131072):
            self.assertGreater(migrate._flash_read_timeout(size, use_stub=False),
                               size / 1024 + 30)


def partition_entry(
    name: str,
    part_type: int,
    subtype: int,
    offset: int,
    size: int,
    flags: int = 0,
) -> bytes:
    return ENTRY.pack(
        migrate.PARTITION_MAGIC,
        part_type,
        subtype,
        offset,
        size,
        name.encode("utf-8").ljust(16, b"\0"),
        flags,
    )


def write_partition_table(build: Path, layout: tuple[tuple[object, ...], ...]) -> None:
    table_path = build / "partition_table" / "partition-table.bin"
    table_path.parent.mkdir()
    table_path.write_bytes(partition_table_bytes(layout))


def partition_table_bytes(layout: tuple[tuple[object, ...], ...]) -> bytes:
    table = b"".join(partition_entry(*entry) for entry in layout)
    return table + b"\xff" * (
        migrate.PARTITION_TABLE_SIZE - len(table)
    )


def common_manifest(app_offset: int, app_name: str) -> dict[str, object]:
    return {
        "write_flash_args": list(migrate.EXPECTED_WRITE_FLASH_ARGS),
        "flash_files": {},
        "partition-table": {
            "offset": "0x8000",
            "file": "partition_table/partition-table.bin",
        },
        "app": {
            "offset": hex(app_offset),
            "file": app_name,
            "encrypted": "false",
        },
        "extra_esptool_args": {
            "chip": "esp32s31",
            "before": "default-reset",
            "after": "hard-reset",
            "stub": False,
        },
    }


UTILS_BASE_LAYOUT = (
    *migrate.RECOVERY_PREFIX,
    ("nvs", migrate.DATA_TYPE, migrate.DATA_NVS_SUBTYPE, 0x200000, 0x10000),
    ("ota_0", migrate.APP_TYPE, migrate.APP_OTA0_SUBTYPE, 0x210000, 0xDF0000),
)
# The five retained entries from Recovery 0.1, before vibe_mode/app-test.
PREVIOUS_RECOVERY_PREFIX = (
    ("otadata", 0x01, 0x00, 0x9000, 0x2000),
    ("phy_init", 0x01, 0x01, 0xB000, 0x1000),
    ("sysmeta", 0x01, 0x02, 0xC000, 0x14000),
    ("factory", 0x00, 0x00, 0x20000, 0x1C0000),
    ("coredump", 0x01, 0x03, 0x1E0000, 0x20000),
)
PREVIOUS_FRAMEWORK_LAYOUT = (*PREVIOUS_RECOVERY_PREFIX, *migrate.TARGET_LAYOUT[5:])


# The bundle fixtures' Recovery ESP-IDF, not the pinned one: a Recovery's
# ESP-IDF is recorded, never compared with the application's.
RECOVERY_IDF = "v6.2-dev-2991-g0f1b3e3ca392"
# An application from the pinned ESP-IDF, as a checkout without the v6.2-dev
# tag describes it.
MATCHING_APP_IDF = f"v6.1-dev-0-g{migrate.ESP_IDF_MASTER_COMMIT[:11]}"


def application_image(idf_version: str = MATCHING_APP_IDF) -> bytes:
    """A minimal ESP image carrying an esp_app_desc_t with an IDF version."""

    image = bytearray(b"\xe9" + b"\0" * 255)
    struct.pack_into("<I", image, migrate.APP_DESC_OFFSET, migrate.APP_DESC_MAGIC)
    encoded = idf_version.encode("ascii")[:31]
    image[migrate.APP_DESC_IDF_VER.start:
          migrate.APP_DESC_IDF_VER.start + len(encoded)] = encoded
    return bytes(image)


def write_recovery_bundle(
    root: Path,
    *,
    table_layout: tuple[tuple[object, ...], ...] = UTILS_BASE_LAYOUT,
    security: dict[str, bool] | None = None,
) -> Path:
    bundle = root / "recovery-bundle"
    bundle.mkdir()
    files = {
        "bootloader": ("bootloader.bin", b"\xe9utils-bootloader", 0x2000),
        "ota_data": ("ota_data_initial.bin", b"\xff" * 32, 0x9000),
        "partition_table": (
            "partition-table.bin", partition_table_bytes(table_layout), 0x8000,
        ),
        "recovery": ("factory.bin", b"\xe9utils-recovery", 0x20000),
    }
    images = {}
    for key, (name, data, offset) in files.items():
        (bundle / name).write_bytes(data)
        images[key] = {
            "file": name,
            "offset": hex(offset),
            "sha256": hashlib.sha256(data).hexdigest(),
            "size": len(data),
        }
    manifest = {
        "schema_version": 2,
        "profile": "recovery",
        "target": "esp32s31",
        "version": "0.1",
        "idf_version": RECOVERY_IDF,
        "security": security or {"secure_boot": False, "flash_encryption": False},
        "images": images,
    }
    (bundle / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
    return bundle


def write_build_pair(
    root: Path,
    *,
    application_profile: str = "application",
    application_app_offset: int = 0x210000,
    application_layout: tuple[tuple[object, ...], ...] = migrate.TARGET_LAYOUT,
    bundle_table_layout: tuple[tuple[object, ...], ...] = UTILS_BASE_LAYOUT,
    include_product_assets: bool = True,
    application_idf: str = MATCHING_APP_IDF,
) -> tuple[Path, Path]:
    """Return an application build and a reviewed Recovery bundle."""

    application = root / "build-application"
    application.mkdir()
    (application / "config").mkdir()
    (application / "config" / "sdkconfig.h").write_text(
        "/* development security profile */\n", encoding="utf-8"
    )
    write_partition_table(application, application_layout)
    (application / "bootloader").mkdir()
    (application / "bootloader" / "bootloader.bin").write_bytes(b"\xe9app-boot")
    (application / "resources").mkdir()
    for name in ("model", "font", "product_assets"):
        (application / "resources" / f"{name}.bin").write_bytes(
            name.encode("utf-8")
        )
    (application / "normal.bin").write_bytes(application_image(application_idf))
    (application / "CMakeCache.txt").write_text(
        f"MOSAICO_BUILD_PROFILE:STRING={application_profile}\n",
        encoding="utf-8",
    )
    app_manifest = common_manifest(application_app_offset, "normal.bin")
    app_manifest["bootloader"] = {
        "offset": "0x2000",
        "file": "bootloader/bootloader.bin",
        "encrypted": "false",
    }
    app_manifest["flash_files"] = {
        "0x2000": "bootloader/bootloader.bin",
        "0x8000": "partition_table/partition-table.bin",
        hex(application_app_offset): "normal.bin",
        "0x910000": "resources/model.bin",
        "0x970000": "resources/font.bin",
    }
    if include_product_assets:
        app_manifest["flash_files"]["0xd10000"] = "resources/product_assets.bin"
    (application / "flasher_args.json").write_text(
        json.dumps(app_manifest), encoding="utf-8"
    )
    return application, write_recovery_bundle(
        root, table_layout=bundle_table_layout
    )


def image_roles(plan: migrate.BuildPlan) -> list[str]:
    return [image.role for image in plan.images]


def emulate_device(table: bytes, nvs: bytes | None = None):
    """Answer the esptool commands the tool issues against one board."""

    def emulate(command: list[str], **_: object) -> subprocess.CompletedProcess[str]:
        output = ""
        if "read-mac" in command:
            output = TEST_MAC_OUTPUT
        elif "read-flash" in command:
            offset = int(command[-3], 0)
            size = int(command[-2], 0)
            if offset == migrate.PARTITION_TABLE_OFFSET:
                content = table
            elif nvs is not None and len(nvs) == size:
                content = nvs
            else:
                content = bytes([offset & 0xFF]) * size
            Path(command[-1]).write_bytes(content)
        elif "write-flash" in command:
            images = (len(command) - command.index("write-flash") - 1
                      - len(migrate.EXPECTED_WRITE_FLASH_ARGS)) // 2
            output = (migrate.HASH_VERIFIED_MARKER + "\n") * images
        return subprocess.CompletedProcess(command, 0, output, "")

    return emulate


def operations(bounded: mock.Mock) -> list[str]:
    return [
        next(name for name in ("read-flash", "erase-region", "write-flash")
             if name in call.args[0])
        for call in bounded.call_args_list
        if "read-mac" not in call.args[0]
    ]


def erased(bounded: mock.Mock) -> list[tuple[int, int]]:
    return [
        (int(call.args[0][-2], 0), int(call.args[0][-1], 0))
        for call in bounded.call_args_list
        if "erase-region" in call.args[0]
    ]


def written(bounded: mock.Mock) -> list[tuple[int, str]]:
    command = next(call.args[0] for call in bounded.call_args_list
                   if "write-flash" in call.args[0])
    pairs = command[command.index("write-flash") + 1
                    + len(migrate.EXPECTED_WRITE_FLASH_ARGS):]
    return [(int(pairs[i], 0), Path(pairs[i + 1]).name)
            for i in range(0, len(pairs), 2)]


class RecoveryBuildPlanTests(unittest.TestCase):
    def test_application_must_use_the_pinned_esp_idf(self) -> None:
        # board_supply.c follows the pinned ESP-IDF's supply and restart code.
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(
                Path(directory),
                application_idf="v6.1-dev-7975-ge4df0c12f70-dirt",
            )
            with self.assertRaisesRegex(
                ProvisionError,
                "built with ESP-IDF .*--commit " + migrate.ESP_IDF_MASTER_COMMIT,
            ):
                migrate.load_build_plan(application, bundle)

    def test_recoverys_esp_idf_is_not_compared(self) -> None:
        # An application from the pinned ESP-IDF plans against a bundle from
        # another one.
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(Path(directory))
            manifest = json.loads((bundle / "manifest.json").read_text(encoding="utf-8"))
            self.assertNotIn(migrate.ESP_IDF_MASTER_COMMIT[:11], manifest["idf_version"])
            migrate.load_build_plan(application, bundle)

    def test_esp_idf_pin_compares_commits_not_describe_prefixes(self) -> None:
        # Local checkouts without the v6.2-dev tag describe the pinned commit
        # as v6.1-dev-N, checkouts with it as v6.2-dev-M.
        commit = migrate.ESP_IDF_MASTER_COMMIT
        migrate.require_pinned_idf(MATCHING_APP_IDF)
        migrate.require_pinned_idf(f"v6.2-dev-1-g{commit[:12]}-dirt")
        migrate.require_pinned_idf(commit[:8])
        migrate.require_pinned_idf(commit)
        for invalid in (commit[:6], "188e3e55-custom", " " + commit[:8]):
            with self.subTest(invalid=invalid), self.assertRaisesRegex(ProvisionError, "cannot read"):
                migrate.require_pinned_idf(invalid)
        with self.assertRaisesRegex(ProvisionError, "is pinned to " + commit):
            migrate.require_pinned_idf("abcdef0")
        with self.assertRaisesRegex(ProvisionError, "cannot read"):
            migrate.require_pinned_idf("custom-build")
        with self.assertRaisesRegex(ProvisionError, "is pinned to " + commit):
            migrate.require_pinned_idf(RECOVERY_IDF)

    def test_application_without_app_description_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(Path(directory))
            (application / "normal.bin").write_bytes(b"\xe9" + b"\0" * 255)
            with self.assertRaisesRegex(ProvisionError, "no ESP app description"):
                migrate.load_build_plan(application, bundle)

    def test_build_release_and_environment_pin_one_esp_idf(self) -> None:
        root = Path(__file__).resolve().parents[1]
        cmake = (root / "cmake" / "mosaico_recovery_image.cmake").read_text(
            encoding="utf-8"
        )
        environment = (root / "Environment.template").read_text(encoding="utf-8")
        commit = migrate.ESP_IDF_MASTER_COMMIT
        self.assertIn(f'set(MOSAICO_ESP_IDF_COMMIT "{commit}")', cmake)
        self.assertIn(f"git_revision: {commit}", environment)

    def test_partition_table_md5_record_is_verified_when_present(self) -> None:
        entries = b"".join(
            partition_entry(*entry) for entry in migrate.TARGET_LAYOUT
        )
        record = migrate.PARTITION_MD5_PREFIX + hashlib.md5(entries).digest()
        table = (entries + record).ljust(migrate.PARTITION_TABLE_SIZE, b"\xff")
        self.assertEqual(
            len(migrate.TARGET_LAYOUT), len(migrate.parse_partition_table(table))
        )

        corrupted = bytearray(table)
        corrupted[len(entries) + 16] ^= 0x01
        with self.assertRaisesRegex(ProvisionError, "MD5 mismatch"):
            migrate.parse_partition_table(bytes(corrupted))
        with self.assertRaisesRegex(ProvisionError, "missing an end-of-table marker"):
            migrate.parse_partition_table(entries + record)

    def test_plan_stages_reviewed_recovery_resources_and_table_last(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(Path(directory))
            plan = migrate.load_build_plan(application, bundle)
            summary = migrate._plan_summary(plan)
            images = {image.role: image for image in plan.images}

        self.assertEqual(
            [
                "factory-recovery",
                "resource:model",
                "resource:font",
                "resource:product_assets",
                "otadata",
                "bootloader",
                "partition-table",
            ],
            image_roles(plan),
        )
        # Recovery, its bootloader and otadata come from the reviewed bundle;
        # the table and resources come from the application build.
        bundle = bundle.resolve()
        self.assertEqual(bundle / "factory.bin", images["factory-recovery"].path)
        self.assertEqual(bundle / "bootloader.bin", images["bootloader"].path)
        self.assertEqual(bundle / "ota_data_initial.bin", images["otadata"].path)
        self.assertEqual(
            application.resolve(), images["partition-table"].path.parents[1]
        )
        self.assertEqual(0x910000, images["resource:model"].offset)
        self.assertEqual(0x970000, images["resource:font"].offset)
        self.assertEqual(0xD10000, images["resource:product_assets"].offset)
        self.assertEqual((0x20000, 0x1C0000), (plan.factory.offset, plan.factory.size))
        self.assertEqual((0x210000, 0x700000), (plan.ota0.offset, plan.ota0.size))
        self.assertEqual((0x200000, 0x10000), (plan.nvs.offset, plan.nvs.size))
        self.assertEqual("0.1", plan.recovery_version)
        # The normal application is never staged: app-update installs it.
        self.assertNotIn("normal.bin", {image.path.name for image in plan.images})
        self.assertEqual(0x210000, plan.gateway_ota_application.offset)
        self.assertFalse(summary["gateway_ota_application"]["staged_by_provision"])
        self.assertFalse(summary["whole_flash_erase"])

    def test_default_bundle_identity_matches_current_utils_pin(self) -> None:
        from mosaico_utils_paths import PRODUCT_CONTRACT, RECOVERY_PARTITIONS_CSV, TOOLS_PY_ROOT

        contract = json.loads(PRODUCT_CONTRACT.read_text(encoding="utf-8"))
        compat = contract["compatibility"]
        self.assertEqual("esp32s31", compat["chip_target"])
        self.assertEqual("mosaico-retained-test-2m-v2", compat["layout_id"])
        self.assertEqual(2, compat["recovery_abi"])
        self.assertEqual("0.3.0", contract["minimum_recovery_version"])
        # The immutable prefix in esp-mosaico-utils must match RECOVERY_PREFIX.
        immutable = contract["immutable_layout"]
        type_map = {"app": migrate.APP_TYPE, "data": migrate.DATA_TYPE}
        subtype_map = {
            "ota": migrate.DATA_OTADATA_SUBTYPE,
            "phy": migrate.DATA_PHY_SUBTYPE,
            "nvs": migrate.DATA_NVS_SUBTYPE,
            "test": migrate.APP_TEST_SUBTYPE,
            "coredump": migrate.DATA_COREDUMP_SUBTYPE,
        }
        contract_prefix = tuple(
            (name, type_map[vals[0]], subtype_map[vals[1]], int(vals[2]), int(vals[3]))
            for name, vals in immutable.items()
        )
        self.assertEqual(migrate.RECOVERY_PREFIX, contract_prefix)
        # Its fixed prefix is the one the framework table must start with.
        framework = (
            Path(__file__).resolve().parents[1] / "partitions.csv"
        ).read_text(encoding="utf-8")
        self.assertIn("mosaico-retained-test-2m-v2", framework)
        recovery_csv = RECOVERY_PARTITIONS_CSV.read_text(encoding="utf-8")
        self.assertIn("vibe_mode,", recovery_csv)
        self.assertTrue((TOOLS_PY_ROOT / "mosaico_cli" / "recovery_feed.py").is_file())

    def test_resolve_recovery_bundle_env_and_feed_delegation(self) -> None:
        from mosaico_utils_paths import TOOLS_PY_ROOT

        with tempfile.TemporaryDirectory() as directory:
            bundle = write_recovery_bundle(Path(directory))
            with mock.patch.dict(os.environ, {"MOSAICO_RECOVERY_DIR": str(bundle)}):
                self.assertEqual(
                    bundle.resolve(), migrate.resolve_recovery_bundle_dir()
                )
            tools_py = str(TOOLS_PY_ROOT)
            added = tools_py not in sys.path
            if added:
                sys.path.insert(0, tools_py)
            try:
                with mock.patch.dict(os.environ, {}, clear=False):
                    os.environ.pop("MOSAICO_RECOVERY_DIR", None)
                    with mock.patch(
                        "mosaico_cli.recovery_feed.resolve_reviewed_bundle",
                        return_value=(bundle, {"version": "0.5.1"}),
                    ) as mocked_resolve:
                        resolved = migrate.resolve_recovery_bundle_dir(
                            recovery_version="0.5.1",
                            offline=True,
                        )
            finally:
                if added and tools_py in sys.path:
                    sys.path.remove(tools_py)
            self.assertEqual(bundle.resolve(), resolved)
            mocked_resolve.assert_called_once_with(
                "esp32s31",
                version="0.5.1",
                api_urls=None,
                offline=True,
            )

    def test_bundle_must_match_its_manifest(self) -> None:
        tampering = {
            "hash": lambda bundle: (bundle / "factory.bin").write_bytes(
                b"\xe9utils-recoverY"
            ),
            "size": lambda bundle: (bundle / "bootloader.bin").write_bytes(
                b"\xe9utils-bootloader-longer"
            ),
        }
        for name, tamper in tampering.items():
            with self.subTest(name=name), tempfile.TemporaryDirectory() as directory:
                application, bundle = write_build_pair(Path(directory))
                tamper(bundle)
                with self.assertRaisesRegex(ProvisionError, "manifest"):
                    migrate.load_build_plan(application, bundle)

    def test_secure_bundle_or_build_requires_a_production_plan(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, _ = write_build_pair(root)
            secure_root = root / "secure"
            secure_root.mkdir()
            secure = write_recovery_bundle(
                secure_root,
                security={"secure_boot": True, "flash_encryption": False},
            )
            with self.assertRaisesRegex(ProvisionError, "production provisioning"):
                migrate.load_build_plan(application, secure)
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(Path(directory))
            (application / "config" / "sdkconfig.h").write_text(
                "#define CONFIG_SECURE_BOOT 1\n", encoding="utf-8"
            )
            with self.assertRaisesRegex(
                ProvisionError, "does not write production secure-boot"
            ):
                migrate.load_build_plan(application, bundle)

    def test_application_table_must_start_with_the_bundle_prefix(self) -> None:
        other_prefix = tuple(
            (name, part_type, subtype, offset,
             0x1B0000 if name == "vibe_mode" else size)
            for name, part_type, subtype, offset, size in UTILS_BASE_LAYOUT
        )
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(
                Path(directory), bundle_table_layout=other_prefix
            )
            with self.assertRaisesRegex(ProvisionError, "five fixed entries"):
                migrate.load_build_plan(application, bundle)

    def test_application_table_must_be_the_2m_layout(self) -> None:
        reordered = (
            migrate.TARGET_LAYOUT[1],
            migrate.TARGET_LAYOUT[0],
            *migrate.TARGET_LAYOUT[2:],
        )
        flagged = tuple(
            (*entry, 1 if entry[0] == "font" else 0)
            for entry in migrate.TARGET_LAYOUT
        )
        variants = {
            "framework-1m": migrate.FRAMEWORK_1M_LAYOUT,
            "order": reordered,
            "flags": flagged,
        }
        for name, layout in variants.items():
            with self.subTest(name=name), tempfile.TemporaryDirectory() as directory:
                application, bundle = write_build_pair(
                    Path(directory), application_layout=layout
                )
                with self.assertRaisesRegex(ProvisionError, "test-2m-v2 geometry"):
                    migrate.load_build_plan(application, bundle)

    def test_application_table_allows_resized_app_region(self) -> None:
        resized = tuple(
            migrate.Partition(name, ptype, subtype, offset, size, 0)
            for name, ptype, subtype, offset, size in (
                *migrate.TARGET_LAYOUT[:6],
                ("main_app", migrate.APP_TYPE, migrate.APP_OTA0_SUBTYPE, 0x210000, 0x7B0000),
                ("model", migrate.DATA_TYPE, migrate.DATA_SPIFFS_SUBTYPE, 0x9C0000, 0x60000),
                ("font", migrate.DATA_TYPE, migrate.DATA_FONT_SUBTYPE, 0xA20000, 0x3A0000),
                ("product_assets", migrate.DATA_TYPE, migrate.DATA_SPIFFS_SUBTYPE, 0xDC0000, 0x240000),
            )
        )
        migrate._validate_target_layout(resized, "resized")

    def test_unreviewed_esptool_write_arguments_are_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(Path(directory))
            manifest_path = application / "flasher_args.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            manifest["write_flash_args"].append("--force")
            manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
            with self.assertRaisesRegex(ProvisionError, "exactly match"):
                migrate.load_build_plan(application, bundle)

    def test_non_s31_build_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(Path(directory))
            manifest_path = application / "flasher_args.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            manifest["extra_esptool_args"]["chip"] = "esp32s3"
            manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
            with self.assertRaisesRegex(ProvisionError, "only esp32s31"):
                migrate.load_build_plan(application, bundle)

    def test_resources_must_stay_within_their_partitions(self) -> None:
        cases = (
            ("model", 0x60001),
            ("font", 0x3A0001),
            ("product_assets", 0x2F0001),
        )
        for resource, size in cases:
            with self.subTest(resource=resource), tempfile.TemporaryDirectory() as directory:
                application, bundle = write_build_pair(Path(directory))
                with (application / "resources" / f"{resource}.bin").open(
                    "r+b"
                ) as stream:
                    stream.truncate(size)
                with self.assertRaisesRegex(ProvisionError, "reviewed region"):
                    migrate.load_build_plan(application, bundle)

    def test_required_resources_must_be_staged(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(Path(directory))
            manifest_path = application / "flasher_args.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            manifest["flash_files"].pop("0x910000")
            manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
            with self.assertRaisesRegex(ProvisionError, "required model"):
                migrate.load_build_plan(application, bundle)

    def test_zero_asset_application_may_omit_product_assets_image(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(
                Path(directory), include_product_assets=False
            )
            plan = migrate.load_build_plan(application, bundle)
        roles = set(image_roles(plan))
        self.assertNotIn("resource:product_assets", roles)
        self.assertTrue({"resource:model", "resource:font"} <= roles)

    def test_present_product_assets_image_must_be_nonempty(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(Path(directory))
            (application / "resources" / "product_assets.bin").write_bytes(b"")
            with self.assertRaisesRegex(
                ProvisionError, "resource:product_assets image is empty"
            ):
                migrate.load_build_plan(application, bundle)

    def test_application_profile_must_be_fresh_normal(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(
                Path(directory), application_profile="candidate"
            )
            with self.assertRaisesRegex(
                ProvisionError, "MOSAICO_BUILD_PROFILE=application"
            ):
                migrate.load_build_plan(application, bundle)

    def test_application_manifest_must_expose_idf_factory_default(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(
                Path(directory), application_app_offset=0x20000
            )
            with self.assertRaisesRegex(ProvisionError, "default ota_0 offset"):
                migrate.load_build_plan(application, bundle)

    def test_commands_never_erase_whole_flash(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(Path(directory))
            plan = migrate.load_build_plan(application, bundle)
            write_command = migrate.build_write_command(plan, "/dev/cu.usbmodem-test")
            erase_commands = [
                migrate.build_erase_region_command(
                    plan, "/dev/cu.usbmodem-test", offset, size
                )
                for offset, size in migrate.erase_regions_for("framework-1m", plan)
            ]

        self.assertNotIn("erase-flash", write_command)
        self.assertEqual(
            [
                ["erase-region", "0x9000", "0x17000"],
                ["erase-region", "0x1e0000", "0x30000"],
            ],
            [command[-3:] for command in erase_commands],
        )
        table = next(i.path for i in plan.images if i.role == "partition-table")
        self.assertEqual(str(table), write_command[-1])
        self.assertEqual("hard-reset", write_command[write_command.index("--after") + 1])
        for command in erase_commands:
            self.assertEqual("no-reset", command[command.index("--after") + 1])

    def test_erase_regions_depend_on_the_source_layout(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            application, bundle = write_build_pair(Path(directory))
            plan = migrate.load_build_plan(application, bundle)
        otadata_only = ((0x9000, 0x2000),)
        target_nvs = migrate.Partition(
            "nvs", migrate.DATA_TYPE, migrate.DATA_NVS_SUBTYPE, 0x200000, 0x10000, 0
        )
        moved_nvs = migrate.Partition(
            "nvs", migrate.DATA_TYPE, migrate.DATA_NVS_SUBTYPE, 0x900000, 0x6000, 0
        )
        self.assertEqual(otadata_only, migrate.erase_regions_for("framework-2m", plan))
        # A prefix-compatible layout whose nvs is elsewhere, or missing,
        # leaves foreign bytes in the new nvs range.
        for layout in ("recovery-2m-compatible", "recovery-2m-v1"):
            self.assertEqual(
                otadata_only,
                migrate.erase_regions_for(layout, plan, target_nvs),
            )
            for live_nvs in (moved_nvs, None):
                self.assertEqual(
                    otadata_only + ((0x200000, 0x10000),),
                    migrate.erase_regions_for(layout, plan, live_nvs),
                )
        for layout in ("framework-1m", "legacy-single-factory", "foreign", None):
            self.assertEqual(
                migrate.STALE_REGIONS, migrate.erase_regions_for(layout, plan)
            )

    def test_live_layouts_are_classified(self) -> None:
        cases = {
            "framework-2m": migrate.TARGET_LAYOUT,
            "recovery-2m-compatible": UTILS_BASE_LAYOUT,
            "recovery-2m-v1": PREVIOUS_FRAMEWORK_LAYOUT,
            "framework-1m": migrate.FRAMEWORK_1M_LAYOUT,
            "legacy-single-factory": migrate.LEGACY_LAYOUT,
        }
        for expected, layout in cases.items():
            with self.subTest(expected=expected):
                partitions = migrate.parse_partition_table(
                    partition_table_bytes(layout)
                )
                self.assertEqual(expected, migrate._live_layout_name(partitions))
        flagged = tuple(
            (*entry, 1 if entry[0] == "nvs" else 0)
            for entry in migrate.FRAMEWORK_1M_LAYOUT
        )
        with self.assertRaisesRegex(ProvisionError, "zero flags"):
            migrate._live_layout_name(
                migrate.parse_partition_table(partition_table_bytes(flagged))
            )

    def test_blank_partition_table_detection_is_exact(self) -> None:
        self.assertTrue(
            migrate.is_blank_partition_table(
                b"\xff" * migrate.PARTITION_TABLE_SIZE
            )
        )
        self.assertFalse(
            migrate.is_blank_partition_table(
                b"\xff" * 31 + b"\x00"
            )
        )
        self.assertFalse(
            migrate.is_blank_partition_table(b"\xff" * 32)
        )
        self.assertFalse(migrate.is_blank_partition_table(b""))

    def test_blank_device_requires_explicit_authorization(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, recovery = write_build_pair(root)
            plan = migrate.load_build_plan(application, recovery)

            def blank_read(
                command: list[str],
                **_: object,
            ) -> subprocess.CompletedProcess[str]:
                if "read-mac" in command:
                    return subprocess.CompletedProcess(
                        command, 0, TEST_MAC_OUTPUT, ""
                    )
                Path(command[-1]).write_bytes(
                    b"\xff" * migrate.PARTITION_TABLE_SIZE
                )
                return subprocess.CompletedProcess(command, 0, "", "")

            with mock.patch.object(
                migrate,
                "_bounded_command",
                side_effect=blank_read,
            ) as bounded:
                with self.assertRaisesRegex(ProvisionError, "allow-blank-device"):
                    migrate.provision(
                        plan,
                        port="/dev/cu.usbmodem-test",
                        evidence_dir=root / "refused",
                        timeout_seconds=1,
                        allow_blank_device=False,
                    )
            self.assertEqual(2, bounded.call_count)

    def test_authorized_blank_device_erases_stale_regions_without_nvs(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, bundle = write_build_pair(root)
            plan = migrate.load_build_plan(application, bundle)
            evidence = root / "allowed"
            blank = b"\xff" * migrate.PARTITION_TABLE_SIZE
            with mock.patch.object(
                migrate, "_bounded_command", side_effect=emulate_device(blank)
            ) as bounded:
                migrate.provision(
                    plan,
                    port="/dev/cu.usbmodem-test",
                    evidence_dir=evidence,
                    timeout_seconds=1,
                    allow_blank_device=True,
                )

            initial = bounded.call_args_list[0].args[0]
            self.assertEqual(
                "/dev/cu.usbmodem-test", initial[initial.index("--port") + 1]
            )
            self.assertEqual("no-reset", initial[initial.index("--before") + 1])
            self.assertFalse((evidence / "nvs-before.bin").exists())
            self.assertEqual(
                ["read-flash", "erase-region", "erase-region", "write-flash"],
                operations(bounded),
            )
            self.assertEqual(list(migrate.STALE_REGIONS), erased(bounded))
            self.assertNotIn(0x200000, [offset for offset, _ in written(bounded)])

    def test_framework_1m_board_is_migrated_with_its_nvs(self) -> None:
        old_nvs = b"NVS!" * (0x6000 // 4)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, bundle = write_build_pair(root)
            plan = migrate.load_build_plan(application, bundle)
            evidence = root / "migrated"
            table = partition_table_bytes(migrate.FRAMEWORK_1M_LAYOUT)
            with mock.patch.object(
                migrate, "_bounded_command",
                side_effect=emulate_device(table, old_nvs),
            ) as bounded:
                migrate.provision(
                    plan,
                    port="/dev/cu.usbmodem-test",
                    evidence_dir=evidence,
                    timeout_seconds=1,
                    allow_blank_device=False,
                    expected_mac=TEST_MAC,
                )

            self.assertEqual(old_nvs, (evidence / "nvs-before.bin").read_bytes())
            self.assertEqual(0o700, stat.S_IMODE(evidence.stat().st_mode))
            for private in ("plan.json", "device.json", "partition-table-before.bin",
                            "nvs-before.bin", "otadata-before.bin"):
                self.assertEqual(
                    0o600, stat.S_IMODE((evidence / private).stat().st_mode)
                )
            # Backups first, then the stale regions, then one write that
            # carries the old NVS to its new offset and the table last.
            self.assertEqual(
                ["read-flash", "read-flash", "read-flash",
                 "erase-region", "erase-region", "write-flash"],
                operations(bounded),
            )
            self.assertEqual(list(migrate.STALE_REGIONS), erased(bounded))
            images = written(bounded)
            self.assertIn((0x200000, "nvs-before.bin"), images)
            self.assertEqual((0x8000, "partition-table.bin"), images[-1])
            self.assertEqual((0x20000, "factory.bin"), images[0])
            device = json.loads((evidence / "device.json").read_text())
            self.assertEqual("framework-1m", device["live_layout"])
            self.assertTrue(device["nvs_migrated"])
            # The MAC is re-checked before every erase and before the write.
            macs = [call for call in bounded.call_args_list
                    if "read-mac" in call.args[0]]
            self.assertEqual(4, len(macs))

    def test_cli_reports_the_nvs_outcome(self) -> None:
        old_nvs = b"NVS!" * (0x6000 // 4)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, bundle = write_build_pair(root)
            output = io.StringIO()
            with mock.patch.object(
                migrate, "_bounded_command",
                side_effect=emulate_device(
                    partition_table_bytes(migrate.FRAMEWORK_1M_LAYOUT), old_nvs
                ),
            ), contextlib.redirect_stdout(output):
                status = migrate.main([
                    "--application-build", str(application),
                    "--recovery-bundle", str(bundle),
                    "--port", "/dev/cu.usbmodem-test",
                    "--evidence-dir", str(root / "cli"),
                    "--acknowledge-first-provision",
                ])
            self.assertEqual(0, status)
            self.assertIn(
                "source layout: framework-1m; application NVS: carried over",
                output.getvalue(),
            )
            self.assertIn("mosaico.py iris app-update", output.getvalue())

    def test_fresh_nvs_skips_the_copy(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, bundle = write_build_pair(root)
            plan = migrate.load_build_plan(application, bundle)
            table = partition_table_bytes(migrate.FRAMEWORK_1M_LAYOUT)
            with mock.patch.object(
                migrate, "_bounded_command", side_effect=emulate_device(table)
            ) as bounded:
                migrate.provision(
                    plan,
                    port="/dev/cu.usbmodem-test",
                    evidence_dir=root / "fresh",
                    timeout_seconds=1,
                    allow_blank_device=False,
                    fresh_nvs=True,
                )
            self.assertNotIn(0x200000, [offset for offset, _ in written(bounded)])
            self.assertEqual(list(migrate.STALE_REGIONS), erased(bounded))

    def test_2m_board_keeps_sysmeta_and_nvs(self) -> None:
        for layout in (migrate.TARGET_LAYOUT, UTILS_BASE_LAYOUT):
            with self.subTest(entries=len(layout)), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                application, bundle = write_build_pair(root)
                plan = migrate.load_build_plan(application, bundle)
                with mock.patch.object(
                    migrate, "_bounded_command",
                    side_effect=emulate_device(partition_table_bytes(layout)),
                ) as bounded:
                    migrate.provision(
                        plan,
                        port="/dev/cu.usbmodem-test",
                        evidence_dir=root / "reprovision",
                        timeout_seconds=1,
                        allow_blank_device=False,
                    )
                self.assertEqual([(0x9000, 0x2000)], erased(bounded))
                self.assertNotIn(
                    0x200000, [offset for offset, _ in written(bounded)]
                )

    def test_2m_board_with_nvs_elsewhere_moves_it(self) -> None:
        old_nvs = b"NVS!" * (0x6000 // 4)
        relocated = (
            *migrate.RECOVERY_PREFIX,
            ("ota_0", migrate.APP_TYPE, migrate.APP_OTA0_SUBTYPE, 0x200000, 0x700000),
            ("nvs", migrate.DATA_TYPE, migrate.DATA_NVS_SUBTYPE, 0x900000, 0x6000),
        )
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, bundle = write_build_pair(root)
            plan = migrate.load_build_plan(application, bundle)
            evidence = root / "relocated"
            with mock.patch.object(
                migrate, "_bounded_command",
                side_effect=emulate_device(partition_table_bytes(relocated), old_nvs),
            ) as bounded:
                migrate.provision(
                    plan,
                    port="/dev/cu.usbmodem-test",
                    evidence_dir=evidence,
                    timeout_seconds=1,
                    allow_blank_device=False,
                )
            # sysmeta is kept; the new nvs range held application code.
            self.assertEqual([(0x9000, 0x2000), (0x200000, 0x10000)], erased(bounded))
            self.assertIn((0x200000, "nvs-before.bin"), written(bounded))
            device = json.loads((evidence / "device.json").read_text())
            self.assertEqual("recovery-2m-compatible", device["live_layout"])
            self.assertTrue(device["nvs_migrated"])

    def test_previous_factory_recovery_requires_layout_approval_before_mutation(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, bundle = write_build_pair(root)
            plan = migrate.load_build_plan(application, bundle)
            with mock.patch.object(
                migrate, "_bounded_command",
                side_effect=emulate_device(partition_table_bytes(PREVIOUS_FRAMEWORK_LAYOUT)),
            ) as bounded:
                with self.assertRaisesRegex(ProvisionError, "--allow-layout-migration"):
                    migrate.provision(
                        plan,
                        port="/dev/cu.usbmodem-test",
                        evidence_dir=root / "refused",
                        timeout_seconds=1,
                        allow_blank_device=False,
                    )
            self.assertEqual(["read-flash"], operations(bounded))

    def test_previous_factory_recovery_keeps_same_address_nvs_and_crash_data(self) -> None:
        old_nvs = b"NVS!" * (0x10000 // 4)
        layouts = (
            PREVIOUS_FRAMEWORK_LAYOUT,
            (*PREVIOUS_RECOVERY_PREFIX, *migrate.FRAMEWORK_2M_WIDE_MODEL_LAYOUT[5:]),
            (*PREVIOUS_RECOVERY_PREFIX, *UTILS_BASE_LAYOUT[5:]),
        )
        for layout in layouts:
            with self.subTest(layout=layout), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                application, bundle = write_build_pair(root)
                plan = migrate.load_build_plan(application, bundle)
                evidence = root / "previous-recovery"
                with mock.patch.object(
                    migrate, "_bounded_command",
                    side_effect=emulate_device(partition_table_bytes(layout), old_nvs),
                ) as bounded:
                    migrate.provision(
                        plan,
                        port="/dev/cu.usbmodem-test",
                        evidence_dir=evidence,
                        timeout_seconds=1,
                        allow_blank_device=False,
                        allow_layout_migration=True,
                    )
                self.assertEqual(old_nvs, (evidence / "nvs-before.bin").read_bytes())
                self.assertEqual([(0x9000, 0x2000)], erased(bounded))
                device = json.loads((evidence / "device.json").read_text())
                self.assertEqual("recovery-2m-v1", device["live_layout"])
                self.assertFalse(device["nvs_migrated"])
                self.assertNotIn(0x200000, [offset for offset, _ in written(bounded)])
                self.assertNotIn(0x210000, [offset for offset, _ in written(bounded)])
                self.assertEqual("partition-table.bin", written(bounded)[-1][1])
                for image in plan.images:
                    for protected in (plan.nvs, plan.sysmeta, plan.coredump):
                        self.assertFalse(migrate._ranges_overlap(
                            image.offset, image.end, protected.offset, protected.end
                        ))

    def test_previous_factory_prefix_recognition_requires_exact_geometry_and_flags(self) -> None:
        replacements = (
            ("factory", ("recovery", 0x00, 0x00, 0x20000, 0x1C0000)),
            ("factory", ("factory", 0x00, 0x20, 0x20000, 0x1C0000)),
            ("factory", ("factory", 0x00, 0x00, 0x21000, 0x1BF000)),
            ("factory", ("factory", 0x00, 0x00, 0x20000, 0x1B0000)),
            ("factory", ("factory", 0x00, 0x00, 0x20000, 0x1C0000, 1)),
            ("nvs", ("nvs", 0x01, 0x02, 0x200000, 0x10000, 1)),
        )
        layouts = [
            tuple(replacement if entry[0] == name else entry
                  for entry in PREVIOUS_FRAMEWORK_LAYOUT)
            for name, replacement in replacements
        ]
        layouts.append((PREVIOUS_FRAMEWORK_LAYOUT[1], PREVIOUS_FRAMEWORK_LAYOUT[0],
                        *PREVIOUS_FRAMEWORK_LAYOUT[2:]))
        for layout in layouts:
            with self.subTest(layout=layout):
                partitions = migrate.parse_partition_table(partition_table_bytes(layout))
                with self.assertRaisesRegex(ProvisionError, "none of the known layouts"):
                    migrate._live_layout_name(partitions)

    def test_previous_factory_cli_requires_both_acknowledgements(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, bundle = write_build_pair(root)
            table = partition_table_bytes(PREVIOUS_FRAMEWORK_LAYOUT)
            arguments = [
                "--application-build", str(application),
                "--recovery-bundle", str(bundle),
                "--port", "/dev/cu.usbmodem-test",
            ]
            cases = (
                (["--allow-layout-migration"], 2, "--acknowledge-first-provision"),
                (["--acknowledge-first-provision"], 2, "--allow-layout-migration"),
                (["--acknowledge-first-provision", "--allow-layout-migration"], 0, None),
            )
            for index, (flags, expected, error) in enumerate(cases):
                with self.subTest(flags=flags), mock.patch.object(
                    migrate, "_bounded_command", side_effect=emulate_device(table)
                ) as bounded:
                    output, errors = io.StringIO(), io.StringIO()
                    with contextlib.redirect_stdout(output), contextlib.redirect_stderr(errors):
                        status = migrate.main([
                            *arguments, "--evidence-dir", str(root / f"cli-{index}"), *flags
                        ])
                    self.assertEqual(expected, status)
                    if error is not None:
                        self.assertIn(error, errors.getvalue())
                        self.assertFalse(erased(bounded))
                        self.assertNotIn("write-flash", operations(bounded))
                    else:
                        self.assertEqual([(0x9000, 0x2000)], erased(bounded))
                        self.assertIn("application NVS: kept in place", output.getvalue())

    def test_2m_board_without_application_nvs_starts_fresh(self) -> None:
        # Only the Recovery's sysmeta is an NVS partition; it must never be
        # mistaken for the application NVS and copied.
        no_nvs = (
            *migrate.RECOVERY_PREFIX,
            ("ota_0", migrate.APP_TYPE, migrate.APP_OTA0_SUBTYPE, 0x200000, 0xE00000),
        )
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, bundle = write_build_pair(root)
            plan = migrate.load_build_plan(application, bundle)
            evidence = root / "no-nvs"
            with mock.patch.object(
                migrate, "_bounded_command",
                side_effect=emulate_device(partition_table_bytes(no_nvs)),
            ) as bounded:
                migrate.provision(
                    plan,
                    port="/dev/cu.usbmodem-test",
                    evidence_dir=evidence,
                    timeout_seconds=1,
                    allow_blank_device=False,
                )
            self.assertEqual([(0x9000, 0x2000), (0x200000, 0x10000)], erased(bounded))
            self.assertNotIn(0x200000, [offset for offset, _ in written(bounded)])
            self.assertFalse((evidence / "nvs-before.bin").exists())
            device = json.loads((evidence / "device.json").read_text())
            self.assertFalse(device["nvs_migrated"])

    def test_unknown_live_layout_is_rejected_before_mutation(self) -> None:
        unknown_layout = tuple(
            (name, part_type, subtype, offset,
             0x7F0000 if name == "factory" else size)
            for name, part_type, subtype, offset, size in migrate.LEGACY_LAYOUT
        )
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, bundle = write_build_pair(root)
            plan = migrate.load_build_plan(application, bundle)
            with mock.patch.object(
                migrate, "_bounded_command",
                side_effect=emulate_device(partition_table_bytes(unknown_layout)),
            ) as bounded:
                with self.assertRaisesRegex(ProvisionError, "none of the known layouts"):
                    migrate.provision(
                        plan,
                        port="/dev/cu.usbmodem-test",
                        evidence_dir=root / "unknown",
                        timeout_seconds=1,
                        allow_blank_device=False,
                    )
            self.assertEqual(["read-flash"], operations(bounded))

    def test_layout_migration_flag_accepts_a_foreign_layout(self) -> None:
        foreign_layout = tuple(
            (name, part_type, subtype,
             offset + 0x1000 if name == "nvs" else offset,
             size - 0x1000 if name == "nvs" else size)
            for name, part_type, subtype, offset, size in migrate.LEGACY_LAYOUT
        )
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, bundle = write_build_pair(root)
            plan = migrate.load_build_plan(application, bundle)
            evidence = root / "foreign"
            with mock.patch.object(
                migrate, "_bounded_command",
                side_effect=emulate_device(partition_table_bytes(foreign_layout)),
            ) as bounded:
                migrate.provision(
                    plan,
                    port="/dev/cu.usbmodem-test",
                    evidence_dir=evidence,
                    timeout_seconds=1,
                    allow_blank_device=False,
                    allow_layout_migration=True,
                )
            self.assertEqual(0x5000, (evidence / "nvs-before.bin").stat().st_size)
            self.assertEqual(list(migrate.STALE_REGIONS), erased(bounded))
            self.assertIn((0x200000, "nvs-before.bin"), written(bounded))
            self.assertEqual(
                "foreign",
                json.loads((evidence / "device.json").read_text())["live_layout"],
            )

    def test_live_nvs_partition_prefers_named_entry_then_unique_subtype(self) -> None:
        nvs = migrate.DATA_NVS_SUBTYPE
        data = migrate.DATA_TYPE
        two_stores = migrate.parse_partition_table(
            partition_table_bytes(
                (
                    ("fctry", data, nvs, 0x9000, 0x4000),
                    ("nvs", data, nvs, 0xD000, 0x6000),
                )
            )
        )
        self.assertEqual(
            "nvs", migrate._live_nvs_partition(two_stores).name
        )
        renamed = migrate.parse_partition_table(
            partition_table_bytes((("settings", data, nvs, 0x9000, 0x6000),))
        )
        self.assertEqual(
            "settings", migrate._live_nvs_partition(renamed).name
        )
        ambiguous = migrate.parse_partition_table(
            partition_table_bytes(
                (
                    ("fctry", data, nvs, 0x9000, 0x4000),
                    ("settings", data, nvs, 0xD000, 0x6000),
                )
            )
        )
        with self.assertRaisesRegex(ProvisionError, "no unambiguous NVS"):
            migrate._live_nvs_partition(ambiguous)

    def test_port_reuse_by_another_device_is_rejected_before_mutation(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, recovery = write_build_pair(root)
            plan = migrate.load_build_plan(application, recovery)
            table = partition_table_bytes(migrate.FRAMEWORK_1M_LAYOUT)
            mac_reads = 0

            def emulate(
                command: list[str],
                **_: object,
            ) -> subprocess.CompletedProcess[str]:
                nonlocal mac_reads
                if "read-mac" in command:
                    mac_reads += 1
                    mac = TEST_MAC if mac_reads == 1 else "00:11:22:33:44:55"
                    return subprocess.CompletedProcess(
                        command, 0, f"MAC: {mac}\n", ""
                    )
                if "read-flash" in command:
                    offset = int(command[-3], 0)
                    size = int(command[-2], 0)
                    content = table if offset == 0x8000 else bytes(size)
                    Path(command[-1]).write_bytes(content)
                return subprocess.CompletedProcess(command, 0, "", "")

            with mock.patch.object(
                migrate, "_bounded_command", side_effect=emulate
            ) as bounded:
                with self.assertRaisesRegex(ProvisionError, "device MAC changed"):
                    migrate.provision(
                        plan,
                        port="/dev/cu.usbmodem-test",
                        evidence_dir=root / "device-changed",
                        timeout_seconds=1,
                        allow_blank_device=False,
                    )

            commands = [call.args[0] for call in bounded.call_args_list]
            self.assertFalse(
                any("erase-region" in command for command in commands)
            )
            self.assertFalse(
                any("write-flash" in command for command in commands)
            )

    def test_keyboard_interrupt_terminates_mutation_and_marks_unknown(self) -> None:
        process = mock.Mock(pid=1234)
        process.communicate.side_effect = [
            KeyboardInterrupt(),
            ("partial write evidence\n", None),
        ]
        with tempfile.TemporaryDirectory() as directory, mock.patch.object(
            migrate.subprocess, "Popen", return_value=process
        ), mock.patch.object(migrate.os, "killpg") as killpg:
            log_path = Path(directory) / "write.log"
            with self.assertRaisesRegex(
                migrate.OutcomeUnknown,
                "outcome_unknown: command was interrupted",
            ):
                migrate._bounded_command(
                    ["esptool", "write-flash"],
                    log_path=log_path,
                    timeout_seconds=1,
                    mutation=True,
                )

            self.assertEqual("partial write evidence\n", log_path.read_text())
            killpg.assert_called_once_with(
                1234, migrate.signal.SIGTERM
            )

    def test_successful_no_reset_command_allows_usb_to_reenumerate(self) -> None:
        process = mock.Mock(pid=1234, returncode=0)
        process.communicate.return_value = ("MAC: aa:bb:cc:dd:ee:ff\n", None)
        command = [
            "esptool",
            "--port",
            "/dev/cu.usbmodem-test",
            "--after",
            "no-reset",
            "read-mac",
        ]
        with tempfile.TemporaryDirectory() as directory, mock.patch.object(
            migrate.subprocess, "Popen", return_value=process
        ), mock.patch.object(
            migrate, "_wait_for_no_reset_serial_port"
        ) as wait_for_port:
            migrate._bounded_command(
                command,
                log_path=Path(directory) / "read-mac.log",
                timeout_seconds=1,
                mutation=False,
            )

        wait_for_port.assert_called_once_with(command)

    def test_no_reset_serial_wait_requires_stable_reenumeration(self) -> None:
        command = [
            "esptool",
            "--port",
            "/dev/cu.usbmodem-test",
            "--after",
            "no-reset",
            "read-mac",
        ]
        with mock.patch.object(
            migrate.time,
            "monotonic",
            side_effect=[0.0, 0.1, 0.4, 0.7, 0.95],
        ), mock.patch.object(
            migrate.time, "sleep"
        ) as sleep, mock.patch.object(
            migrate.Path,
            "exists",
            side_effect=[True, False, True, True],
        ):
            migrate._wait_for_no_reset_serial_port(
                command,
                delay_seconds=0.0,
                timeout_seconds=1.0,
                stable_seconds=0.2,
                poll_seconds=0.01,
            )

        self.assertGreaterEqual(sleep.call_count, 3)

    def test_no_reset_serial_wait_fails_closed_when_port_stays_absent(self) -> None:
        command = [
            "esptool",
            "--port",
            "/dev/cu.usbmodem-test",
            "--after",
            "no-reset",
            "write-flash",
        ]
        with mock.patch.object(
            migrate.time,
            "monotonic",
            side_effect=[0.0, 0.1, 0.5, 1.1],
        ), mock.patch.object(
            migrate.time, "sleep"
        ), mock.patch.object(
            migrate.Path, "exists", return_value=False
        ), self.assertRaisesRegex(
            migrate.ProvisionError,
            "serial port did not re-enumerate stably",
        ):
            migrate._wait_for_no_reset_serial_port(
                command,
                delay_seconds=0.0,
                timeout_seconds=1.0,
                stable_seconds=0.2,
                poll_seconds=0.01,
            )

    def test_post_erase_port_timeout_is_unknown_without_write_retry(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, recovery = write_build_pair(root)
            plan = migrate.load_build_plan(application, recovery)
            evidence = root / "post-erase-port-timeout"

            def emulate(
                command: list[str],
                **_: object,
            ) -> subprocess.CompletedProcess[str]:
                if "read-mac" in command:
                    return subprocess.CompletedProcess(
                        command, 0, TEST_MAC_OUTPUT, ""
                    )
                if "read-flash" in command:
                    Path(command[-1]).write_bytes(
                        b"\xff" * migrate.PARTITION_TABLE_SIZE
                    )
                    return subprocess.CompletedProcess(command, 0, "", "")
                if "erase-region" in command:
                    raise ProvisionError(
                        "serial port did not re-enumerate stably within 5s"
                    )
                return subprocess.CompletedProcess(command, 0, "", "")

            with mock.patch.object(
                migrate, "_bounded_command", side_effect=emulate
            ) as bounded:
                with self.assertRaisesRegex(
                    migrate.OutcomeUnknown,
                    "outcome_unknown: provisioning failed after",
                ):
                    migrate.provision(
                        plan,
                        port="/dev/cu.usbmodem-test",
                        evidence_dir=evidence,
                        timeout_seconds=1,
                        allow_blank_device=True,
                    )

            commands = [call.args[0] for call in bounded.call_args_list]
            self.assertEqual(
                1, sum("erase-region" in command for command in commands)
            )
            self.assertFalse(
                any("write-flash" in command for command in commands)
            )
            marker = json.loads(
                (evidence / "failed-after-mutation.json").read_text()
            )
            self.assertEqual("unknown", marker["outcome"])
            self.assertTrue(marker["mutation_started"])
            self.assertFalse(marker["replay_allowed"])

    def test_keyboard_interrupt_after_erase_marks_whole_plan_unknown(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, recovery = write_build_pair(root)
            plan = migrate.load_build_plan(application, recovery)
            evidence = root / "interrupted-after-erase"

            def emulate(
                command: list[str],
                **_: object,
            ) -> subprocess.CompletedProcess[str]:
                if "read-mac" in command:
                    return subprocess.CompletedProcess(
                        command, 0, TEST_MAC_OUTPUT, ""
                    )
                if "read-flash" in command:
                    Path(command[-1]).write_bytes(
                        b"\xff" * migrate.PARTITION_TABLE_SIZE
                    )
                return subprocess.CompletedProcess(command, 0, "", "")

            with mock.patch.object(
                migrate, "_bounded_command", side_effect=emulate
            ) as bounded, mock.patch.object(
                migrate,
                "_require_device_mac",
                side_effect=(None, KeyboardInterrupt()),
            ):
                with self.assertRaisesRegex(
                    migrate.OutcomeUnknown,
                    "outcome_unknown: provisioning was interrupted after",
                ):
                    migrate.provision(
                        plan,
                        port="/dev/cu.usbmodem-test",
                        evidence_dir=evidence,
                        timeout_seconds=1,
                        allow_blank_device=True,
                    )

            commands = [call.args[0] for call in bounded.call_args_list]
            self.assertTrue(any("erase-region" in command for command in commands))
            self.assertFalse(any("write-flash" in command for command in commands))
            marker = json.loads((evidence / "interrupted.json").read_text())
            self.assertEqual("unknown", marker["outcome"])
            self.assertTrue(marker["mutation_started"])
            self.assertFalse(marker["replay_allowed"])
            self.assertEqual(
                0o600,
                stat.S_IMODE((evidence / "interrupted.json").stat().st_mode),
            )

    def test_command_interrupt_during_post_erase_mac_read_is_unknown(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, recovery = write_build_pair(root)
            plan = migrate.load_build_plan(application, recovery)
            evidence = root / "interrupted-in-post-erase-read"
            original_bounded_command = migrate._bounded_command
            erase_seen = False

            def emulate(
                command: list[str],
                **kwargs: object,
            ) -> subprocess.CompletedProcess[str]:
                nonlocal erase_seen
                if "erase-region" in command:
                    erase_seen = True
                    return subprocess.CompletedProcess(command, 0, "", "")
                if "read-mac" in command and erase_seen:
                    process = mock.Mock(pid=1234)
                    process.communicate.side_effect = [
                        KeyboardInterrupt(),
                        ("post-erase MAC read interrupted\n", None),
                    ]
                    with mock.patch.object(
                        migrate.subprocess,
                        "Popen",
                        return_value=process,
                    ), mock.patch.object(migrate.os, "killpg"):
                        return original_bounded_command(command, **kwargs)
                if "read-mac" in command:
                    return subprocess.CompletedProcess(
                        command, 0, TEST_MAC_OUTPUT, ""
                    )
                if "read-flash" in command:
                    Path(command[-1]).write_bytes(
                        b"\xff" * migrate.PARTITION_TABLE_SIZE
                    )
                return subprocess.CompletedProcess(command, 0, "", "")

            with mock.patch.object(
                migrate, "_bounded_command", side_effect=emulate
            ) as bounded:
                with self.assertRaisesRegex(
                    migrate.OutcomeUnknown,
                    "outcome_unknown: provisioning was interrupted after",
                ):
                    migrate.provision(
                        plan,
                        port="/dev/cu.usbmodem-test",
                        evidence_dir=evidence,
                        timeout_seconds=1,
                        allow_blank_device=True,
                    )

            commands = [call.args[0] for call in bounded.call_args_list]
            self.assertTrue(any("erase-region" in command for command in commands))
            self.assertFalse(any("write-flash" in command for command in commands))
            marker = json.loads((evidence / "interrupted.json").read_text())
            self.assertEqual("unknown", marker["outcome"])
            self.assertTrue(marker["mutation_started"])
            self.assertFalse(marker["replay_allowed"])

    def test_command_timeout_during_post_erase_mac_read_is_unknown(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, recovery = write_build_pair(root)
            plan = migrate.load_build_plan(application, recovery)
            evidence = root / "timed-out-in-post-erase-read"
            original_bounded_command = migrate._bounded_command
            erase_seen = False

            def emulate(
                command: list[str],
                **kwargs: object,
            ) -> subprocess.CompletedProcess[str]:
                nonlocal erase_seen
                if "erase-region" in command:
                    erase_seen = True
                    return subprocess.CompletedProcess(command, 0, "", "")
                if "read-mac" in command and erase_seen:
                    process = mock.Mock(pid=1234)
                    process.communicate.side_effect = [
                        subprocess.TimeoutExpired(command, 1),
                        ("post-erase MAC read timed out\n", None),
                    ]
                    with mock.patch.object(
                        migrate.subprocess,
                        "Popen",
                        return_value=process,
                    ), mock.patch.object(migrate.os, "killpg"):
                        return original_bounded_command(command, **kwargs)
                if "read-mac" in command:
                    return subprocess.CompletedProcess(
                        command, 0, TEST_MAC_OUTPUT, ""
                    )
                if "read-flash" in command:
                    Path(command[-1]).write_bytes(
                        b"\xff" * migrate.PARTITION_TABLE_SIZE
                    )
                return subprocess.CompletedProcess(command, 0, "", "")

            with mock.patch.object(
                migrate, "_bounded_command", side_effect=emulate
            ) as bounded:
                with self.assertRaisesRegex(
                    migrate.OutcomeUnknown,
                    "outcome_unknown: provisioning failed after",
                ):
                    migrate.provision(
                        plan,
                        port="/dev/cu.usbmodem-test",
                        evidence_dir=evidence,
                        timeout_seconds=1,
                        allow_blank_device=True,
                    )

            commands = [call.args[0] for call in bounded.call_args_list]
            self.assertTrue(any("erase-region" in command for command in commands))
            self.assertFalse(any("write-flash" in command for command in commands))
            marker_path = evidence / "failed-after-mutation.json"
            marker = json.loads(marker_path.read_text())
            self.assertEqual("unknown", marker["outcome"])
            self.assertTrue(marker["mutation_started"])
            self.assertFalse(marker["replay_allowed"])
            self.assertEqual("ProvisionError", marker["error_type"])
            self.assertEqual(0o600, stat.S_IMODE(marker_path.stat().st_mode))

    def test_keyboard_interrupt_before_mutation_is_deterministic(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            application, recovery = write_build_pair(root)
            plan = migrate.load_build_plan(application, recovery)
            evidence = root / "interrupted-before-mutation"
            with mock.patch.object(
                migrate,
                "_read_device_mac",
                side_effect=KeyboardInterrupt(),
            ):
                with self.assertRaisesRegex(
                    ProvisionError,
                    "interrupted before any mutating command began",
                ) as raised:
                    migrate.provision(
                        plan,
                        port="/dev/cu.usbmodem-test",
                        evidence_dir=evidence,
                        timeout_seconds=1,
                        allow_blank_device=False,
                    )
            self.assertNotIsInstance(
                raised.exception, migrate.OutcomeUnknown
            )
            marker = json.loads((evidence / "interrupted.json").read_text())
            self.assertEqual("not-started", marker["outcome"])
            self.assertFalse(marker["mutation_started"])
            self.assertFalse(marker["replay_allowed"])

    def test_release_scripts_check_the_utils_recovery_plan_and_flash_guards(
        self,
    ) -> None:
        for filename in ("test_firmware_builds.sh", "test_product_firmware_release.sh"):
            script = Path(__file__).with_name(filename)
            text = script.read_text(encoding="utf-8")
            with self.subTest(script=filename):
                # Every release checks the build against the reviewed utils
                # Recovery; --with-recovery stays accepted but changes nothing.
                self.assertRegex(
                    text,
                    r"migrate_to_utils_recovery\.py\" \\\n"
                    r"\s+--application-build \S+ --check-build",
                )
                self.assertIn("--with-recovery) ;;", text)
                self.assertNotIn("WITH_RECOVERY", text)
                self.assertNotIn("--profile recovery", text)
                self.assertNotIn("RECOVERY_SOURCE_ROOT", text)
                self.assertNotIn("CANDIDATE_SOURCE_ROOT", text)
                self.assertIn("verify_sdkconfig.py", text)
                self.assertIn("verify_retained_recovery_flash_guard.py", text)
                self.assertNotRegex(text, r"\bidf\.py\b.*\bflash\b")



if __name__ == "__main__":
    unittest.main()
