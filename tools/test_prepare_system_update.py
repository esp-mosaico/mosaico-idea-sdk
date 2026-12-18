#!/usr/bin/env python3
"""Host tests for the esp-mosaico-utils System Update bundle preparer."""

from __future__ import annotations

import ast
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import prepare_system_update as prepare
from mosaico_utils_paths import PRODUCT_CONTRACT, RECOVERY_PARTITIONS_CSV, TOOLS_PY_ROOT, UTILS_ROOT
from mosaico_wake_model import model_seal


ROOT = Path(__file__).resolve().parents[1]
FRAMEWORK_CSV = ROOT / "partitions.csv"
RECOVERY_CSV = RECOVERY_PARTITIONS_CSV


class PrepareSystemUpdateTests(unittest.TestCase):
    def test_rejects_idf_subtype_as_the_application_label(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            csv = root / 'old-label.csv'
            csv.write_text(FRAMEWORK_CSV.read_text().replace('main_app,', 'ota_0,'))
            with self.assertRaisesRegex(ValueError, 'Recovery requires.*main_app'):
                self.run_preparer(root, partition_csv=csv)

    def run_preparer(self, root: Path, *extra: str,
                     partition_csv: Path = FRAMEWORK_CSV,
                     application_seal: bytes = b"") -> Path:
        table = root / "partition-table.bin"
        table.write_bytes(b"\xaa" * 3072)
        application = root / "app.bin"
        application.write_bytes(b"\xe9app" + application_seal)
        stage = root / "stage"
        argv = [
            "prepare_system_update.py",
            "--partition-csv", str(partition_csv),
            "--recovery-partition-csv", str(RECOVERY_CSV),
            "--partition-table", str(table),
            "--application", str(application),
            "--stage-dir", str(stage),
            "--release", "8.0.0",
            *extra,
        ]
        with mock.patch.object(sys, "argv", argv):
            self.assertEqual(0, prepare.main())
        return stage

    def data_image(self, root: Path, label: str, size: int = 16) -> str:
        path = root / f"{label}-image.bin"
        path.write_bytes(bytes([len(label)]) * size)
        return f"{label}={path}"

    def packed_model(self, root: Path) -> Path:
        path = root / "srmodels.bin"
        payload = b"wake weights"
        path.write_bytes(
            struct.pack("<I32sI32sII", 1, b"wn_test", 1, b"weights", 80, len(payload))
            + payload
        )
        return path

    def test_application_label_matches_the_pinned_recovery(self) -> None:
        def application_labels(path: Path) -> list[str]:
            return [label for label, part in prepare.read_layout(path).items()
                    if part.type == "app" and part.subtype == "ota_0"]
        self.assertEqual(application_labels(RECOVERY_CSV),
                         application_labels(FRAMEWORK_CSV))

    def test_framework_table_starts_with_the_recovery_prefix(self) -> None:
        layout = prepare.read_layout(FRAMEWORK_CSV)
        recovery = prepare.read_layout(RECOVERY_CSV)
        prepare.check_recovery_prefix(layout, recovery)
        self.assertEqual(
            list(prepare.RECOVERY_PREFIX), list(recovery)[: len(prepare.RECOVERY_PREFIX)]
        )

    def test_bundle_manifest_lists_table_application_and_data(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            model = self.packed_model(root)
            stage = self.run_preparer(
                root, "--data", f"model={model}",
                "--data", self.data_image(root, "font"),
                "--data", self.data_image(root, "product_assets"),
                application_seal=model_seal(model.read_bytes()),
            )
            manifest = json.loads((stage / "manifest.json").read_text())
            expected_layout = hashlib.sha256(
                (b"\xaa" * 3072).ljust(0x1000, b"\xff")
            ).hexdigest()

        self.assertEqual("esp-iris-system-update/0.2", manifest["schema"])
        self.assertEqual("0.3.0", manifest["minimum_recovery_version"])
        self.assertEqual(prepare.MINIMUM_RECOVERY_VERSION, manifest["minimum_recovery_version"])
        self.assertEqual(expected_layout, manifest["target_layout_sha256"])
        self.assertEqual(
            [
                ("partition_table", 0x8000, "partition-table.bin"),
                ("application", 0x210000, "ota_0.bin"),
                ("data", 0x910000, "model.bin"),
                ("data", 0x970000, "font.bin"),
                ("data", 0xD10000, "product_assets.bin"),
            ],
            [(c["kind"], c["target_offset"], c["file"])
             for c in manifest["components"]],
        )

    def test_bundle_rejects_payload_corruption_with_intact_metadata(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            model = self.packed_model(root)
            data = model.read_bytes()
            seal = model_seal(data)
            model.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))
            with self.assertRaisesRegex(ValueError, "does not match the application seal"):
                self.run_preparer(root, "--data", f"model={model}", application_seal=seal)

    def test_bundle_rejects_missing_and_unsealed_models(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            model = self.packed_model(root)
            with self.assertRaisesRegex(ValueError, "requires its sealed WakeNet model"):
                self.run_preparer(root, application_seal=model_seal(model.read_bytes()))
            with self.assertRaisesRegex(ValueError, "does not match the application seal"):
                self.run_preparer(root, "--data", f"model={model}")

    def test_seal_rejects_erased_and_truncated_model_images(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            model = self.packed_model(Path(directory)).read_bytes()
            for data in (b"\xff" * len(model), model[:-1]):
                with self.subTest(size=len(data)), self.assertRaisesRegex(ValueError, "model"):
                    model_seal(data)

    def test_seal_rejects_a_pack_that_changed_before_sealing(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            data = self.packed_model(root).read_bytes()
            source = root / "wn_test" / "weights"
            source.parent.mkdir()
            source.write_bytes(b"wake weights")
            self.assertEqual(model_seal(data), model_seal(data, source_dir=root))
            with self.assertRaisesRegex(ValueError, "payload differs from its source"):
                model_seal(data[:-1] + bytes([data[-1] ^ 1]), source_dir=root)

    def test_wake_enabled_config_rejects_missing_partition_and_packer_target(self) -> None:
        cmake = shutil.which("cmake")
        self.assertIsNotNone(cmake)
        for wake, capacity, error in (
            ("OFF", "", None),
            ("ON", "", "requires the 'model' partition"),
            ("ON", "0x60000", "requires ESP-SR's srmodels_bin target"),
        ):
            with self.subTest(wake=wake, capacity=capacity), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                (root / "CMakeLists.txt").write_text(
                    "cmake_minimum_required(VERSION 3.22)\nproject(WakeProbe NONE)\n"
                    f'set(CONFIG_MOSAICO_WAKE_WORD_ENABLE {wake})\n'
                    "set(CONFIG_PARTITION_TABLE_CUSTOM ON)\n"
                    "function(partition_table_get_partition_info variable query field)\n"
                    f'  set(${{variable}} "{capacity}" PARENT_SCOPE)\n'
                    "endfunction()\n"
                    f'include("{ROOT}/cmake/mosaico_wake_model.cmake")\n'
                    "mosaico_add_wake_model_contract(not_used)\n",
                    encoding="utf-8",
                )
                result = subprocess.run([cmake, "-S", root, "-B", root / "build"],
                                        capture_output=True, text=True)
                if error:
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(error, result.stderr)
                else:
                    self.assertEqual(result.returncode, 0, result.stderr)

    def test_update_contract_matches_the_pinned_gateway_and_recovery(self) -> None:
        utils = UTILS_ROOT
        gateway = utils / "ESP-Iris/components/esp_iris/tools/iris_gateway/system_update.py"
        definitions = ast.parse(gateway.read_text(encoding="utf-8"))
        schemas = [ast.literal_eval(node.value) for node in definitions.body
                   if isinstance(node, ast.Assign)
                   and any(isinstance(target, ast.Name) and target.id == "SYSTEM_UPDATE_SCHEMA"
                           for target in node.targets)]
        self.assertEqual(schemas, [prepare.SYSTEM_UPDATE_SCHEMA])
        contract = json.loads(PRODUCT_CONTRACT.read_text(encoding="utf-8"))
        self.assertEqual(contract["minimum_recovery_version"], prepare.MINIMUM_RECOVERY_VERSION)
        self.assertTrue((TOOLS_PY_ROOT / "mosaico_cli" / "recovery_feed.py").is_file())
        sys.path.insert(0, str(TOOLS_PY_ROOT))
        try:
            from mosaico_cli.product_contract import MINIMUM_RECOVERY_VERSION as cli_min
        finally:
            if sys.path and sys.path[0] == str(TOOLS_PY_ROOT):
                sys.path.pop(0)
        self.assertEqual(cli_min, prepare.MINIMUM_RECOVERY_VERSION)
        kconfig = (utils / "ESP-Iris/components/esp_iris/Kconfig").read_text(encoding="utf-8")
        kconfig_match = re.search(
            r"(?ms)^config ESP_IRIS_SYSTEM_UPDATE_MAX_COMPONENTS\b.*?(?=^\S|\Z)",
            kconfig,
        )
        self.assertIsNotNone(kconfig_match)
        range_match = re.search(
            r"^\s+range\s+(\d+)\s+(\d+)\s*$", kconfig_match.group(0), re.MULTILINE
        )
        self.assertIsNotNone(range_match)
        self.assertLessEqual(int(range_match.group(1)), prepare.RECOVERY_MAX_COMPONENTS)
        self.assertGreaterEqual(int(range_match.group(2)), prepare.RECOVERY_MAX_COMPONENTS)
        for candidate in (
            utils / "vibe-mode/sdkconfig.defaults",
            utils / "esp-mosaico-vibe-mode/firmware/vibe-mode/sdkconfig.recovery.defaults",
        ):
            if candidate.is_file():
                self.assertIn(
                    f"CONFIG_ESP_IRIS_SYSTEM_UPDATE_MAX_COMPONENTS={prepare.RECOVERY_MAX_COMPONENTS}",
                    candidate.read_text(encoding="utf-8").splitlines(),
                )

    def test_minimum_recovery_version_override(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            stage = self.run_preparer(root, "--minimum-recovery-version", "0.5.1")
            manifest = json.loads((stage / "manifest.json").read_text())
        self.assertEqual("0.5.1", manifest["minimum_recovery_version"])

    def test_seven_data_images_exceed_the_recovery_limit(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            extra = []
            for index in range(7):
                extra.extend(("--data", self.data_image(root, f"resource{index}")))
            with self.assertRaisesRegex(ValueError, "8 components"):
                self.run_preparer(root, *extra)

    def test_data_must_target_a_writable_resource_partition(self) -> None:
        for label in ("nvs", "sysmeta", "vibe_mode", "missing"):
            with self.subTest(label=label), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                with self.assertRaisesRegex(ValueError, "writable application resource"):
                    self.run_preparer(root, "--data", self.data_image(root, label))

    def test_data_must_fit_its_partition(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with self.assertRaisesRegex(ValueError, "capacity"):
                self.run_preparer(
                    root, "--data", self.data_image(root, "model", 0x60001)
                )

    def test_a_different_recovery_prefix_is_refused(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            shifted = root / "partitions.csv"
            shifted.write_text(
                FRAMEWORK_CSV.read_text(encoding="utf-8").replace(
                    "0x1c0000", "0x1b0000"
                ),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "Recovery requires"):
                self.run_preparer(root, partition_csv=shifted)


if __name__ == "__main__":
    unittest.main()
