#!/usr/bin/env python3
"""Host-only tests for product generation and manifest validation."""

from __future__ import annotations

import copy
import json
import os
import re
import shutil
import shlex
import subprocess
import sys
import tempfile
import unittest
from datetime import date
from pathlib import Path
from unittest import mock

import new_mosaico_product
import verify_release_metadata as release_metadata
from new_mosaico_product import (
    DEFAULT_TEMPLATE,
    REPOSITORY_ROOT,
    BaselineGitInfo,
    format_baseline_pin_report,
    generate_product,
    inspect_baseline_git,
)
from verify_release_metadata import ReleaseMetadataError, verify_release_metadata
from validate_product_manifest import (
    emit_cmake,
    emit_product_contract,
    font_coverage_warnings,
    validate_manifest,
)
from verify_product_baseline import BaselineVerificationError, verify_product_baseline
from verify_product_version_metadata import (
    ProductVersionMetadataError,
    verify_product_version_metadata,
)
from verify_release_environment import (
    ReleaseEnvironmentError,
    verify_release_environment,
)
from verify_sdkconfig import (
    FORBIDDEN as FORBIDDEN_SDKCONFIG,
    PRODUCT_HOGP_FORBIDDEN,
    PRODUCT_HOGP_REQUIRED,
    PRODUCT_NIMBLE_FORBIDDEN,
    PRODUCT_NIMBLE_REQUIRED,
    PRODUCT_NIMBLE_WIFI_REMOTE_REQUIRED,
    REQUIRED as REQUIRED_SDKCONFIG,
    WIFI_REMOTE_REQUIRED,
    verification_failures,
)
from verify_product_ui_font_coverage import (
    c_string_text,
    safe_scan_directory,
    safe_source_path,
)
from materialize_product_release import (
    ProductReleaseSourceError,
    materialize_product_release,
)


ROOT = Path(__file__).resolve().parents[1]
EXAMPLE_MANIFEST = ROOT / "examples" / "product_template" / "product.json"
TEMPLATE_RELEASE_VERSION_MATCH = re.search(
    r'^set\(PROJECT_VER "([0-9]+\.[0-9]+\.[0-9]+)"\)$',
    (DEFAULT_TEMPLATE / "CMakeLists.txt").read_text(encoding="utf-8"),
    re.MULTILINE,
)
if TEMPLATE_RELEASE_VERSION_MATCH is None:
    raise RuntimeError("cannot find product template PROJECT_VER for release tests")
TEMPLATE_RELEASE_VERSION = TEMPLATE_RELEASE_VERSION_MATCH.group(1)
TEMPLATE_RELEASE_PARTS = tuple(
    int(part) for part in TEMPLATE_RELEASE_VERSION.split(".")
)
TEMPLATE_NEXT_RELEASE_VERSION = (
    f"{TEMPLATE_RELEASE_PARTS[0]}.{TEMPLATE_RELEASE_PARTS[1]}."
    f"{TEMPLATE_RELEASE_PARTS[2] + 1}"
)
TEMPLATE_RELEASE_HEADING_MATCH = re.search(
    rf"^## {re.escape(TEMPLATE_RELEASE_VERSION)} — "
    r"([0-9]{4}-[0-9]{2}-[0-9]{2})$",
    (DEFAULT_TEMPLATE / "CHANGELOG.md").read_text(encoding="utf-8"),
    re.MULTILINE,
)
if TEMPLATE_RELEASE_HEADING_MATCH is None:
    raise RuntimeError("cannot find current product template changelog heading")
TEMPLATE_RELEASE_DATE = TEMPLATE_RELEASE_HEADING_MATCH.group(1)
TEMPLATE_RELEASE_HEADING = (
    f"## {TEMPLATE_RELEASE_VERSION} — {TEMPLATE_RELEASE_DATE}"
)
ROOT_RELEASE_VERSION_MATCH = re.search(
    r'^set\(PROJECT_VER "([0-9]+\.[0-9]+\.[0-9]+)"\)$',
    (ROOT / "CMakeLists.txt").read_text(encoding="utf-8"),
    re.MULTILINE,
)
if ROOT_RELEASE_VERSION_MATCH is None:
    raise RuntimeError("cannot find root PROJECT_VER for release tests")
ROOT_RELEASE_VERSION = ROOT_RELEASE_VERSION_MATCH.group(1)
ROOT_RELEASE_PARTS = tuple(int(part) for part in ROOT_RELEASE_VERSION.split("."))
ROOT_NEXT_RELEASE_VERSION = (
    f"{ROOT_RELEASE_PARTS[0]}.{ROOT_RELEASE_PARTS[1]}."
    f"{ROOT_RELEASE_PARTS[2] + 1}"
)
ROOT_RELEASE_HEADING_MATCH = re.search(
    rf"^## {re.escape(ROOT_RELEASE_VERSION)} — ([0-9]{{4}}-[0-9]{{2}}-[0-9]{{2}})$",
    (ROOT / "CHANGELOG.md").read_text(encoding="utf-8"),
    re.MULTILINE,
)
if ROOT_RELEASE_HEADING_MATCH is None:
    raise RuntimeError("cannot find current root release changelog heading")
ROOT_RELEASE_DATE = ROOT_RELEASE_HEADING_MATCH.group(1)
RELEASE_METADATA_PATHS = (
    "CMakeLists.txt",
    "sdkconfig.mosaico.defaults",
    "README.md",
    "CHANGELOG.md",
    "components/mosaico_core/idf_component.yml",
    "components/mosaico_core/include/mosaico_runtime.h",
    "components/mosaico_core/include/mosaico_product.h",
    "examples/product_template/CMakeLists.txt",
    "examples/product_template/CHANGELOG.md",
    "examples/product_template/partitions.csv",
    "examples/product_template/product.json",
    "examples/product_template/sdkconfig.defaults",
    "examples/product_template/main/CMakeLists.txt",
    "examples/product_template/main/idf_component.yml",
    "examples/product_template/main/main.c",
    "schemas/mosaico-product.schema.json",
    "tools/validate_product_manifest.py",
)
BASELINE_SDKCONFIG = {
    **REQUIRED_SDKCONFIG,
    **WIFI_REMOTE_REQUIRED,
    "CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MS": "512",
}
PRODUCT_NIMBLE_SDKCONFIG = {
    **REQUIRED_SDKCONFIG,
    **PRODUCT_NIMBLE_REQUIRED,
    **PRODUCT_NIMBLE_WIFI_REMOTE_REQUIRED,
    "CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MS": "512",
}


class SdkconfigVerificationTests(unittest.TestCase):
    def test_performance_telemetry_is_optional(self) -> None:
        quiet = dict(BASELINE_SDKCONFIG)
        quiet.pop("CONFIG_MOSAICO_BOARD_PERF_TELEMETRY", None)
        self.assertEqual([], verification_failures(quiet))
        diagnostic = {**quiet, "CONFIG_MOSAICO_BOARD_PERF_TELEMETRY": "1"}
        self.assertEqual([], verification_failures(diagnostic))

    def test_experimental_barge_options_stay_out_of_release_profile(self) -> None:
        hidden_tuning = (
            "CONFIG_MOSAICO_WAKE_BARGE_WARMUP_MS",
            "CONFIG_MOSAICO_WAKE_BARGE_MIN_SPEECH_MS",
            "CONFIG_MOSAICO_WAKE_BARGE_MAX_GAP_MS",
            "CONFIG_MOSAICO_WAKE_BARGE_ABS_LEVEL",
            "CONFIG_MOSAICO_WAKE_BARGE_ECHO_MARGIN",
        )
        for name in hidden_tuning:
            with self.subTest(name=name):
                self.assertNotIn(name, REQUIRED_SDKCONFIG)

        self.assertIn(
            "CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE",
            FORBIDDEN_SDKCONFIG,
        )
        self.assertIn(
            "CONFIG_MOSAICO_WAKE_BARGE_CORRELATION_TELEMETRY",
            FORBIDDEN_SDKCONFIG,
        )
        self.assertEqual([], verification_failures(dict(BASELINE_SDKCONFIG)))

    def test_hardware_qualified_static_psram_timing_profile(self) -> None:
        # [MOSAICO] The S31 trains memory timing in hardware (DQS); the base
        # profile passes without any temperature-retuning configuration. The
        # legacy MOSAICO_BOARD_REQUIRE_DYNAMIC_PSRAM_TIMING option is gone, so
        # only the plain profile is exercised here.
        self.assertEqual([], verification_failures(dict(BASELINE_SDKCONFIG)))

    def test_release_critical_timing_and_legacy_cache_values_are_exact(self) -> None:
        wrong_hz = dict(BASELINE_SDKCONFIG)
        wrong_hz["CONFIG_FREERTOS_HZ"] = "100"
        failures = verification_failures(wrong_hz)
        self.assertTrue(
            any("CONFIG_FREERTOS_HZ" in failure for failure in failures),
            failures,
        )

        realtime_disabled = dict(BASELINE_SDKCONFIG)
        realtime_disabled.pop("CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE")
        failures = verification_failures(realtime_disabled)
        self.assertTrue(
            any(
                "CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE" in failure
                for failure in failures
            ),
            failures,
        )

        unsafe_speech_barge = dict(BASELINE_SDKCONFIG)
        unsafe_speech_barge["CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE"] = "1"
        failures = verification_failures(unsafe_speech_barge)
        self.assertTrue(
            any(
                "CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE" in failure
                for failure in failures
            ),
            failures,
        )

        unsafe_correlation = dict(BASELINE_SDKCONFIG)
        unsafe_correlation[
            "CONFIG_MOSAICO_WAKE_BARGE_CORRELATION_TELEMETRY"
        ] = "1"
        failures = verification_failures(unsafe_correlation)
        self.assertTrue(
            any(
                "CONFIG_MOSAICO_WAKE_BARGE_CORRELATION_TELEMETRY" in failure
                for failure in failures
            ),
            failures,
        )

        missing_gsp_psram_stack = dict(BASELINE_SDKCONFIG)
        missing_gsp_psram_stack.pop("CONFIG_ESP_GSP_RENDER_TASK_STACK_PSRAM")
        failures = verification_failures(missing_gsp_psram_stack)
        self.assertTrue(
            any(
                "CONFIG_ESP_GSP_RENDER_TASK_STACK_PSRAM" in failure
                for failure in failures
            ),
            failures,
        )

        low_cost_afe = dict(BASELINE_SDKCONFIG)
        low_cost_afe.pop("CONFIG_MOSAICO_AFE_HIGH_PERF")
        failures = verification_failures(low_cost_afe)
        self.assertTrue(
            any(
                "CONFIG_MOSAICO_AFE_HIGH_PERF" in failure
                for failure in failures
            ),
            failures,
        )

        undersized_afe_stack = dict(BASELINE_SDKCONFIG)
        undersized_afe_stack[
            "CONFIG_MOSAICO_AFE_FETCH_TASK_STACK_SIZE"
        ] = "3072"
        failures = verification_failures(undersized_afe_stack)
        self.assertTrue(
            any(
                "CONFIG_MOSAICO_AFE_FETCH_TASK_STACK_SIZE" in failure
                for failure in failures
            ),
            failures,
        )

        undersized_legacy_cache = dict(BASELINE_SDKCONFIG)
        undersized_legacy_cache["CONFIG_ESP_WIFI_CACHE_TX_BUFFER_NUM"] = "31"
        failures = verification_failures(undersized_legacy_cache)
        self.assertTrue(
            any(
                "CONFIG_ESP_WIFI_CACHE_TX_BUFFER_NUM" in failure
                for failure in failures
            ),
            failures,
        )

    def test_s31_remote_wifi_split_is_validated_independently(self) -> None:
        missing_remote = dict(REQUIRED_SDKCONFIG)
        failures = verification_failures(missing_remote)
        self.assertTrue(
            any(
                "CONFIG_WIFI_RMT_STATIC_RX_BUFFER_NUM" in failure
                for failure in failures
            ),
            failures,
        )

        defines = dict(BASELINE_SDKCONFIG)
        self.assertEqual([], verification_failures(defines))
        self.assertEqual("20", defines["CONFIG_ESP_WIFI_STATIC_TX_BUFFER_NUM"])
        self.assertEqual("16", defines["CONFIG_WIFI_RMT_STATIC_TX_BUFFER_NUM"])

        undersized_remote_cache = dict(defines)
        undersized_remote_cache["CONFIG_WIFI_RMT_CACHE_TX_BUFFER_NUM"] = "31"
        failures = verification_failures(undersized_remote_cache)
        self.assertTrue(
            any(
                "CONFIG_WIFI_RMT_CACHE_TX_BUFFER_NUM" in failure
                for failure in failures
            ),
            failures,
        )

        normalized_remote_tx = dict(defines)
        normalized_remote_tx["CONFIG_WIFI_RMT_STATIC_TX_BUFFER_NUM"] = "20"
        failures = verification_failures(normalized_remote_tx)
        self.assertTrue(
            any(
                "CONFIG_WIFI_RMT_STATIC_TX_BUFFER_NUM" in failure
                for failure in failures
            ),
            failures,
        )

    def test_provisioning_wifi_requirements_are_pinned(self) -> None:
        required_for_provisioning = (
            "CONFIG_ESP_WIFI_NVS_ENABLED",
            "CONFIG_ESP_WIFI_SOFTAP_SUPPORT",
            "CONFIG_WIFI_RMT_NVS_ENABLED",
            "CONFIG_WIFI_RMT_SOFTAP_SUPPORT",
            "CONFIG_LWIP_DHCPS",
        )
        for name in required_for_provisioning:
            with self.subTest(name=name):
                missing = dict(BASELINE_SDKCONFIG)
                missing.pop(name)
                failures = verification_failures(missing)
                self.assertTrue(
                    any(name in failure for failure in failures), failures
                )

    def test_followup_energy_levels_require_a_rejection_band(self) -> None:
        defines = dict(BASELINE_SDKCONFIG)
        defines["CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MAX_LEVEL"] = "128"
        defines["CONFIG_MOSAICO_WAKE_FOLLOWUP_ABS_LEVEL"] = "128"
        failures = verification_failures(defines)
        self.assertTrue(
            any("strictly less" in failure for failure in failures), failures
        )

    def test_followup_energetic_quota_cannot_exceed_speech_quota(self) -> None:
        defines = dict(BASELINE_SDKCONFIG)
        defines["CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS"] = "128"
        failures = verification_failures(defines)
        self.assertTrue(
            any("less than or equal" in failure for failure in failures),
            failures,
        )

    def test_product_nimble_requires_explicit_secure_profile(self) -> None:
        defines = dict(PRODUCT_NIMBLE_SDKCONFIG)

        default_failures = verification_failures(defines)
        self.assertTrue(
            any("CONFIG_BT_ENABLED" in failure for failure in default_failures),
            default_failures,
        )
        self.assertEqual(
            [], verification_failures(defines, allow_product_nimble=True)
        )
        self.assertEqual(
            [],
            verification_failures(
                dict(BASELINE_SDKCONFIG), allow_product_nimble=True
            ),
        )

        larger_host_stack = dict(defines)
        larger_host_stack["CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE"] = "6144"
        self.assertEqual(
            [],
            verification_failures(
                larger_host_stack, allow_product_nimble=True
            ),
        )

        privacy_enabled = dict(defines)
        privacy_enabled["CONFIG_BT_NIMBLE_HS_PVCY"] = "1"
        self.assertEqual(
            [],
            verification_failures(
                privacy_enabled, allow_product_nimble=True
            ),
        )

        undersized_host_stack = dict(defines)
        undersized_host_stack["CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE"] = "3072"
        failures = verification_failures(
            undersized_host_stack, allow_product_nimble=True
        )
        self.assertTrue(
            any("CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE" in failure
                for failure in failures),
            failures,
        )

        insecure = dict(defines)
        insecure[next(iter(PRODUCT_NIMBLE_FORBIDDEN))] = "1"
        failures = verification_failures(
            insecure, allow_product_nimble=True
        )
        self.assertTrue(failures, failures)

        # CONFIG_BSP_LCD_DRAW_BUF_HEIGHT used to be pinned here. It is not
        # declared on esp32s31 - the CO5300 BSP renders TE-synchronized into
        # PSRAM surfaces, not internal row chunks - so requiring it enforced
        # nothing and permanently failed every BLE-enabled product's release
        # build. A still-declared knob stands in for the same contract.
        oversized_wifi = dict(defines)
        oversized_wifi["CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM"] = "100"
        failures = verification_failures(
            oversized_wifi, allow_product_nimble=True
        )
        self.assertTrue(
            any(
                "CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM" in failure
                for failure in failures
            ),
            failures,
        )
        self.assertNotIn(
            "CONFIG_BSP_LCD_DRAW_BUF_HEIGHT", PRODUCT_NIMBLE_REQUIRED
        )

        remote_wifi = dict(defines)
        self.assertEqual(
            [], verification_failures(remote_wifi, allow_product_nimble=True)
        )
        remote_wifi["CONFIG_WIFI_RMT_AMPDU_RX_ENABLED"] = "1"
        failures = verification_failures(
            remote_wifi, allow_product_nimble=True
        )
        self.assertTrue(
            any("CONFIG_WIFI_RMT_AMPDU_RX_ENABLED" in failure
                for failure in failures),
            failures,
        )

        wrong_remote_product_cache = dict(remote_wifi)
        wrong_remote_product_cache.pop("CONFIG_WIFI_RMT_AMPDU_RX_ENABLED")
        wrong_remote_product_cache["CONFIG_WIFI_RMT_CACHE_TX_BUFFER_NUM"] = "31"
        failures = verification_failures(
            wrong_remote_product_cache, allow_product_nimble=True
        )
        self.assertTrue(
            any(
                "CONFIG_WIFI_RMT_CACHE_TX_BUFFER_NUM" in failure
                for failure in failures
            ),
            failures,
        )

    def test_product_hogp_requires_complete_bounded_service_profile(self) -> None:
        defines = dict(PRODUCT_NIMBLE_SDKCONFIG)
        defines.update(PRODUCT_HOGP_REQUIRED)
        self.assertEqual(
            [], verification_failures(defines, allow_product_nimble=True)
        )

        partial = dict(defines)
        partial.pop("CONFIG_BT_NIMBLE_DIS_SERVICE")
        failures = verification_failures(partial, allow_product_nimble=True)
        self.assertTrue(
            any("CONFIG_BT_NIMBLE_DIS_SERVICE" in failure
                for failure in failures),
            failures,
        )

        oversized = dict(defines)
        oversized[sorted(PRODUCT_HOGP_FORBIDDEN)[0]] = "1"
        failures = verification_failures(oversized, allow_product_nimble=True)
        self.assertTrue(failures, failures)

    def test_product_nimble_allows_bounded_observer_scan(self) -> None:
        defines = dict(PRODUCT_NIMBLE_SDKCONFIG)
        defines["CONFIG_BT_NIMBLE_ROLE_OBSERVER"] = "1"
        defines["CONFIG_BT_CTRL_BLE_SCAN"] = "1"
        self.assertEqual(
            [], verification_failures(defines, allow_product_nimble=True)
        )
        self.assertTrue(verification_failures(defines, allow_product_nimble=False))

        internal_pool = dict(defines)
        internal_pool["CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_INTERNAL"] = "1"
        self.assertTrue(
            verification_failures(internal_pool, allow_product_nimble=True)
        )

        with_central = dict(defines)
        with_central["CONFIG_BT_NIMBLE_ROLE_CENTRAL"] = "1"
        self.assertTrue(
            verification_failures(with_central, allow_product_nimble=True)
        )


def copy_release_metadata(destination_root: Path) -> None:
    for relative in RELEASE_METADATA_PATHS:
        source = REPOSITORY_ROOT / relative
        destination = destination_root / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(source.read_bytes())
    # A fixture models a finalized baseline, independently of pending changes
    # in the developer's checkout. Preserve versioned history and all metadata.
    changelog = destination_root / "CHANGELOG.md"
    changelog.write_text(re.sub(
        r"(^## Unreleased[ \t]*\n).*?(?=^## )", r"\1\n",
        changelog.read_text(encoding="utf-8"), flags=re.MULTILINE | re.DOTALL,
    ), encoding="utf-8")


def copy_template_fixture(source: Path, destination: Path) -> None:
    """Copy authored template inputs, never a developer's dependency/build cache.

    Keep this independent of the generator's ignore callback: generator tests
    must still detect regressions in production copy filtering.
    """
    transient = {"build", "managed_components", ".codex-runs", "__pycache__",
                 ".git", ".cache", "sdkconfig", "sdkconfig.old"}

    def ignore(directory, names):
        return {name for name in names if name in transient
                or name.startswith("build-") or name.endswith(".pyc")}

    shutil.copytree(source, destination, ignore=ignore)


def git_commit_all(repository: Path, message: str) -> None:
    subprocess.run(["git", "-C", str(repository), "add", "-A"], check=True)
    subprocess.run(
        ["git", "-C", str(repository), "commit", "--quiet", "-m", message],
        check=True,
    )


def initialize_test_repository(repository: Path) -> None:
    subprocess.run(["git", "init", "--quiet", str(repository)], check=True)
    subprocess.run(
        ["git", "-C", str(repository), "config", "user.email", "test@example.test"],
        check=True,
    )
    subprocess.run(
        ["git", "-C", str(repository), "config", "user.name", "Test"],
        check=True,
    )


def install_replace_ref(repository: Path, revision: str = "HEAD") -> str:
    tree = subprocess.run(
        ["git", "-C", str(repository), "rev-parse", f"{revision}^{{tree}}"],
        check=True,
        capture_output=True,
        text=True,
    ).stdout.strip()
    replacement = subprocess.run(
        ["git", "-C", str(repository), "commit-tree", tree, "-m", "replacement"],
        check=True,
        capture_output=True,
        text=True,
    ).stdout.strip()
    subprocess.run(
        ["git", "-C", str(repository), "replace", revision, replacement],
        check=True,
    )
    return replacement


def git_path(repository: Path, *arguments: str) -> Path:
    value = subprocess.run(
        ["git", "-C", str(repository), "rev-parse", *arguments],
        check=True,
        capture_output=True,
        text=True,
    ).stdout.strip()
    path = Path(value)
    if not path.is_absolute():
        path = repository / path
    return path.resolve(strict=False)


def update_root_release_metadata(
    repository: Path, version: str, entry: str
) -> None:
    replacements = {
        "CMakeLists.txt": (
            f'set(PROJECT_VER "{ROOT_RELEASE_VERSION}")',
            f'set(PROJECT_VER "{version}")',
        ),
        "README.md": (
            f"firmware v{ROOT_RELEASE_VERSION}",
            f"firmware v{version}",
        ),
        "components/mosaico_core/idf_component.yml": (
            f'version: "{ROOT_RELEASE_VERSION}"',
            f'version: "{version}"',
        ),
        "components/mosaico_core/include/mosaico_runtime.h": (
            f'#define MOSAICO_FW_VERSION       "{ROOT_RELEASE_VERSION}"',
            f'#define MOSAICO_FW_VERSION       "{version}"',
        ),
    }
    for relative, (old, new) in replacements.items():
        path = repository / relative
        content = path.read_text(encoding="utf-8")
        if old not in content:
            raise AssertionError(f"missing root version marker in {relative}: {old}")
        path.write_text(content.replace(old, new, 1), encoding="utf-8")

    runtime = repository / "components/mosaico_core/include/mosaico_runtime.h"
    runtime.write_text(
        runtime.read_text(encoding="utf-8").replace(
            f"Firmware v{ROOT_RELEASE_VERSION}", f"Firmware v{version}", 1
        ),
        encoding="utf-8",
    )
    changelog = repository / "CHANGELOG.md"
    release_body = f"\n{entry}\n" if entry else "\n"
    changelog.write_text(
        changelog.read_text(encoding="utf-8").replace(
            "## Unreleased\n",
            f"## Unreleased\n\n## {version} — 2026-07-18\n{release_body}",
            1,
        ),
        encoding="utf-8",
    )


def update_product_release_metadata(
    product: Path, version: str, entry: str
) -> None:
    manifest_path = product / "product.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    manifest["product"]["version"] = version
    manifest_path.write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    cmake = product / "CMakeLists.txt"
    cmake.write_text(
        cmake.read_text(encoding="utf-8").replace(
            f'set(PROJECT_VER "{TEMPLATE_RELEASE_VERSION}")',
            f'set(PROJECT_VER "{version}")',
            1,
        ),
        encoding="utf-8",
    )
    changelog = product / "CHANGELOG.md"
    release_body = f"\n{entry}\n" if entry else "\n"
    changelog.write_text(
        changelog.read_text(encoding="utf-8").replace(
            "## Unreleased\n",
            f"## Unreleased\n\n## {version} — 2026-07-16\n{release_body}",
            1,
        ),
        encoding="utf-8",
    )


class TaggedReleaseHeadingTests(unittest.TestCase):
    def test_published_heading_is_immutable_but_new_releases_can_be_added(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-release-heading-") as temporary:
            repository = Path(temporary)
            initialize_test_repository(repository)
            heading = "## 7.0.0 — 2026-10-02"
            original = "# Changelog\n\n## Unreleased\n\n" + heading + "\n\n- Released.\n"
            (repository / "CHANGELOG.md").write_text(original, encoding="utf-8")
            git_commit_all(repository, "Publish version 7.0.0")
            subprocess.run(["git", "tag", "v7.0.0"], cwd=repository, check=True, capture_output=True)
            release_metadata._verify_tagged_release_headings(repository, original)
            release_metadata._verify_tagged_release_headings(
                repository, original.replace("## Unreleased\n", "## Unreleased\n\n## 8.0.0 — 2026-10-18\n", 1))
            changes = (
                original.replace(heading, "## 7.0.0 — 2026-10-18"),
                original.replace(heading, "## 7.0.1 — 2026-10-02"),
                original.replace(heading + "\n", ""),
            )
            for changed in changes:
                with self.subTest(changed=changed), self.assertRaisesRegex(
                        ReleaseMetadataError, "published release heading"):
                    release_metadata._verify_tagged_release_headings(repository, changed)


class ReleaseMetadataTests(unittest.TestCase):
    def test_release_metadata_is_synchronized(self) -> None:
        self.assertEqual(
            ROOT_RELEASE_VERSION,
            verify_release_metadata(REPOSITORY_ROOT, development=True),
        )
        self.assertIn(
            f"## {ROOT_RELEASE_VERSION} — {ROOT_RELEASE_DATE}",
            (REPOSITORY_ROOT / "CHANGELOG.md").read_text(encoding="utf-8"),
        )
        with tempfile.TemporaryDirectory(prefix="mosaico-release-metadata-") as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)
            readme = copy_root / "README.md"
            readme.write_text(
                readme.read_text(encoding="utf-8").replace(
                    f"firmware v{ROOT_RELEASE_VERSION}",
                    "firmware v9.9.9",
                    1,
                ),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ReleaseMetadataError, "README=9.9.9"):
                verify_release_metadata(copy_root)
            readme.write_bytes((REPOSITORY_ROOT / "README.md").read_bytes())
            schema = copy_root / "schemas" / "mosaico-product.schema.json"
            schema.write_text(
                schema.read_text(encoding="utf-8").replace(
                    ">=0.9.0", ">=6.0.0 <7.0.0", 1
                ),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(
                ReleaseMetadataError, "schema compatibility ranges differ"
            ):
                verify_release_metadata(copy_root)

    def test_release_metadata_rejects_recovery_scaffold_drift(self) -> None:
        with tempfile.TemporaryDirectory(
            prefix="mosaico-recovery-metadata-"
        ) as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)

            partitions = copy_root / "examples/product_template/partitions.csv"
            original_partitions = partitions.read_text(encoding="utf-8")
            partitions.write_text(
                original_partitions.replace("0x700000", "0x710000", 1),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(
                ReleaseMetadataError, "retained-recovery partition layout differs"
            ):
                verify_release_metadata(copy_root)
            partitions.write_text(original_partitions, encoding="utf-8")

            sdkconfig = copy_root / "examples/product_template/sdkconfig.defaults"
            sdkconfig.write_text(
                sdkconfig.read_text(encoding="utf-8") + "\nCONFIG_ESP_IRIS_OTA=y\n",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(
                ReleaseMetadataError, "ESP-Iris/recovery sdkconfig differs"
            ):
                verify_release_metadata(copy_root)

    def test_core_manifest_comment_does_not_duplicate_release_version(self) -> None:
        manifest = (
            REPOSITORY_ROOT / "components/mosaico_core/idf_component.yml"
        ).read_text(encoding="utf-8")
        comment_prefix = manifest.split("version:", 1)[0]
        self.assertNotRegex(
            comment_prefix,
            r"\bv(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\."
            r"(?:0|[1-9][0-9]*)\b",
        )

    def test_release_git_reads_force_no_replace_objects(self) -> None:
        security = (ROOT / "tools/git_release_security.py").read_text(
            encoding="utf-8"
        )
        self.assertIn('environment["GIT_NO_REPLACE_OBJECTS"] = "1"', security)
        self.assertIn('if name.startswith("GIT_")', security)
        for relative in (
            "tools/verify_release_metadata.py",
            "tools/verify_product_version_metadata.py",
            "tools/verify_product_baseline.py",
            "tools/verify_release_environment.py",
            "tools/materialize_release_source.py",
            "tools/materialize_product_release.py",
            "tools/new_mosaico_product.py",
            "tools/sync_mosaico_bsp.py",
        ):
            content = (ROOT / relative).read_text(encoding="utf-8")
            self.assertIn("run_no_replace", content, relative)
            self.assertNotIn("subprocess.run(", content, relative)

    def test_root_release_version_requires_stable_core_without_leading_zeros(self) -> None:
        for invalid in ("01.5.0", "1.05.0", "1.5.00", "1.5.0-rc.1", "1.5.0+build"):
            with self.subTest(version=invalid), tempfile.TemporaryDirectory(
                prefix="mosaico-root-version-"
            ) as temporary:
                copy_root = Path(temporary)
                copy_release_metadata(copy_root)
                cmake = copy_root / "CMakeLists.txt"
                cmake.write_text(
                    cmake.read_text(encoding="utf-8").replace(
                        f'set(PROJECT_VER "{ROOT_RELEASE_VERSION}")',
                        f'set(PROJECT_VER "{invalid}")',
                        1,
                    ),
                    encoding="utf-8",
                )
                with self.assertRaisesRegex(
                    ReleaseMetadataError, "cannot find root PROJECT_VER"
                ):
                    verify_release_metadata(copy_root)

    def test_release_changelog_requires_exact_heading_and_real_date(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-release-heading-") as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)
            changelog = copy_root / "CHANGELOG.md"
            original = changelog.read_text(encoding="utf-8")
            changelog.write_text(
                original.replace(
                    f"## {ROOT_RELEASE_VERSION} — {ROOT_RELEASE_DATE}",
                    f"## {ROOT_RELEASE_VERSION}",
                    1,
                ),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(
                ReleaseMetadataError, "must use '## <SemVer> — YYYY-MM-DD'"
            ):
                verify_release_metadata(copy_root)

            changelog.write_text(
                original.replace(
                    f"## {ROOT_RELEASE_VERSION} — {ROOT_RELEASE_DATE}",
                    f"## {ROOT_RELEASE_VERSION} — 2026-02-30",
                    1,
                ),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(
                ReleaseMetadataError, "release date is invalid: 2026-02-30"
            ):
                verify_release_metadata(copy_root)

            copy_release_metadata(copy_root)
            update_root_release_metadata(
                copy_root, ROOT_NEXT_RELEASE_VERSION, ""
            )
            with self.assertRaisesRegex(
                ReleaseMetadataError, "release section must contain an entry"
            ):
                verify_release_metadata(copy_root)

    def test_release_gate_requires_versioned_delivery_commit(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-release-commit-") as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)
            source = copy_root / "main" / "delivery.c"
            source.parent.mkdir(parents=True)
            source.write_text("int delivery = 1;\n", encoding="utf-8")
            initialize_test_repository(copy_root)
            git_commit_all(copy_root, "initial release")

            source.write_text("int delivery = 2;\n", encoding="utf-8")
            git_commit_all(copy_root, "change delivery without version")
            self.assertEqual(
                ROOT_RELEASE_VERSION,
                verify_release_metadata(copy_root),
            )
            with self.assertRaisesRegex(
                ReleaseMetadataError, "does not update all version metadata"
            ):
                verify_release_metadata(copy_root, release_gate=True)

    def test_release_gate_rejects_depth_one_shallow_clone(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-release-shallow-") as temporary:
            root = Path(temporary)
            source_root = root / "source"
            clone_root = root / "clone"
            source_root.mkdir()
            copy_release_metadata(source_root)
            source = source_root / "main/delivery.c"
            source.parent.mkdir(parents=True)
            source.write_text("int delivery = 1;\n", encoding="utf-8")
            initialize_test_repository(source_root)
            git_commit_all(source_root, "initial release")
            self.assertEqual(
                ROOT_RELEASE_VERSION,
                verify_release_metadata(source_root, release_gate=True),
            )

            update_root_release_metadata(
                source_root,
                ROOT_NEXT_RELEASE_VERSION,
                "- Updated the delivery.",
            )
            source.write_text("int delivery = 2;\n", encoding="utf-8")
            git_commit_all(source_root, "versioned release")
            subprocess.run(
                [
                    "git",
                    "clone",
                    "--quiet",
                    "--depth",
                    "1",
                    source_root.resolve().as_uri(),
                    str(clone_root),
                ],
                check=True,
            )
            self.assertEqual(
                "true",
                subprocess.run(
                    [
                        "git",
                        "-C",
                        str(clone_root),
                        "rev-parse",
                        "--is-shallow-repository",
                    ],
                    check=True,
                    capture_output=True,
                    text=True,
                ).stdout.strip(),
            )
            with self.assertRaisesRegex(ReleaseMetadataError, "shallow repositories"):
                verify_release_metadata(clone_root, release_gate=True)

    def test_release_gate_rejects_git_replace_ref(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-release-replace-") as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)
            initialize_test_repository(copy_root)
            git_commit_all(copy_root, "initial release")
            head = subprocess.run(
                ["git", "-C", str(copy_root), "rev-parse", "HEAD"],
                check=True,
                capture_output=True,
                text=True,
            ).stdout.strip()
            install_replace_ref(copy_root)
            self.assertEqual(
                head,
                subprocess.run(
                    ["git", "-C", str(copy_root), "rev-parse", "HEAD"],
                    check=True,
                    capture_output=True,
                    text=True,
                ).stdout.strip(),
            )
            self.assertEqual(
                "",
                subprocess.run(
                    ["git", "-C", str(copy_root), "status", "--porcelain"],
                    check=True,
                    capture_output=True,
                    text=True,
                ).stdout,
            )
            with self.assertRaisesRegex(ReleaseMetadataError, "replacement refs"):
                verify_release_metadata(copy_root, release_gate=True)

    def test_release_gate_accepts_one_versioned_delivery_commit(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-release-commit-") as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)
            source = copy_root / "main" / "delivery.c"
            source.parent.mkdir(parents=True)
            source.write_text("int delivery = 1;\n", encoding="utf-8")
            initialize_test_repository(copy_root)
            git_commit_all(copy_root, "initial release")

            update_root_release_metadata(
                copy_root,
                ROOT_NEXT_RELEASE_VERSION,
                "- Updated delivery.",
            )
            source.write_text("int delivery = 2;\n", encoding="utf-8")
            git_commit_all(copy_root, "release versioned delivery")
            self.assertEqual(
                ROOT_NEXT_RELEASE_VERSION,
                verify_release_metadata(copy_root, release_gate=True),
            )

    def test_release_gate_requires_changed_component_version(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-component-release-") as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)
            board_manifest = copy_root / "components/mosaico_board/idf_component.yml"
            board_manifest.parent.mkdir(parents=True)
            board_manifest.write_text('version: "1.1.0"\n', encoding="utf-8")
            board_source = copy_root / "components/mosaico_board/src/board.c"
            board_source.parent.mkdir(parents=True)
            board_source.write_text("int board_value = 1;\n", encoding="utf-8")
            initialize_test_repository(copy_root)
            git_commit_all(copy_root, "initial release")

            update_root_release_metadata(
                copy_root,
                ROOT_NEXT_RELEASE_VERSION,
                "- Updated board behavior.",
            )
            board_source.write_text("int board_value = 2;\n", encoding="utf-8")
            git_commit_all(copy_root, "release board without component version")
            with self.assertRaisesRegex(
                ReleaseMetadataError,
                "mosaico_board changes delivery files without updating .*idf_component.yml",
            ):
                verify_release_metadata(copy_root, release_gate=True)

    def test_release_gate_accepts_changed_component_version(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-component-release-") as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)
            board_manifest = copy_root / "components/mosaico_board/idf_component.yml"
            board_manifest.parent.mkdir(parents=True)
            board_manifest.write_text('version: "1.1.0"\n', encoding="utf-8")
            board_source = copy_root / "components/mosaico_board/src/board.c"
            board_source.parent.mkdir(parents=True)
            board_source.write_text("int board_value = 1;\n", encoding="utf-8")
            initialize_test_repository(copy_root)
            git_commit_all(copy_root, "initial release")

            update_root_release_metadata(
                copy_root,
                ROOT_NEXT_RELEASE_VERSION,
                "- Updated board behavior.",
            )
            board_source.write_text("int board_value = 2;\n", encoding="utf-8")
            board_manifest.write_text('version: "1.2.0"\n', encoding="utf-8")
            git_commit_all(copy_root, "release versioned board")
            self.assertEqual(
                ROOT_NEXT_RELEASE_VERSION,
                verify_release_metadata(copy_root, release_gate=True),
            )

    def test_release_gate_ignores_component_manifest_version_only(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-component-release-") as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)
            board_manifest = copy_root / "components/mosaico_board/idf_component.yml"
            board_manifest.parent.mkdir(parents=True)
            board_manifest.write_text('version: "1.1.0"\n', encoding="utf-8")
            initialize_test_repository(copy_root)
            git_commit_all(copy_root, "initial release")

            update_root_release_metadata(
                copy_root,
                ROOT_NEXT_RELEASE_VERSION,
                "- Changed only release metadata.",
            )
            board_manifest.write_text('version: "1.2.0"\n', encoding="utf-8")
            git_commit_all(copy_root, "metadata-only component version")
            with self.assertRaisesRegex(
                ReleaseMetadataError, "metadata-only release commit"
            ):
                verify_release_metadata(copy_root, release_gate=True)

    def test_release_gate_versions_both_sides_of_cross_component_rename(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-component-rename-") as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)
            for component in ("source_component", "target_component"):
                manifest = copy_root / f"components/{component}/idf_component.yml"
                manifest.parent.mkdir(parents=True)
                manifest.write_text('version: "1.0.0"\n', encoding="utf-8")
            old_source = copy_root / "components/source_component/src/moved.c"
            old_source.parent.mkdir(parents=True)
            old_source.write_text("int moved_value = 1;\n", encoding="utf-8")
            initialize_test_repository(copy_root)
            git_commit_all(copy_root, "initial release")

            update_root_release_metadata(
                copy_root,
                ROOT_NEXT_RELEASE_VERSION,
                "- Moved a component implementation.",
            )
            new_source = copy_root / "components/target_component/src/moved.c"
            new_source.parent.mkdir(parents=True)
            old_source.rename(new_source)
            target_manifest = copy_root / "components/target_component/idf_component.yml"
            target_manifest.write_text('version: "1.1.0"\n', encoding="utf-8")
            git_commit_all(copy_root, "version only rename target")
            with self.assertRaisesRegex(
                ReleaseMetadataError,
                "source_component changes delivery files without updating",
            ):
                verify_release_metadata(copy_root, release_gate=True)

    def test_release_gate_versions_only_copy_destination_component(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-component-copy-") as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)
            for component in ("source_component", "target_component"):
                manifest = copy_root / f"components/{component}/idf_component.yml"
                manifest.parent.mkdir(parents=True)
                manifest.write_text('version: "1.0.0"\n', encoding="utf-8")
            source = copy_root / "components/source_component/src/copied.c"
            source.parent.mkdir(parents=True)
            source.write_text(
                "\n".join(f"int copied_value_{index} = {index};" for index in range(16))
                + "\n",
                encoding="utf-8",
            )
            initialize_test_repository(copy_root)
            git_commit_all(copy_root, "initial release")

            update_root_release_metadata(
                copy_root,
                ROOT_NEXT_RELEASE_VERSION,
                "- Copied a component implementation.",
            )
            destination = copy_root / "components/target_component/src/copied.c"
            destination.parent.mkdir(parents=True)
            shutil.copyfile(source, destination)
            target_manifest = copy_root / "components/target_component/idf_component.yml"
            target_manifest.write_text('version: "1.1.0"\n', encoding="utf-8")
            git_commit_all(copy_root, "version copy destination")

            name_status = subprocess.run(
                [
                    "git",
                    "-C",
                    str(copy_root),
                    "diff",
                    "--name-status",
                    "--find-copies-harder",
                    "HEAD^",
                    "HEAD",
                ],
                check=True,
                capture_output=True,
                text=True,
            ).stdout
            self.assertIn("C100\tcomponents/source_component/src/copied.c\t", name_status)
            self.assertEqual(
                ROOT_NEXT_RELEASE_VERSION,
                verify_release_metadata(copy_root, release_gate=True),
            )

    def test_release_gate_rejects_metadata_only_commit_with_final_newlines(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-release-commit-") as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)
            initialize_test_repository(copy_root)
            git_commit_all(copy_root, "initial release")

            update_root_release_metadata(
                copy_root,
                ROOT_NEXT_RELEASE_VERSION,
                "- Changed only release metadata.",
            )
            git_commit_all(copy_root, "metadata-only release")
            self.assertEqual(
                ROOT_NEXT_RELEASE_VERSION,
                verify_release_metadata(copy_root),
            )
            with self.assertRaisesRegex(
                ReleaseMetadataError, "metadata-only release commit"
            ):
                verify_release_metadata(copy_root, release_gate=True)

    def test_release_gate_counts_deleted_delivery_file(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-release-delete-") as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)
            source = copy_root / "main" / "obsolete.c"
            source.parent.mkdir(parents=True)
            source.write_text("int obsolete;\n", encoding="utf-8")
            initialize_test_repository(copy_root)
            git_commit_all(copy_root, "initial release")

            source.unlink()
            git_commit_all(copy_root, "delete delivery without version")
            with self.assertRaisesRegex(
                ReleaseMetadataError, "does not update all version metadata"
            ):
                verify_release_metadata(copy_root, release_gate=True)

    def test_release_gate_rejects_hidden_root_index_flags(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-release-index-") as temporary:
            copy_root = Path(temporary)
            copy_release_metadata(copy_root)
            source = copy_root / "main" / "delivery.c"
            source.parent.mkdir(parents=True)
            source.write_text("int delivery = 1;\n", encoding="utf-8")
            initialize_test_repository(copy_root)
            git_commit_all(copy_root, "initial release")

            update_root_release_metadata(
                copy_root,
                ROOT_NEXT_RELEASE_VERSION,
                "- Updated the delivery.",
            )
            source.write_text("int delivery = 2;\n", encoding="utf-8")
            git_commit_all(copy_root, "release versioned delivery")

            subprocess.run(
                [
                    "git",
                    "-C",
                    str(copy_root),
                    "update-index",
                    "--assume-unchanged",
                    "main/delivery.c",
                ],
                check=True,
            )
            with self.assertRaisesRegex(
                ReleaseMetadataError, "assume-unchanged or skip-worktree"
            ):
                verify_release_metadata(copy_root, release_gate=True)

            subprocess.run(
                [
                    "git",
                    "-C",
                    str(copy_root),
                    "update-index",
                    "--no-assume-unchanged",
                    "main/delivery.c",
                ],
                check=True,
            )
            subprocess.run(
                [
                    "git",
                    "-C",
                    str(copy_root),
                    "update-index",
                    "--skip-worktree",
                    "main/delivery.c",
                ],
                check=True,
            )
            with self.assertRaisesRegex(
                ReleaseMetadataError, "assume-unchanged or skip-worktree"
            ):
                verify_release_metadata(copy_root, release_gate=True)

    def test_release_environment_requires_exact_clean_git_inputs(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-release-environment-") as temporary:
            root = Path(temporary)
            repository = root / "repository"
            idf = root / "esp-idf"
            for checkout in (repository, idf):
                checkout.mkdir()
                subprocess.run(["git", "init", "--quiet", str(checkout)], check=True)
                subprocess.run(
                    ["git", "-C", str(checkout), "config", "user.email", "test@example.test"],
                    check=True,
                )
                subprocess.run(
                    ["git", "-C", str(checkout), "config", "user.name", "Test"],
                    check=True,
                )
                (checkout / "tracked.txt").write_text("clean\n", encoding="utf-8")
                subprocess.run(["git", "-C", str(checkout), "add", "tracked.txt"], check=True)
                subprocess.run(
                    ["git", "-C", str(checkout), "commit", "--quiet", "-m", "initial"],
                    check=True,
                )
            idf_head = subprocess.run(
                ["git", "-C", str(idf), "rev-parse", "HEAD"],
                check=True,
                capture_output=True,
                text=True,
            ).stdout.strip()
            verify_release_environment(repository, idf, idf_head)

            repository_exclude = git_path(repository, "--git-path", "info/exclude")
            repository_exclude.write_text("local-cache/\n", encoding="utf-8")
            repository_cache = repository / "local-cache/cache.bin"
            repository_cache.parent.mkdir()
            repository_cache.write_bytes(b"generated\n")
            verify_release_environment(repository, idf, idf_head)

            # The toolchain check mirrors the repository allowance: an ignored
            # build or cache output (pyc caches, example build trees) cannot
            # enter a firmware artifact built from a verified commit archive, so
            # it must not force a destructive clean of ESP-IDF. Tracked
            # modifications and non-ignored files stay rejected below.
            idf_exclude = git_path(idf, "--git-path", "info/exclude")
            idf_exclude.write_text("local-cache/\n", encoding="utf-8")
            idf_cache = idf / "local-cache/cache.bin"
            idf_cache.parent.mkdir()
            idf_cache.write_bytes(b"injected\n")
            verify_release_environment(repository, idf, idf_head)
            idf_cache.unlink()
            idf_cache.parent.rmdir()

            (repository / "untracked.txt").write_text("untracked\n", encoding="utf-8")
            with self.assertRaisesRegex(ReleaseEnvironmentError, "untracked"):
                verify_release_environment(repository, idf, idf_head)
            (repository / "untracked.txt").unlink()

            subprocess.run(
                ["git", "-C", str(repository), "update-index", "--assume-unchanged",
                 "tracked.txt"],
                check=True,
            )
            (repository / "tracked.txt").write_text("hidden dirty\n", encoding="utf-8")
            with self.assertRaisesRegex(ReleaseEnvironmentError, "assume-unchanged"):
                verify_release_environment(repository, idf, idf_head)
            subprocess.run(
                ["git", "-C", str(repository), "update-index", "--no-assume-unchanged",
                 "tracked.txt"],
                check=True,
            )
            (repository / "tracked.txt").write_text("clean\n", encoding="utf-8")

            subprocess.run(
                ["git", "-C", str(repository), "update-index", "--skip-worktree",
                 "tracked.txt"],
                check=True,
            )
            (repository / "tracked.txt").write_text("hidden dirty\n", encoding="utf-8")
            with self.assertRaisesRegex(ReleaseEnvironmentError, "skip-worktree"):
                verify_release_environment(repository, idf, idf_head)
            subprocess.run(
                ["git", "-C", str(repository), "update-index", "--no-skip-worktree",
                 "tracked.txt"],
                check=True,
            )
            (repository / "tracked.txt").write_text("clean\n", encoding="utf-8")

            (idf / "untracked.txt").write_text("untracked\n", encoding="utf-8")
            with self.assertRaisesRegex(ReleaseEnvironmentError, "untracked"):
                verify_release_environment(repository, idf, idf_head)
            (idf / "untracked.txt").unlink()

            (idf / "tracked.txt").write_text("dirty\n", encoding="utf-8")
            with self.assertRaisesRegex(ReleaseEnvironmentError, "tracked, untracked"):
                verify_release_environment(repository, idf, idf_head)

            (idf / "tracked.txt").write_text("clean\n", encoding="utf-8")
            wrong_head = "0" * len(idf_head)
            with self.assertRaisesRegex(
                ReleaseEnvironmentError, "expected reviewed master"
            ):
                verify_release_environment(repository, idf, wrong_head)

            dependency = root / "idf-dependency"
            dependency.mkdir()
            subprocess.run(["git", "init", "--quiet", str(dependency)], check=True)
            subprocess.run(
                ["git", "-C", str(dependency), "config", "user.email", "test@example.test"],
                check=True,
            )
            subprocess.run(
                ["git", "-C", str(dependency), "config", "user.name", "Test"],
                check=True,
            )
            (dependency / "tracked.txt").write_text("clean\n", encoding="utf-8")
            subprocess.run(["git", "-C", str(dependency), "add", "tracked.txt"], check=True)
            subprocess.run(
                ["git", "-C", str(dependency), "commit", "--quiet", "-m", "initial"],
                check=True,
            )
            leaf_dependency = root / "idf-leaf-dependency"
            leaf_dependency.mkdir()
            subprocess.run(["git", "init", "--quiet", str(leaf_dependency)], check=True)
            subprocess.run(
                ["git", "-C", str(leaf_dependency), "config", "user.email",
                 "test@example.test"],
                check=True,
            )
            subprocess.run(
                ["git", "-C", str(leaf_dependency), "config", "user.name", "Test"],
                check=True,
            )
            (leaf_dependency / "tracked.txt").write_text("clean\n", encoding="utf-8")
            subprocess.run(
                ["git", "-C", str(leaf_dependency), "add", "tracked.txt"], check=True
            )
            subprocess.run(
                ["git", "-C", str(leaf_dependency), "commit", "--quiet", "-m", "initial"],
                check=True,
            )
            subprocess.run(
                [
                    "git", "-c", "protocol.file.allow=always", "-C", str(dependency),
                    "submodule", "add", "--quiet", str(leaf_dependency), "nested/leaf",
                ],
                check=True,
            )
            subprocess.run(
                ["git", "-C", str(dependency), "commit", "--quiet", "-am",
                 "add nested submodule"],
                check=True,
            )
            subprocess.run(
                [
                    "git", "-c", "protocol.file.allow=always", "-C", str(idf),
                    "submodule", "add", "--quiet", str(dependency), "modules/dependency",
                ],
                check=True,
            )
            subprocess.run(
                [
                    "git", "-c", "protocol.file.allow=always", "-C", str(idf),
                    "submodule", "update", "--init", "--recursive", "--quiet",
                ],
                check=True,
            )
            subprocess.run(["git", "-C", str(idf), "commit", "--quiet", "-am", "add submodule"],
                           check=True)
            idf_head = subprocess.run(
                ["git", "-C", str(idf), "rev-parse", "HEAD"],
                check=True,
                capture_output=True,
                text=True,
            ).stdout.strip()
            subprocess.run(
                ["git", "-C", str(idf), "config", "submodule.modules/dependency.ignore", "all"],
                check=True,
            )
            verify_release_environment(repository, idf, idf_head)
            # An ignored cache output inside a submodule is allowed, mirroring
            # the top-level toolchain allowance; only the tracked and non-ignored
            # submodule changes below are rejected.
            submodule_dir = idf / "modules" / "dependency"
            submodule_exclude = git_path(submodule_dir, "--git-path", "info/exclude")
            submodule_exclude.write_text("local-cache/\n", encoding="utf-8")
            submodule_cache = submodule_dir / "local-cache" / "cache.bin"
            submodule_cache.parent.mkdir()
            submodule_cache.write_bytes(b"injected\n")
            verify_release_environment(repository, idf, idf_head)
            submodule_cache.unlink()
            submodule_cache.parent.rmdir()
            (idf / "modules" / "dependency" / "untracked.txt").write_text(
                "untracked\n", encoding="utf-8"
            )
            with self.assertRaisesRegex(ReleaseEnvironmentError, "inside a submodule"):
                verify_release_environment(repository, idf, idf_head)
            (idf / "modules" / "dependency" / "untracked.txt").unlink()
            (idf / "modules" / "dependency" / "tracked.txt").write_text(
                "dirty\n", encoding="utf-8"
            )
            with self.assertRaisesRegex(ReleaseEnvironmentError, "inside a submodule"):
                verify_release_environment(repository, idf, idf_head)
            (idf / "modules" / "dependency" / "tracked.txt").write_text(
                "clean\n", encoding="utf-8"
            )
            subprocess.run(
                [
                    "git", "-C", str(idf / "modules" / "dependency"),
                    "update-index", "--assume-unchanged", "tracked.txt",
                ],
                check=True,
            )
            (idf / "modules" / "dependency" / "tracked.txt").write_text(
                "hidden dirty\n", encoding="utf-8"
            )
            with self.assertRaisesRegex(ReleaseEnvironmentError, "inside a submodule"):
                verify_release_environment(repository, idf, idf_head)
            subprocess.run(
                [
                    "git", "-C", str(idf / "modules" / "dependency"),
                    "update-index", "--no-assume-unchanged", "tracked.txt",
                ],
                check=True,
            )
            (idf / "modules" / "dependency" / "tracked.txt").write_text(
                "clean\n", encoding="utf-8"
            )
            subprocess.run(
                [
                    "git", "-C", str(idf / "modules" / "dependency"),
                    "update-index", "--skip-worktree", "tracked.txt",
                ],
                check=True,
            )
            (idf / "modules" / "dependency" / "tracked.txt").write_text(
                "hidden dirty\n", encoding="utf-8"
            )
            with self.assertRaisesRegex(ReleaseEnvironmentError, "inside a submodule"):
                verify_release_environment(repository, idf, idf_head)
            subprocess.run(
                [
                    "git", "-C", str(idf / "modules" / "dependency"),
                    "update-index", "--no-skip-worktree", "tracked.txt",
                ],
                check=True,
            )
            (idf / "modules" / "dependency" / "tracked.txt").write_text(
                "clean\n", encoding="utf-8"
            )
            nested_leaf = idf / "modules" / "dependency" / "nested" / "leaf"
            subprocess.run(
                ["git", "-C", str(nested_leaf), "update-index", "--skip-worktree",
                 "tracked.txt"],
                check=True,
            )
            (nested_leaf / "tracked.txt").write_text("hidden dirty\n", encoding="utf-8")
            with self.assertRaisesRegex(ReleaseEnvironmentError, "inside a submodule"):
                verify_release_environment(repository, idf, idf_head)

    def test_release_environment_rejects_root_and_nested_object_overrides(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-release-overrides-") as temporary:
            root = Path(temporary)
            repository = root / "repository"
            idf = root / "esp-idf"
            dependency_source = root / "dependency-source"
            for checkout in (repository, idf, dependency_source):
                checkout.mkdir()
                initialize_test_repository(checkout)
                (checkout / "tracked.txt").write_text("clean\n", encoding="utf-8")
                git_commit_all(checkout, "initial")

            idf_head = subprocess.run(
                ["git", "-C", str(idf), "rev-parse", "HEAD"],
                check=True,
                capture_output=True,
                text=True,
            ).stdout.strip()
            verify_release_environment(repository, idf, idf_head)

            install_replace_ref(repository)
            with self.assertRaisesRegex(ReleaseEnvironmentError, "replacement refs"):
                verify_release_environment(repository, idf, idf_head)
            subprocess.run(
                ["git", "-C", str(repository), "replace", "-d", "HEAD"],
                check=True,
                capture_output=True,
            )

            grafts = git_path(repository, "--git-path", "info/grafts")
            grafts.parent.mkdir(parents=True, exist_ok=True)
            grafts.write_text(
                subprocess.run(
                    ["git", "-C", str(repository), "rev-parse", "HEAD"],
                    check=True,
                    capture_output=True,
                    text=True,
                ).stdout.strip()
                + "\n",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ReleaseEnvironmentError, "legacy Git grafts"):
                verify_release_environment(repository, idf, idf_head)
            grafts.unlink()

            subprocess.run(
                [
                    "git",
                    "-c",
                    "protocol.file.allow=always",
                    "-C",
                    str(idf),
                    "submodule",
                    "add",
                    "--quiet",
                    str(dependency_source),
                    "modules/dependency",
                ],
                check=True,
            )
            git_commit_all(idf, "add dependency")
            idf_head = subprocess.run(
                ["git", "-C", str(idf), "rev-parse", "HEAD"],
                check=True,
                capture_output=True,
                text=True,
            ).stdout.strip()
            dependency = idf / "modules/dependency"
            subprocess.run(
                ["git", "-C", str(dependency), "config", "user.name", "Test"],
                check=True,
            )
            subprocess.run(
                [
                    "git",
                    "-C",
                    str(dependency),
                    "config",
                    "user.email",
                    "test@example.test",
                ],
                check=True,
            )
            install_replace_ref(dependency)
            with self.assertRaisesRegex(
                ReleaseEnvironmentError, "inside a submodule"
            ):
                verify_release_environment(repository, idf, idf_head)
            subprocess.run(
                ["git", "-C", str(dependency), "replace", "-d", "HEAD"],
                check=True,
                capture_output=True,
            )

            nested_grafts = git_path(dependency, "--git-path", "info/grafts")
            nested_grafts.parent.mkdir(parents=True, exist_ok=True)
            nested_grafts.write_text(
                subprocess.run(
                    ["git", "-C", str(dependency), "rev-parse", "HEAD"],
                    check=True,
                    capture_output=True,
                    text=True,
                ).stdout.strip()
                + "\n",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(
                ReleaseEnvironmentError, "inside a submodule"
            ):
                verify_release_environment(repository, idf, idf_head)

    def test_release_build_gate_checks_managed_component_content(self) -> None:
        gate = (ROOT / "tools" / "test_firmware_builds.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn("export IDF_COMPONENT_STRICT_CHECKSUM=1", gate)
        self.assertIn("export IDF_COMPONENT_OVERWRITE_MANAGED_COMPONENTS=0", gate)
        self.assertIn(
            "export IDF_COMPONENT_SUPPRESS_UNKNOWN_FILE_WARNINGS=0", gate
        )
        self.assertIn("MOSAICO_KEEP_RELEASE_BUILDS", gate)
        self.assertIn("MOSAICO_RELEASE_STAGE_ROOT", gate)
        self.assertIn("mosaico-release-builds.XXXXXX", gate)


class ProductManifestTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="mosaico-product-test-")
        self.root = Path(self.temporary.name) / "product"
        self.root.mkdir()
        for relative in (
            "main/product_content_adapter.c",
            "main/product_content_adapter.h",
            "main/product_board_config.c",
            "content/copy.json",
            "content/layout.json",
            "ui/home.json",
        ):
            destination = self.root / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            source = DEFAULT_TEMPLATE / relative
            destination.write_bytes(source.read_bytes())
        shutil.copytree(DEFAULT_TEMPLATE / "tests", self.root / "tests")
        self.manifest = json.loads(EXAMPLE_MANIFEST.read_text(encoding="utf-8"))

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def write_manifest(self, manifest: dict | None = None) -> Path:
        path = self.root / "product.json"
        path.write_text(
            json.dumps(manifest or self.manifest, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )
        return path

    def create_file(self, relative: str, content: bytes = b"/* fixture */\n") -> Path:
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)
        return path

    def declared_chrome_text(self) -> str:
        copy_data = json.loads(
            (self.root / "content/copy.json").read_text(encoding="utf-8")
        )
        return "".join(
            str(copy_data[copy_id].get(lang, ""))
            for copy_id in self.manifest.get("chrome_strings", [])
            for lang in ("zh", "en")
        )

    def test_v3_scene_requires_local_fragments_and_matching_modes(self) -> None:
        self.assertEqual([], validate_manifest(self.write_manifest()))
        self.manifest["ui"]["gsp"]["fragments"] = ["../foreign.json"]
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("stay inside" in error for error in errors), errors)
        self.manifest["ui"]["gsp"]["fragments"] = ["ui/home.json"]
        self.manifest["modes"].append({"id": "second", "label": {"zh": "第二页", "en": "Second"},
                                       "styles": [{"id": "default", "label": {"zh": "默认", "en": "Default"}}]})
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("one fragment per mode" in error for error in errors), errors)

    def test_v3_scene_rejects_invalid_namespace_and_resource_budget(self) -> None:
        self.manifest["ui"]["gsp"]["namespace"] = "system-title"
        self.manifest["ui"]["gsp"]["budgets"]["font_bytes"] = True
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("namespace" in error for error in errors), errors)
        self.assertTrue(any("font_bytes" in error for error in errors), errors)

    def test_checked_in_manifest_and_schema_are_valid_json(self) -> None:
        self.assertEqual([], validate_manifest(EXAMPLE_MANIFEST))
        schema = json.loads(
            (ROOT / "schemas" / "mosaico-product.schema.json").read_text(
                encoding="utf-8"
            )
        )
        self.assertEqual(
            "https://espressif.local/mosaico/schemas/mosaico-product-v1.json",
            schema["$id"],
        )
        self.assertEqual("Mosaico IDEA SDK product manifest", schema["title"])
        self.assertEqual(
            "^(?:0|[1-9][0-9]*)\\.(?:0|[1-9][0-9]*)\\."
            "(?:0|[1-9][0-9]*)$",
            schema["properties"]["product"]["properties"]["version"]["pattern"],
        )

    def test_template_host_adapter_runs_with_generated_contract(self) -> None:
        self.write_manifest()
        build = self.root / "build-host"
        for command in (
            ["cmake", "-S", str(self.root / "tests/sim"), "-B", str(build),
             f"-DMOSAICO_IDEA_SDK_ROOT={ROOT}"],
            ["cmake", "--build", str(build)],
            ["ctest", "--test-dir", str(build), "--output-on-failure", "--no-tests=error"],
        ):
            completed = subprocess.run(command, text=True, capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)

    def test_product_version_requires_stable_core_without_leading_zeros(self) -> None:
        for invalid in (
            "01.0.0",
            "1.00.0",
            "1.0.00",
            "1.0.0-rc.1",
            "1.0.0+build",
        ):
            with self.subTest(version=invalid):
                manifest = copy.deepcopy(self.manifest)
                manifest["product"]["version"] = invalid
                errors = validate_manifest(self.write_manifest(manifest))
                self.assertTrue(
                    any(
                        "$.product.version" in item and "stable X.Y.Z" in item
                        for item in errors
                    ),
                    errors,
                )

    def test_duplicate_mode_and_style_ids_are_rejected(self) -> None:
        mode = copy.deepcopy(self.manifest["modes"][0])
        mode["styles"].append(copy.deepcopy(mode["styles"][0]))
        self.manifest["modes"].append(copy.deepcopy(mode))
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("mode" in item and "must be unique" in item for item in errors), errors)
        self.assertTrue(any("style" in item and "must be unique" in item for item in errors), errors)

    def test_paths_cannot_escape_product_root(self) -> None:
        self.manifest["content"]["copy"] = "../copy.json"
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("stay inside" in item for item in errors), errors)

    def test_paths_cannot_inject_generated_cmake(self) -> None:
        self.manifest["adapter"]["source"] = "main/product_content_adapter.c\nset(BAD 1)"
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("control characters" in item for item in errors), errors)

    def test_adapter_source_must_be_source_code(self) -> None:
        self.manifest["adapter"]["source"] = "content/copy.json"
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("C/C++ source" in item for item in errors), errors)

    def test_build_config_is_optional(self) -> None:
        self.manifest.pop("build")
        self.manifest["adapter"].pop("board_config_getter")
        manifest_path = self.write_manifest()
        self.assertEqual([], validate_manifest(manifest_path))

    def test_font_coverage_accepts_labels_inside_baseline_charset(self) -> None:
        manifest_path = self.write_manifest()
        font_manifest = self.root / "font_manifest.json"
        font_manifest.write_text(
            json.dumps(
                {
                    "fullCharset":
                        "主页默认新产品NewProductHome Default页面23SecondThird"
                        + self.declared_chrome_text()
                }
            ),
            encoding="utf-8",
        )
        self.assertEqual([], font_coverage_warnings(manifest_path, font_manifest))

    def test_font_coverage_reports_uncovered_system_labels(self) -> None:
        self.manifest["modes"][0]["styles"][0]["label"]["zh"] = "潮汐禅"
        manifest_path = self.write_manifest()
        font_manifest = self.root / "font_manifest.json"
        font_manifest.write_text(
            json.dumps(
                {
                    "fullCharset":
                        "主页默认新产品NewProductHome Default页面23SecondThird潮"
                        + self.declared_chrome_text()
                }
            ),
            encoding="utf-8",
        )
        warnings = font_coverage_warnings(manifest_path, font_manifest)
        self.assertEqual(1, len(warnings), warnings)
        self.assertIn("$.modes[0].styles[0].label.zh", warnings[0])
        self.assertIn("汐禅", warnings[0])

    def test_font_coverage_checks_against_checked_in_baseline_manifest(self) -> None:
        manifest_path = self.write_manifest()
        self.assertEqual([], font_coverage_warnings(manifest_path))

    def test_strict_fonts_flag_promotes_coverage_warnings_to_errors(self) -> None:
        self.manifest["modes"][0]["label"]["zh"] = "\U0001f634"  # outside any charset
        manifest_path = self.write_manifest()
        result = subprocess.run(
            [
                "python3",
                str(ROOT / "tools" / "validate_product_manifest.py"),
                str(manifest_path),
                "--strict-fonts",
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(1, result.returncode, result.stderr)
        self.assertIn("ERROR $.modes[0].label.zh", result.stderr)
        relaxed = subprocess.run(
            [
                "python3",
                str(ROOT / "tools" / "validate_product_manifest.py"),
                str(manifest_path),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(0, relaxed.returncode, relaxed.stderr)
        self.assertIn("WARNING $.modes[0].label.zh", relaxed.stderr)
        output = self.root / "build" / "product.cmake"
        emit_cmake(manifest_path, output)
        cmake = output.read_text(encoding="utf-8")
        self.assertIn('set(MOSAICO_PRODUCT_FIRMWARE_SOURCES "")', cmake)
        self.assertIn('set(MOSAICO_PRODUCT_PRIVATE_REQUIRES "")', cmake)

    def test_build_sources_include_dirs_and_requires_are_emitted(self) -> None:
        firmware = self.create_file("src/firmware_probe.c")
        simulator = self.create_file("host/simulator_probe.cpp")
        include_dir = self.root / "include" / "product"
        include_dir.mkdir(parents=True)
        self.manifest["build"] = {
            "common_sources": ["main/product_board_config.c"],
            "firmware_sources": ["src/firmware_probe.c"],
            "simulator_sources": ["host/simulator_probe.cpp"],
            "include_dirs": ["include/product"],
            "private_requires": ["esp_timer", "esp-tls"],
        }
        manifest_path = self.write_manifest()
        self.assertEqual([], validate_manifest(manifest_path))
        output = self.root / "build" / "product.cmake"
        emit_cmake(manifest_path, output)
        cmake = output.read_text(encoding="utf-8")
        self.assertIn("MOSAICO_PRODUCT_FIRMWARE_SOURCES", cmake)
        self.assertIn("MOSAICO_PRODUCT_COMMON_SOURCES", cmake)
        self.assertIn(str((self.root / "main/product_board_config.c").resolve()), cmake)
        self.assertIn(str(firmware.resolve()), cmake)
        self.assertIn("MOSAICO_PRODUCT_SIMULATOR_SOURCES", cmake)
        self.assertIn(str(simulator.resolve()), cmake)
        self.assertIn("MOSAICO_PRODUCT_INCLUDE_DIRS", cmake)
        self.assertIn(str(include_dir.resolve()), cmake)
        self.assertIn("MOSAICO_PRODUCT_PRIVATE_REQUIRES", cmake)
        self.assertLess(cmake.index('"esp_timer"'), cmake.index('"esp-tls"'))

    def test_build_sources_reject_non_source_and_adapter_duplication(self) -> None:
        self.manifest["build"]["firmware_sources"] = ["content/copy.json"]
        self.manifest["build"]["simulator_sources"] = [
            "main/product_content_adapter.c"
        ]
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("firmware_sources" in item and "C/C++ source" in item for item in errors), errors)
        self.assertTrue(any("adapter.source is added automatically" in item for item in errors), errors)

    def test_common_sources_cannot_repeat_in_target_lists(self) -> None:
        shared = self.create_file("src/shared.c")
        relative = shared.relative_to(self.root).as_posix()
        self.manifest["adapter"].pop("board_config_getter")
        self.manifest["build"]["common_sources"] = [relative]
        self.manifest["build"]["firmware_sources"] = [relative]
        self.manifest["build"]["simulator_sources"] = [relative]
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(
            any("firmware_sources" in item and "common_sources" in item for item in errors),
            errors,
        )
        self.assertTrue(
            any("simulator_sources" in item and "common_sources" in item for item in errors),
            errors,
        )

    def test_build_lists_reject_duplicates_and_missing_include_dirs(self) -> None:
        self.create_file("src/shared.c")
        self.manifest["build"]["firmware_sources"] = [
            "src/shared.c",
            "src/./shared.c",
        ]
        self.manifest["build"]["simulator_sources"] = ["host/missing.cpp"]
        self.manifest["build"]["include_dirs"] = ["missing-include"]
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("firmware_sources[1]" in item and "unique" in item for item in errors), errors)
        self.assertTrue(any("file does not exist" in item for item in errors), errors)
        self.assertTrue(any("directory does not exist" in item for item in errors), errors)

    def test_private_requires_rejects_cmake_injection_and_duplicates(self) -> None:
        self.manifest["build"]["private_requires"] = [
            "esp_timer;message(FATAL_ERROR)",
            "esp_timer",
            "esp_timer",
        ]
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("safe ESP-IDF component identifier" in item for item in errors), errors)
        self.assertTrue(any("private_requires[2]" in item and "unique" in item for item in errors), errors)

    def test_declared_getters_must_match_adapter_source(self) -> None:
        self.manifest["adapter"]["descriptor_getter"] = "wrong_descriptor_getter"
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(
            any("wrong_descriptor_getter" in item and "not defined" in item for item in errors),
            errors,
        )

    def test_board_config_getter_is_optional_and_verified(self) -> None:
        self.manifest["adapter"].pop("board_config_getter")
        manifest_path = self.write_manifest()
        self.assertEqual([], validate_manifest(manifest_path))
        output = self.root / "build" / "product.cmake"
        emit_cmake(manifest_path, output)
        cmake = output.read_text(encoding="utf-8")
        self.assertIn('set(MOSAICO_PRODUCT_BOARD_CONFIG_GETTER "")', cmake)

        self.manifest["adapter"]["board_config_getter"] = "missing_board_config"
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(
            any("missing_board_config" in item and "not defined" in item for item in errors),
            errors,
        )

    def test_firmware_template_honors_optional_board_config_getter(self) -> None:
        component_cmake = (
            DEFAULT_TEMPLATE / "main" / "CMakeLists.txt"
        ).read_text(encoding="utf-8")
        entry_point = (DEFAULT_TEMPLATE / "main" / "main.c").read_text(
            encoding="utf-8"
        )
        required_values = component_cmake.split(
            "foreach(_required_product_list", 1
        )[0]
        self.assertNotIn("MOSAICO_PRODUCT_BOARD_CONFIG_GETTER", required_values)
        self.assertIn("if(MOSAICO_PRODUCT_BOARD_CONFIG_GETTER)", component_cmake)
        self.assertIn("#ifdef MOSAICO_PRODUCT_BOARD_CONFIG_GETTER", entry_point)
        self.assertIn("MOSAICO_BOARD_CONFIG_INIT(descriptor)", entry_point)

    def test_arbitrary_baseline_revision_is_rejected(self) -> None:
        self.manifest["baseline"]["revision"] = 999
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("contract revision 1" in item for item in errors), errors)

    def test_scaffold_3_manifest_requires_the_utils_recovery_migration(self) -> None:
        # Scaffold 3 is the framework-owned 1m-v1 recovery layout; scaffold 4
        # moved to the esp-mosaico-utils Recovery (2m-v1).
        self.manifest["baseline"] = {
            "compatibility": ">=2.15.0 <3.0.0",
            "revision": 1,
            "scaffold_revision": 3,
        }
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(
            any(
                "baseline.compatibility" in item
                and ">=0.9.0" in item
                for item in errors
            ),
            errors,
        )
        self.assertTrue(
            any(
                "baseline.scaffold_revision" in item
                and "scaffold revision 5" in item
                for item in errors
            ),
            errors,
        )

    def test_undeclared_asset_file_is_rejected(self) -> None:
        asset = self.root / "assets" / "forgotten.bin"
        asset.parent.mkdir()
        asset.write_bytes(b"not declared")
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("undeclared asset file" in item for item in errors), errors)

    def test_asset_files_and_budget_are_checked(self) -> None:
        asset = self.root / "assets" / "large.bin"
        asset.parent.mkdir()
        asset.write_bytes(b"x" * 33)
        self.manifest["content"]["assets"] = [
            {"id": "large-data", "path": "assets/large.bin", "type": "data", "storage": "flash"}
        ]
        self.manifest["resources"]["budgets"]["asset_flash_bytes"] = 32
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("listed assets use 33 bytes" in item for item in errors), errors)
        self.assertTrue(any("exceeding the estimate" in item for item in errors), errors)

    def test_asset_path_requires_a_safe_extension(self) -> None:
        asset = self.create_file("assets/no-extension", b"data")
        self.manifest["content"]["assets"] = [
            {
                "id": "bad-data",
                "path": asset.relative_to(self.root).as_posix(),
                "type": "data",
                "storage": "flash",
            }
        ]
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(
            any("safe ASCII extension" in item for item in errors), errors
        )

    def test_estimate_must_fit_budget(self) -> None:
        self.manifest["resources"]["budgets"]["internal_ram_bytes"] = 1024
        self.manifest["resources"]["estimates"]["internal_ram_bytes"] = 1025
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("exceeds its declared budget" in item for item in errors), errors)

    def test_working_storage_assets_must_fit_ram_estimates_and_budgets(self) -> None:
        psram_asset = self.create_file("assets/psram.bin", b"p" * 17)
        internal_asset = self.create_file("assets/internal.bin", b"i" * 13)
        self.manifest["content"]["assets"] = [
            {
                "id": "psram-data",
                "path": psram_asset.relative_to(self.root).as_posix(),
                "type": "data",
                "storage": "psram",
                "working_bytes": 17,
            },
            {
                "id": "internal-data",
                "path": internal_asset.relative_to(self.root).as_posix(),
                "type": "data",
                "storage": "internal_ram",
                "working_bytes": 13,
            },
        ]
        self.manifest["resources"]["estimates"]["psram_bytes"] = 16
        self.manifest["resources"]["budgets"]["internal_ram_bytes"] = 12
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(
            any("assets requesting psram need 17 bytes" in item for item in errors),
            errors,
        )
        self.assertTrue(
            any("assets requesting internal_ram need 13 bytes" in item for item in errors),
            errors,
        )

    def test_resource_values_must_be_positive(self) -> None:
        self.manifest["resources"]["estimates"]["firmware_flash_bytes"] = 0
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("must be a positive integer" in item for item in errors), errors)

    def test_resource_budgets_cannot_exceed_shared_partitions(self) -> None:
        self.manifest["resources"]["budgets"]["firmware_flash_bytes"] = 0xDF0001
        self.manifest["resources"]["budgets"]["internal_ram_bytes"] = 341761
        self.manifest["resources"]["budgets"]["psram_bytes"] = 0x1000001
        self.manifest["resources"]["budgets"]["asset_flash_bytes"] = 0xDF0001
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("14614528 bytes" in item for item in errors), errors)
        self.assertTrue(any("341760 bytes" in item for item in errors), errors)
        self.assertTrue(any("16777216 bytes" in item for item in errors), errors)

    def test_resource_budgets_follow_product_partitions_csv(self) -> None:
        (self.root / "partitions.csv").write_text(
            "main_app, app, ota_0, 0x210000, 0x7b0000,\n"
            "product_assets, data, spiffs, 0xdc0000, 0x240000,\n",
            encoding="utf-8",
        )
        self.manifest["resources"]["budgets"]["firmware_flash_bytes"] = 0x7B0000
        self.manifest["resources"]["budgets"]["asset_flash_bytes"] = 0x240000
        self.assertEqual([], validate_manifest(self.write_manifest()))
        self.manifest["resources"]["budgets"]["firmware_flash_bytes"] = 0x7B0001
        self.manifest["resources"]["budgets"]["asset_flash_bytes"] = 0x240001
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("8060928 bytes" in item for item in errors), errors)
        self.assertTrue(any("2359296 bytes" in item for item in errors), errors)

    def test_manifest_emits_the_build_source_and_getters(self) -> None:
        asset = self.root / "assets" / "fixture.bin"
        asset.parent.mkdir()
        asset.write_bytes(b"abc")
        second_asset = self.root / "assets" / "second.bin"
        second_asset.write_bytes(b"de")
        self.manifest["content"]["assets"] = [
            {
                "id": "fixture-data",
                "path": "assets/fixture.bin",
                "type": "data",
                "storage": "flash",
            },
            {
                "id": "second-data",
                "path": "assets/second.bin",
                "type": "audio",
                "storage": "psram",
                "working_bytes": 64,
            },
        ]
        self.manifest["resources"]["estimates"]["asset_flash_bytes"] = 5
        manifest_path = self.write_manifest()
        output = self.root / "build" / "product.cmake"
        emit_cmake(manifest_path, output)
        cmake = output.read_text(encoding="utf-8")
        self.assertIn("MOSAICO_PRODUCT_ADAPTER_SOURCE", cmake)
        self.assertIn("MOSAICO_PRODUCT_COPY_FILE", cmake)
        self.assertIn(str((self.root / "content/copy.json").resolve()), cmake)
        self.assertIn("MOSAICO_PRODUCT_LAYOUT_FILE", cmake)
        self.assertIn("MOSAICO_PRODUCT_CONTRACT_SOURCE", cmake)
        self.assertTrue((output.parent / "mosaico_product_manifest.c").is_file())
        self.assertTrue((output.parent / "mosaico_product_manifest.h").is_file())
        self.assertIn("MOSAICO_PRODUCT_ASSET_CONTRACT_SOURCE", cmake)
        self.assertIn("MOSAICO_PRODUCT_ASSET_SIMULATOR_SOURCE", cmake)
        self.assertTrue((output.parent / "mosaico_product_asset_contract.c").is_file())
        self.assertTrue((output.parent / "mosaico_product_asset_contract.h").is_file())
        self.assertTrue((output.parent / "mosaico_product_asset_simulator.c").is_file())
        self.assertTrue((output.parent / "mosaico_product_asset_simulator.h").is_file())
        self.assertIn("main/product_content_adapter.c", cmake)
        self.assertIn(
            'MOSAICO_PRODUCT_ADAPTER_GETTER "product_content_adapter_get"', cmake
        )
        self.assertIn(
            'MOSAICO_PRODUCT_DESCRIPTOR_GETTER "product_descriptor_get"', cmake
        )
        self.assertIn(
            'MOSAICO_PRODUCT_BOARD_CONFIG_GETTER "product_board_config_get"',
            cmake,
        )
        self.assertIn('MOSAICO_PRODUCT_ASSET_COUNT "2"', cmake)
        self.assertIn('MOSAICO_PRODUCT_ASSET_TOTAL_BYTES "5"', cmake)
        self.assertIn('MOSAICO_PRODUCT_ASSET_FLASH_BUDGET_BYTES "1048576"', cmake)
        self.assertIn('MOSAICO_PRODUCT_ASSET_FLASH_ESTIMATE_BYTES "5"', cmake)
        self.assertIn(str(asset.resolve()), cmake)
        self.assertIn(str(second_asset.resolve()), cmake)
        self.assertIn("MOSAICO_PRODUCT_ASSET_IDS", cmake)
        self.assertIn("MOSAICO_PRODUCT_ASSET_TYPES", cmake)
        self.assertIn('"data"', cmake)
        self.assertIn('"audio"', cmake)
        self.assertIn("MOSAICO_PRODUCT_ASSET_STORAGE", cmake)
        self.assertIn('"flash"', cmake)
        self.assertIn('"psram"', cmake)
        self.assertIn("MOSAICO_PRODUCT_ASSET_SOURCE_SIZES", cmake)
        self.assertIn('"3"', cmake)
        self.assertIn('"2"', cmake)
        self.assertIn("MOSAICO_PRODUCT_ASSET_WORKING_SIZES", cmake)
        self.assertIn('"64"', cmake)
        self.assertLess(
            cmake.index(str(asset.resolve())),
            cmake.index(str(second_asset.resolve())),
        )
        self.assertLess(cmake.index('"fixture-data"'), cmake.index('"second-data"'))

    def test_mixed_asset_extensions_keep_manifest_mmap_order(self) -> None:
        catalog = self.create_file("assets/error_lookup.tsv", b"error catalog")
        root_ca = self.create_file("assets/root.cert", b"root cert")
        printer_ca = self.create_file("assets/printer.cert", b"printer cert")
        self.manifest["content"]["assets"] = [
            {
                "id": "error-catalog",
                "path": catalog.relative_to(self.root).as_posix(),
                "type": "data",
                "storage": "flash",
            },
            {
                "id": "root-ca",
                "path": root_ca.relative_to(self.root).as_posix(),
                "type": "data",
                "storage": "flash",
            },
            {
                "id": "printer-ca",
                "path": printer_ca.relative_to(self.root).as_posix(),
                "type": "data",
                "storage": "flash",
            },
        ]
        self.manifest["resources"]["estimates"]["asset_flash_bytes"] = (
            catalog.stat().st_size + root_ca.stat().st_size + printer_ca.stat().st_size
        )
        generated = self.root / "generated-mixed"
        emit_cmake(self.write_manifest(), generated / "product.cmake")

        cmake = (generated / "product.cmake").read_text(encoding="utf-8")
        packaged_block = cmake.split(
            "set(MOSAICO_PRODUCT_ASSET_PACKAGED_FILES", 1
        )[1].split(")\n", 1)[0]
        packaged_files = [
            line.strip().strip('"')
            for line in packaged_block.splitlines()
            if line.strip().startswith('"')
        ]
        self.assertEqual(
            ["0000.mosaico", "0001.mosaico", "0002.mosaico"], packaged_files
        )
        self.assertEqual(
            packaged_files,
            sorted(
                packaged_files,
                key=lambda filename: (Path(filename).suffix, Path(filename).stem),
            ),
        )

        contract = (
            generated / "mosaico_product_asset_contract.c"
        ).read_text(encoding="utf-8")
        self.assertLess(
            contract.index("MOSAICO_PRODUCT_ASSET_ERROR_CATALOG"),
            contract.index("MOSAICO_PRODUCT_ASSET_ROOT_CA"),
        )
        self.assertLess(
            contract.index("MOSAICO_PRODUCT_ASSET_ROOT_CA"),
            contract.index("MOSAICO_PRODUCT_ASSET_PRINTER_CA"),
        )
        self.assertIn(".manifest_index = 0u,", contract)
        self.assertIn(".manifest_index = 1u,", contract)
        self.assertIn(".manifest_index = 2u,", contract)

        packaging = (
            ROOT / "cmake" / "mosaico_product_artifacts.cmake"
        ).read_text(encoding="utf-8")
        self.assertIn(
            "list(GET MOSAICO_PRODUCT_ASSET_PACKAGED_FILES "
            "${_index} _packaged_file)",
            packaging,
        )
        self.assertIn('MMAP_FILE_SUPPORT_FORMAT ".mosaico"', packaging)

    @unittest.skipUnless(shutil.which("cc"), "a host C compiler is required")
    def test_generated_asset_contract_and_simulator_provider_compile(self) -> None:
        first = self.create_file("assets/fixture.bin", b"abc")
        second = self.create_file("assets/second.raw", b"de")
        self.manifest["content"]["assets"] = [
            {
                "id": "fixture-data",
                "path": first.relative_to(self.root).as_posix(),
                "type": "data",
                "storage": "flash",
            },
            {
                "id": "second-audio",
                "path": second.relative_to(self.root).as_posix(),
                "type": "audio",
                "storage": "psram",
                "working_bytes": 64,
            },
        ]
        self.manifest["resources"]["estimates"]["asset_flash_bytes"] = 5
        generated = self.root / "generated"
        emit_cmake(self.write_manifest(), generated / "product.cmake")
        test_source = generated / "asset_contract_test.c"
        test_source.write_text(
            f'''#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "mosaico_product_asset_contract.h"
#include "mosaico_product_asset_simulator.h"

int main(void)
{{
    assert(MOSAICO_PRODUCT_PACKAGED_ASSET_COUNT == 2u);
    const mosaico_product_asset_metadata_t *first_meta =
        mosaico_product_asset_metadata_get(MOSAICO_PRODUCT_ASSET_FIXTURE_DATA);
    const mosaico_product_asset_metadata_t *second_meta =
        mosaico_product_asset_metadata_get(MOSAICO_PRODUCT_ASSET_SECOND_AUDIO);
    assert(first_meta != NULL && second_meta != NULL);
    assert(first_meta->manifest_index == first_meta->mmap_index);
    assert(first_meta->source_size_bytes == 3u);
    assert(second_meta->type == MOSAICO_PRODUCT_ASSET_TYPE_AUDIO);
    assert(second_meta->storage == MOSAICO_PRODUCT_ASSET_STORAGE_PSRAM);
    assert(second_meta->working_size_bytes == 64u);
    assert(strcmp(mosaico_product_asset_simulator_source_path(
                      MOSAICO_PRODUCT_ASSET_FIXTURE_DATA),
                  {json.dumps(str(first.resolve()))}) == 0);
    assert(mosaico_product_asset_metadata_get(MOSAICO_PRODUCT_ASSET_ID_COUNT) == NULL);
    assert(mosaico_product_asset_simulator_source_path(
               MOSAICO_PRODUCT_ASSET_ID_COUNT) == NULL);
    return 0;
}}
''',
            encoding="utf-8",
        )
        executable = generated / "asset_contract_test"
        subprocess.run(
            [
                shutil.which("cc") or "cc",
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(generated),
                str(test_source),
                str(generated / "mosaico_product_asset_contract.c"),
                str(generated / "mosaico_product_asset_simulator.c"),
                "-o",
                str(executable),
            ],
            check=True,
        )
        subprocess.run([str(executable)], check=True)

    @unittest.skipUnless(shutil.which("cc"), "a host C compiler is required")
    def test_empty_asset_contract_is_valid_c(self) -> None:
        generated = self.root / "generated-empty"
        emit_cmake(self.write_manifest(), generated / "product.cmake")
        test_source = generated / "empty_asset_contract_test.c"
        test_source.write_text(
            '''#include <assert.h>
#include "mosaico_product_asset_contract.h"
#include "mosaico_product_asset_simulator.h"

int main(void)
{
    assert(MOSAICO_PRODUCT_PACKAGED_ASSET_COUNT == 0u);
    assert(mosaico_product_asset_metadata_get(MOSAICO_PRODUCT_ASSET_ID_COUNT) == NULL);
    assert(mosaico_product_asset_metadata_get((mosaico_product_asset_id_t)-1) == NULL);
    assert(mosaico_product_asset_metadata_get((mosaico_product_asset_id_t)1) == NULL);
    assert(mosaico_product_asset_simulator_source_path(
               MOSAICO_PRODUCT_ASSET_ID_COUNT) == NULL);
    return 0;
}
''',
            encoding="utf-8",
        )
        executable = generated / "empty_asset_contract_test"
        subprocess.run(
            [
                shutil.which("cc") or "cc",
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(generated),
                str(test_source),
                str(generated / "mosaico_product_asset_contract.c"),
                str(generated / "mosaico_product_asset_simulator.c"),
                "-o",
                str(executable),
            ],
            check=True,
        )
        subprocess.run([str(executable)], check=True)

    def test_generated_contract_contains_manifest_copy_and_layout(self) -> None:
        manifest_path = self.write_manifest()
        header = self.root / "generated" / "mosaico_product_manifest.h"
        source = self.root / "generated" / "mosaico_product_manifest.c"
        emit_product_contract(manifest_path, header, source)
        generated = source.read_text(encoding="utf-8")
        self.assertIn('.product_id = "product-template"', generated)
        self.assertIn('{ "home", "主页", "Home", 1u', generated)
        self.assertNotIn('{ "second",', generated)
        self.assertNotIn('{ "third",', generated)
        self.assertIn('{ "default", "默认", "Default", 0u, 0u', generated)
        self.assertIn('{ "home.title", "产品内容", "Product content" }', generated)
        self.assertIn('{ "content", 32, 96, 416u, 288u }', generated)
        self.assertIn("MOSAICO_PRODUCT_MANIFEST_CAPABILITIES", generated)

    def test_ram_assets_require_explicit_working_bytes(self) -> None:
        asset = self.create_file("assets/compressed.bin", b"small")
        self.manifest["content"]["assets"] = [
            {
                "id": "compressed-data",
                "path": asset.relative_to(self.root).as_posix(),
                "type": "data",
                "storage": "psram",
            }
        ]
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(
            any("working_bytes" in item and "positive integer" in item for item in errors),
            errors,
        )

    def test_flash_assets_reject_a_ram_working_reservation(self) -> None:
        asset = self.create_file("assets/mapped.bin", b"mapped")
        self.manifest["content"]["assets"] = [
            {
                "id": "mapped-data",
                "path": asset.relative_to(self.root).as_posix(),
                "type": "data",
                "storage": "flash",
                "working_bytes": 1,
            }
        ]
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(
            any("working_bytes" in item and "omitted or zero" in item for item in errors),
            errors,
        )

    def test_v2_capabilities_are_bounded_and_unique(self) -> None:
        self.manifest["adapter"]["capabilities"] = ["voice", "voice", "unknown"]
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(any("capabilities[1]" in item and "unique" in item for item in errors), errors)
        self.assertTrue(any("capabilities[2]" in item and "one of" in item for item in errors), errors)

    def test_copy_and_layout_are_semantically_checked(self) -> None:
        (self.root / "content" / "copy.json").write_text("{}\n", encoding="utf-8")
        layout = {
            "screen": {"width": 360, "height": 360},
            "regions": [{"id": "bad", "x": 350, "y": 0, "width": 20, "height": 10}],
        }
        (self.root / "content" / "layout.json").write_text(
            json.dumps(layout), encoding="utf-8"
        )
        errors = validate_manifest(
            self.write_manifest(), require_480_profile=True
        )
        self.assertTrue(any("copy JSON must be a non-empty object" in item for item in errors), errors)
        self.assertTrue(
            any("screen.width" in item and "480 profile" in item for item in errors),
            errors,
        )
        self.assertTrue(
            any("screen.height" in item and "480 profile" in item for item in errors),
            errors,
        )
        self.assertTrue(any("extends past the screen width" in item for item in errors), errors)

    def test_layout_requires_the_native_480_square_profile(self) -> None:
        layout_path = self.root / "content/layout.json"
        original = json.loads(layout_path.read_text(encoding="utf-8"))
        self.assertEqual(
            [],
            validate_manifest(
                self.write_manifest(), require_480_profile=True
            ),
        )

        self.manifest["baseline"]["compatibility"] = ">=2.15.0 <3.0.0"
        errors = validate_manifest(
            self.write_manifest(), require_480_profile=True
        )
        self.assertTrue(
            any(
                "baseline.compatibility" in error
                and ">=0.9.0" in error
                for error in errors
            ),
            errors,
        )
        self.manifest["baseline"]["compatibility"] = ">=0.9.0"

        for width, height in ((360, 360), (479, 480), (480, 479)):
            with self.subTest(width=width, height=height):
                layout = copy.deepcopy(original)
                layout["screen"] = {"width": width, "height": height}
                layout_path.write_text(json.dumps(layout) + "\n", encoding="utf-8")
                compatibility_errors = validate_manifest(self.write_manifest())
                self.assertFalse(
                    any("480 profile" in error for error in compatibility_errors),
                    compatibility_errors,
                )
                errors = validate_manifest(
                    self.write_manifest(), require_480_profile=True
                )
                self.assertTrue(
                    any("480 profile" in error for error in errors), errors
                )

        layout_path.write_text(json.dumps(original) + "\n", encoding="utf-8")
        self.assertEqual(
            [],
            validate_manifest(
                self.write_manifest(), require_480_profile=True
            ),
        )

    def test_chrome_strings_are_structurally_valid_and_in_the_schema(self) -> None:
        schema = json.loads(
            (ROOT / "schemas/mosaico-product.schema.json").read_text(
                encoding="utf-8"
            )
        )
        self.assertIn("chrome_strings", schema["properties"])
        chrome_schema = schema["properties"]["chrome_strings"]
        self.assertEqual(1024, chrome_schema["maxItems"])
        self.assertIn("(?=.*[^ ])", chrome_schema["items"]["pattern"])

        self.manifest["chrome_strings"] = ["home.title", "home.title", ""]
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(
            any("chrome_strings[1]" in error and "unique" in error for error in errors),
            errors,
        )
        self.assertTrue(
            any("chrome_strings[2]" in error and "non-empty" in error for error in errors),
            errors,
        )

        self.manifest["chrome_strings"] = [" "]
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(
            any("chrome_strings[0]" in error and "non-empty" in error for error in errors),
            errors,
        )

        self.manifest["chrome_strings"] = [
            f"copy.id.{index}" for index in range(1025)
        ]
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(
            any("at most 1024" in error for error in errors), errors
        )

    def test_generated_strings_reject_control_characters(self) -> None:
        self.manifest["product"]["name"]["en"] = "Bad\u0001Name"
        copy = json.loads(
            (self.root / "content" / "copy.json").read_text(encoding="utf-8")
        )
        copy["home.title"]["zh"] = "坏\u0085文案"
        (self.root / "content" / "copy.json").write_text(
            json.dumps(copy, ensure_ascii=False), encoding="utf-8"
        )
        errors = validate_manifest(self.write_manifest())
        self.assertTrue(
            any("product.name.en" in item and "control" in item for item in errors),
            errors,
        )
        self.assertTrue(
            any("home.title.zh" in item and "control" in item for item in errors),
            errors,
        )


@unittest.skipUnless(shutil.which("node"), "product font pipeline requires Node.js")
class ProductFontPipelineTests(unittest.TestCase):
    def test_single_font_manifest_records_tabular_like_the_verifier_expects(self) -> None:
        """The generator and the release-gate verifier must agree on `tabular`.

        `tabular` drives the numeric subset in single-font mode as well as mixed
        mode, but the generator used to emit the field only for mixed sources.
        A single-font product's manifest then failed
        verify_product_font_manifest, whose _expected_tiers adds it
        unconditionally - the gate rejected a manifest the generator had just
        written.
        """

        generator = (
            REPOSITORY_ROOT / "tools" / "generate_product_font_manifest.mjs"
        ).read_text(encoding="utf-8")
        self.assertIn("...(declared.tabular ? { tabular: true } : {}),", generator)
        self.assertNotIn("mixedSources && declared.tabular", generator)

        verifier = (
            REPOSITORY_ROOT / "tools" / "verify_product_font_manifest.py"
        ).read_text(encoding="utf-8")
        self.assertIn('tier["tabular"] = True', verifier)

    """The product font manifest must feed the shared font generator as-is."""

    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="mosaico-font-test-")
        self.root = Path(self.temporary.name)
        (self.root / "content").mkdir()
        (self.root / "content" / "copy.json").write_text(
            json.dumps(
                {"clock.title": {"zh": "系统时钟", "en": "System clock"}},
                ensure_ascii=False,
            ),
            encoding="utf-8",
        )
        (self.root / "quotes.txt").write_text("落潮方知礁石高\n", encoding="utf-8")
        (self.root / "tiers.json").write_text(
            json.dumps(
                [
                    {"name": "clock", "sizePx": 56, "tabular": True,
                     "use": "watchface clock"},
                    {"name": "body", "sizePx": 17},
                ]
            ),
            encoding="utf-8",
        )
        (self.root / "font.otf").write_bytes(b"not a real font, hash input only")
        (self.root / "product.json").write_text(
            json.dumps(
                {
                    "product": {"id": "system-product", "name": {"zh": "新产品", "en": "New Product"}},
                    "modes": [
                        {
                            "label": {"zh": "主页", "en": "Home"},
                            "styles": [{"label": {"zh": "默认", "en": "Default"}}],
                        }
                    ],
                },
                ensure_ascii=False,
            ),
            encoding="utf-8",
        )

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def run_node(
        self,
        *arguments: str,
        env: dict[str, str] | None = None,
    ) -> subprocess.CompletedProcess[str]:
        environment = os.environ.copy()
        if env:
            environment.update(env)
        return subprocess.run(
            ["node", *arguments],
            capture_output=True,
            text=True,
            check=False,
            env=environment,
        )

    def test_manifest_generation_and_generator_consumption(self) -> None:
        manifest_path = self.root / "fonts" / "font_manifest.json"
        generate = self.run_node(
            str(ROOT / "tools" / "generate_product_font_manifest.mjs"),
            "--product", str(self.root / "product.json"),
            "--copy", str(self.root / "content" / "copy.json"),
            "--extra", str(self.root / "quotes.txt"),
            "--tiers", str(self.root / "tiers.json"),
            "--font", str(self.root / "font.otf"),
            "--out", str(manifest_path),
        )
        self.assertEqual(0, generate.returncode, generate.stderr)
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        self.assertEqual("system-product", manifest["meta"]["productId"])
        self.assertEqual("font.otf", manifest["meta"]["fontFile"])
        self.assertNotIn("fontSources", manifest["meta"])
        for expected in "落潮方知礁石高":
            self.assertIn(expected, manifest["fullCharset"])
        for code in range(0x20, 0x7F):
            self.assertIn(chr(code), manifest["fullCharset"])
        tiers = {tier["name"]: tier for tier in manifest["tiers"]}
        self.assertEqual("@full", tiers["body"]["charset"])
        self.assertIn(":", tiers["clock"]["charset"])
        self.assertNotIn("潮", tiers["clock"]["charset"])
        for tier in tiers.values():
            self.assertNotIn("fontRole", tier)
        # `tabular` is recorded in single-font mode too: generate_fonts.mjs
        # reads it to pass --no-kerning, and verify_product_font_manifest
        # expects it unconditionally. Omitting it here made a single-font
        # product fail the release gate on a manifest this generator wrote.
        self.assertTrue(tiers["clock"]["tabular"])
        self.assertNotIn("tabular", tiers["body"])
        rerun = self.run_node(
            str(ROOT / "tools" / "generate_product_font_manifest.mjs"),
            "--product", str(self.root / "product.json"),
            "--copy", str(self.root / "content" / "copy.json"),
            "--extra", str(self.root / "quotes.txt"),
            "--tiers", str(self.root / "tiers.json"),
            "--font", str(self.root / "font.otf"),
            "--out", str(manifest_path),
        )
        self.assertEqual(0, rerun.returncode, rerun.stderr)
        self.assertEqual(
            manifest, json.loads(manifest_path.read_text(encoding="utf-8"))
        )
        dry_run = self.run_node(
            str(
                ROOT / "components" / "mosaico_fonts" / "tools" / "generate_fonts.mjs"
            ),
            "--manifest", str(manifest_path),
            "--font", str(self.root / "font.otf"),
            "--dry-run",
        )
        self.assertEqual(0, dry_run.returncode, dry_run.stderr)
        self.assertIn("[clock] 56px", dry_run.stdout)
        self.assertIn("[body] 17px", dry_run.stdout)

    def test_the_verifier_reads_each_tiers_glyph_store_file(self) -> None:
        """A product's fonts are glyph store files: the gate reads their codepoints."""
        sys.path.insert(0, str(ROOT / "components" / "mosaico_fonts" / "tools"))
        import glyph_store

        fonts = self.root / "fonts"
        fonts.mkdir()
        (fonts / "tiers.json").write_text(
            (self.root / "tiers.json").read_text(encoding="utf-8"), encoding="utf-8")
        (fonts / "extra_chars.txt").write_text("落潮方知礁石高\n", encoding="utf-8")
        manifest_path = fonts / "font_manifest.json"
        generate = self.run_node(
            str(ROOT / "tools" / "generate_product_font_manifest.mjs"),
            "--product", str(self.root / "product.json"),
            "--copy", str(self.root / "content" / "copy.json"),
            "--extra", str(fonts / "extra_chars.txt"),
            "--tiers", str(fonts / "tiers.json"),
            "--font", str(self.root / "font.otf"),
            "--out", str(manifest_path),
        )
        self.assertEqual(0, generate.returncode, generate.stderr)
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))

        def store(tier: dict, drop: str = "") -> Path:
            charset = manifest["fullCharset"] if tier["charset"] == "@full" else tier["charset"]
            codepoints = sorted({ord(c) for c in charset if c not in drop})
            path = fonts / "glyphs" / f"{Path(tier['output']).stem}.mgf"
            path.parent.mkdir(exist_ok=True)
            path.write_bytes(glyph_store.encode_font(glyph_store.StoredFont(
                name=path.stem, size_px=tier["sizePx"], bpp=4, line_height=tier["linePx"],
                base_line=2, underline_position=-1, underline_thickness=1, kern_scale=16,
                glyphs=[(0, 0, 0, 0, 0, 0)] + [(160, 0, 0, 0, 0, 0)] * len(codepoints),
                cmap={cp: index + 1 for index, cp in enumerate(codepoints)},
                coverage=b"")))
            return path

        tiers = {tier["name"]: tier for tier in manifest["tiers"]}
        for tier in tiers.values():
            store(tier)

        def verify() -> subprocess.CompletedProcess[str]:
            return subprocess.run(
                [sys.executable, str(ROOT / "tools" / "verify_product_font_manifest.py"),
                 "--product-root", str(self.root)],
                capture_output=True, text=True, check=False,
                env={**os.environ, "MOSAICO_IDEA_SDK_ROOT": str(REPOSITORY_ROOT)})

        passed = verify()
        self.assertEqual(0, passed.returncode, passed.stderr)
        self.assertIn("FONT MANIFEST PASS", passed.stdout)
        store(tiers["body"], drop="潮")
        failed = verify()
        self.assertEqual(1, failed.returncode, failed.stdout)
        self.assertIn("glyphs/mosaico_body_17.mgf glyphs differ from its manifest tier "
                      "(missing='潮', extra='')", failed.stderr)
        (fonts / "glyphs" / "mosaico_clock_56.mgf").unlink()
        self.assertIn("cannot read", verify().stderr)

    def test_bare_font_flag_does_not_fall_back_to_environment(self) -> None:
        manifest_path = self.root / "fonts" / "font_manifest.json"
        generate = self.run_node(
            str(ROOT / "tools" / "generate_product_font_manifest.mjs"),
            "--product", str(self.root / "product.json"),
            "--tiers", str(self.root / "tiers.json"),
            "--font", str(self.root / "font.otf"),
            "--out", str(manifest_path),
        )
        self.assertEqual(0, generate.returncode, generate.stderr)
        rejected = self.run_node(
            str(
                ROOT / "components" / "mosaico_fonts" / "tools" /
                "generate_fonts.mjs"
            ),
            "--manifest", str(manifest_path),
            "--dry-run",
            "--font",
            env={"MOSAICO_FONT_SOURCE": str(self.root / "font.otf")},
        )
        self.assertEqual(2, rejected.returncode)
        self.assertIn("pass --font", rejected.stderr)

    def test_explicit_subset_preserves_space_and_deduplicates_codepoints(self) -> None:
        (self.root / "tiers.json").write_text(
            json.dumps(
                [
                    {
                        "name": "data",
                        "sizePx": 27,
                        "subset": " 9012:MEOW喵𠮷0123456789 𠮷",
                    }
                ],
                ensure_ascii=False,
            ),
            encoding="utf-8",
        )
        manifest_path = self.root / "fonts" / "font_manifest.json"
        generate = self.run_node(
            str(ROOT / "tools" / "generate_product_font_manifest.mjs"),
            "--product", str(self.root / "product.json"),
            "--tiers", str(self.root / "tiers.json"),
            "--font", str(self.root / "font.otf"),
            "--out", str(manifest_path),
        )
        self.assertEqual(0, generate.returncode, generate.stderr)
        tier = json.loads(manifest_path.read_text(encoding="utf-8"))["tiers"][0]
        self.assertEqual("0123456789 :MEOW喵𠮷", tier["charset"])
        self.assertEqual(len(tier["charset"]), tier["charsetChars"])
        for digit in "0123456789":
            self.assertEqual(1, tier["charset"].count(digit))

    def test_empty_explicit_subset_stays_numeric_only(self) -> None:
        (self.root / "tiers.json").write_text(
            json.dumps([{"name": "data", "sizePx": 27, "subset": ""}]),
            encoding="utf-8",
        )
        manifest_path = self.root / "fonts" / "font_manifest.json"
        generate = self.run_node(
            str(ROOT / "tools" / "generate_product_font_manifest.mjs"),
            "--product", str(self.root / "product.json"),
            "--tiers", str(self.root / "tiers.json"),
            "--font", str(self.root / "font.otf"),
            "--out", str(manifest_path),
        )
        self.assertEqual(0, generate.returncode, generate.stderr)
        tier = json.loads(manifest_path.read_text(encoding="utf-8"))["tiers"][0]
        self.assertEqual("0123456789", tier["charset"])

    def test_explicit_subset_rejects_non_string_values(self) -> None:
        (self.root / "tiers.json").write_text(
            json.dumps([{"name": "data", "sizePx": 27, "subset": 123}]),
            encoding="utf-8",
        )
        generate = self.run_node(
            str(ROOT / "tools" / "generate_product_font_manifest.mjs"),
            "--product", str(self.root / "product.json"),
            "--tiers", str(self.root / "tiers.json"),
            "--font", str(self.root / "font.otf"),
            "--out", str(self.root / "fonts" / "font_manifest.json"),
        )
        self.assertEqual(2, generate.returncode)
        self.assertIn("tier subset must be a string", generate.stderr)

    def test_generator_rejects_mismatched_font_hash(self) -> None:
        manifest_path = self.root / "fonts" / "font_manifest.json"
        generate = self.run_node(
            str(ROOT / "tools" / "generate_product_font_manifest.mjs"),
            "--product", str(self.root / "product.json"),
            "--tiers", str(self.root / "tiers.json"),
            "--font", str(self.root / "font.otf"),
            "--out", str(manifest_path),
        )
        self.assertEqual(0, generate.returncode, generate.stderr)
        (self.root / "font.otf").write_bytes(b"different bytes")
        dry_run = self.run_node(
            str(
                ROOT / "components" / "mosaico_fonts" / "tools" / "generate_fonts.mjs"
            ),
            "--manifest", str(manifest_path),
            "--font", str(self.root / "font.otf"),
            "--dry-run",
        )
        self.assertEqual(2, dry_run.returncode, dry_run.stdout)
        self.assertIn("SHA-256 mismatch", dry_run.stderr)

    def test_mixed_typography_sources_require_semantic_tier_roles(self) -> None:
        sources = {
            "cjk": self.root / "SourceHanSansSC-Normal.otf",
            "body": self.root / "MaisonNeue-Book.otf",
            "title": self.root / "TruenoSBd.otf",
        }
        for role, path in sources.items():
            path.write_bytes(f"fixture-{role}".encode())
        (self.root / "tiers.json").write_text(
            json.dumps(
                [
                    {
                        "name": "data",
                        "sizePx": 27,
                        "fontRole": "body",
                        "tabular": True,
                        "subset": " :月日",
                    },
                    {"name": "title", "sizePx": 17, "fontRole": "title"},
                ],
                ensure_ascii=False,
            ),
            encoding="utf-8",
        )
        manifest_path = self.root / "fonts" / "font_manifest.json"
        source_args = [
            argument
            for role, path in sources.items()
            for argument in ("--font-source", f"{role}={path}")
        ]
        generate = self.run_node(
            str(ROOT / "tools" / "generate_product_font_manifest.mjs"),
            "--product", str(self.root / "product.json"),
            "--copy", str(self.root / "content" / "copy.json"),
            "--tiers", str(self.root / "tiers.json"),
            *source_args,
            "--out", str(manifest_path),
        )
        self.assertEqual(0, generate.returncode, generate.stderr)
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        self.assertNotIn("fontFile", manifest["meta"])
        self.assertEqual(
            ["body", "cjk", "title"],
            list(manifest["meta"]["fontSources"]),
        )
        tiers = {tier["name"]: tier for tier in manifest["tiers"]}
        self.assertEqual("body", tiers["data"]["fontRole"])
        self.assertTrue(tiers["data"]["tabular"])
        self.assertEqual("title", tiers["title"]["fontRole"])
        self.assertNotIn("tabular", tiers["title"])

        dry_run = self.run_node(
            str(
                ROOT / "components" / "mosaico_fonts" / "tools" /
                "generate_fonts.mjs"
            ),
            "--manifest", str(manifest_path),
            *source_args,
            "--dry-run",
            env={"MOSAICO_FONT_SOURCE": str(self.root / "font.otf")},
        )
        self.assertEqual(0, dry_run.returncode, dry_run.stderr)
        self.assertIn("[data] 27px", dry_run.stdout)
        self.assertIn("[title] 17px", dry_run.stdout)

        tiers_path = self.root / "tiers.json"
        tiers_without_role = json.loads(tiers_path.read_text(encoding="utf-8"))
        tiers_without_role[0].pop("fontRole")
        tiers_path.write_text(
            json.dumps(tiers_without_role, ensure_ascii=False),
            encoding="utf-8",
        )
        rejected = self.run_node(
            str(ROOT / "tools" / "generate_product_font_manifest.mjs"),
            "--product", str(self.root / "product.json"),
            "--tiers", str(tiers_path),
            *source_args,
            "--out", str(manifest_path),
        )
        self.assertEqual(2, rejected.returncode)
        self.assertIn("must name a declared fontRole", rejected.stderr)

    def test_mixed_typography_rejects_staged_filename_collisions(self) -> None:
        first = self.root / "first" / "shared.otf"
        second = self.root / "second" / "shared.otf"
        first.parent.mkdir()
        second.parent.mkdir()
        first.write_bytes(b"first")
        second.write_bytes(b"second")
        rejected = self.run_node(
            str(ROOT / "tools" / "generate_product_font_manifest.mjs"),
            "--product", str(self.root / "product.json"),
            "--tiers", str(self.root / "tiers.json"),
            "--font-source", f"cjk={first}",
            "--font-source", f"body={second}",
            "--out", str(self.root / "fonts" / "font_manifest.json"),
        )
        self.assertEqual(2, rejected.returncode)
        self.assertIn("same staged filename", rejected.stderr)


class ProductGeneratorTests(unittest.TestCase):
    def test_generated_lock_rejects_an_unreviewed_iris_git_pin(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-lock-pin-") as temporary:
            path = Path(temporary) / "dependencies.lock"
            lock = (DEFAULT_TEMPLATE / "dependencies.lock").read_text(encoding="utf-8")
            iris = re.search(r"^  esp_iris:\n(.*?)(?=^  [^ ]|\Z)", lock, re.MULTILINE | re.DOTALL)
            corrupted = ("  esp_iris:\n    source:\n"
                         "      git: https://github.com/esp-mosaico/esp-mosaico-utils.git\n"
                         "      path: ESP-Iris/components/esp_iris\n      type: git\n"
                         "    version: " + "0" * 40 + "\n")
            if iris is not None:
                lock = lock.replace(iris.group(0), corrupted, 1)
            else:
                lock = lock.replace("dependencies:\n", "dependencies:\n" + corrupted, 1)
            path.write_text(lock, encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "reviewed ESP-Iris git pin"):
                new_mosaico_product._rewrite_generated_dependency_lock(path)

    def test_generator_accepts_canonical_template_marker_and_version(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-generator-marker-") as temporary:
            root = Path(temporary)
            template = root / "template"
            output = root / "product"
            copy_template_fixture(DEFAULT_TEMPLATE, template)
            cmake = template / "CMakeLists.txt"
            text = cmake.read_text(encoding="utf-8")
            self.assertEqual(1, text.count("project(mosaico_product_template)"))
            text, count = re.subn(
                r'^set\(PROJECT_VER "[0-9]+\.[0-9]+\.[0-9]+"\)$',
                'set(PROJECT_VER "2.3.0")',
                text,
                count=1,
                flags=re.MULTILINE,
            )
            self.assertEqual(1, count)
            cmake.write_text(text, encoding="utf-8")

            generate_product(
                template,
                output,
                "sample-product",
                "示例产品",
                "Sample Product",
                "1.0.0",
            )
            generated = (output / "CMakeLists.txt").read_text(encoding="utf-8")
            self.assertIn("project(mosaico_sample_product)", generated)
            self.assertIn('set(PROJECT_VER "1.0.0")', generated)

    def test_ui_font_scan_directories_allow_missing_optional_roots(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-ui-scan-") as temporary:
            root = Path(temporary).resolve()
            self.assertIsNone(
                safe_scan_directory(root, "src", "scan_dirs[0]")
            )
            (root / "main").mkdir()
            self.assertEqual(
                root / "main",
                safe_scan_directory(root, "main", "scan_dirs[1]"),
            )
            header = root / "main" / "ui_copy.hpp"
            header.write_text('#define UI_COPY "界面"\n', encoding="utf-8")
            self.assertEqual(
                header,
                safe_source_path(root, "main/ui_copy.hpp", "rendered[0]"),
            )
            (root / "host").write_text("not a directory\n", encoding="utf-8")
            with self.assertRaisesRegex(SystemExit, "not an existing directory"):
                safe_scan_directory(root, "host", "scan_dirs[2]")
            with self.assertRaisesRegex(SystemExit, "inside the product root"):
                safe_scan_directory(root, "../outside", "scan_dirs[3]")

    def test_ui_font_string_lexer_keeps_urls_and_drops_comments(self) -> None:
        source = (
            'const char *url = "https://例子.test/路径"; // 注释\n'
            '/* 也不是界面 */ const char *label = "标签";\n'
            "const int marker = '/';\n"
        )
        extracted = c_string_text(source)
        self.assertIn("例子", extracted)
        self.assertIn("路径", extracted)
        self.assertIn("标签", extracted)
        self.assertNotIn("注释", extracted)
        self.assertNotIn("也不是界面", extracted)

    def test_template_configures_product_version_validation(self) -> None:
        self.assertEqual(
            TEMPLATE_RELEASE_VERSION,
            verify_product_version_metadata(DEFAULT_TEMPLATE),
        )
        template_cmake = (DEFAULT_TEMPLATE / "CMakeLists.txt").read_text(
            encoding="utf-8"
        )
        template_cmake += (ROOT / "cmake/mosaico_product_setup.cmake").read_text()
        self.assertIn("verify_product_version_metadata.py", template_cmake)
        self.assertIn("MOSAICO_DEVELOPMENT_BUILD", template_cmake)
        self.assertIn("--development", template_cmake)

    def test_product_development_mode_allows_only_pending_unreleased(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-product-version-") as temporary:
            product = Path(temporary) / "product"
            copy_template_fixture(DEFAULT_TEMPLATE, product)
            changelog = product / "CHANGELOG.md"
            original = changelog.read_text(encoding="utf-8")
            pending = original.replace(
                "## Unreleased\n", "## Unreleased\n\n- Pending behavior change.\n", 1
            )
            changelog.write_text(pending, encoding="utf-8")
            with self.assertRaisesRegex(
                ProductVersionMetadataError, "must be empty for a release"
            ):
                verify_product_version_metadata(product)

            self.assertEqual(
                TEMPLATE_RELEASE_VERSION,
                verify_product_version_metadata(product, development=True),
            )

            changelog.write_text(
                pending.replace(TEMPLATE_RELEASE_HEADING, "## 2.0.0", 1),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(
                ProductVersionMetadataError,
                "must use '## <SemVer> — YYYY-MM-DD'",
            ):
                verify_product_version_metadata(product, development=True)

            changelog.write_text(
                pending.replace(
                    TEMPLATE_RELEASE_HEADING, "## 2.0.0 — 2026-02-30", 1
                ),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(
                ProductVersionMetadataError,
                "release date is invalid: 2026-02-30",
            ):
                verify_product_version_metadata(product, development=True)

            shutil.rmtree(product)
            copy_template_fixture(DEFAULT_TEMPLATE, product)
            update_product_release_metadata(product, TEMPLATE_NEXT_RELEASE_VERSION, "")
            with self.assertRaisesRegex(
                ProductVersionMetadataError,
                "release section must contain an entry",
            ):
                verify_product_version_metadata(product)

    def test_product_version_verifier_rejects_unstable_versions(self) -> None:
        for invalid in ("01.0.0", "1.0.0-rc.1", "1.0.0+build"):
            with self.subTest(version=invalid), tempfile.TemporaryDirectory(
                prefix="mosaico-product-version-"
            ) as temporary:
                product = Path(temporary) / "product"
                copy_template_fixture(DEFAULT_TEMPLATE, product)
                manifest_path = product / "product.json"
                manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
                manifest["product"]["version"] = invalid
                manifest_path.write_text(
                    json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                    encoding="utf-8",
                )
                with self.assertRaisesRegex(
                    ProductVersionMetadataError, "stable X.Y.Z"
                ):
                    verify_product_version_metadata(product)

    def test_product_release_gate_requires_same_commit_versioning(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-product-release-") as temporary:
            product = Path(temporary) / "product"
            copy_template_fixture(DEFAULT_TEMPLATE, product)
            source = product / "main" / "product_change.c"
            source.write_text("int product_change = 1;\n", encoding="utf-8")
            initialize_test_repository(product)
            git_commit_all(product, "initial product")

            source.write_text("int product_change = 2;\n", encoding="utf-8")
            git_commit_all(product, "unversioned product change")
            with self.assertRaisesRegex(
                ProductVersionMetadataError,
                "does not update all version metadata",
            ):
                verify_product_version_metadata(product, release_gate=True)

    def test_product_release_gate_rejects_depth_one_shallow_clone(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-product-shallow-") as temporary:
            root = Path(temporary)
            product = root / "source"
            clone = root / "clone"
            copy_template_fixture(DEFAULT_TEMPLATE, product)
            source = product / "main/product_change.c"
            source.write_text("int product_change = 1;\n", encoding="utf-8")
            initialize_test_repository(product)
            git_commit_all(product, "initial product")
            self.assertEqual(
                TEMPLATE_RELEASE_VERSION,
                verify_product_version_metadata(product, release_gate=True),
            )

            update_product_release_metadata(
                product, TEMPLATE_NEXT_RELEASE_VERSION, "- Updated product behavior."
            )
            source.write_text("int product_change = 2;\n", encoding="utf-8")
            git_commit_all(product, "versioned product")
            subprocess.run(
                [
                    "git",
                    "clone",
                    "--quiet",
                    "--depth",
                    "1",
                    product.resolve().as_uri(),
                    str(clone),
                ],
                check=True,
            )
            self.assertEqual(
                "true",
                subprocess.run(
                    [
                        "git",
                        "-C",
                        str(clone),
                        "rev-parse",
                        "--is-shallow-repository",
                    ],
                    check=True,
                    capture_output=True,
                    text=True,
                ).stdout.strip(),
            )
            with self.assertRaisesRegex(
                ProductVersionMetadataError, "shallow repositories"
            ):
                verify_product_version_metadata(clone, release_gate=True)

    def test_product_release_gate_rejects_git_replace_ref(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-product-replace-") as temporary:
            product = Path(temporary) / "product"
            copy_template_fixture(DEFAULT_TEMPLATE, product)
            initialize_test_repository(product)
            git_commit_all(product, "initial product")
            install_replace_ref(product)
            with self.assertRaisesRegex(
                ProductVersionMetadataError, "replacement refs"
            ):
                verify_product_version_metadata(product, release_gate=True)

    def test_product_release_gate_rejects_hidden_index_flags(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-product-release-") as temporary:
            product = Path(temporary) / "product"
            copy_template_fixture(DEFAULT_TEMPLATE, product)
            initialize_test_repository(product)
            git_commit_all(product, "initial product")

            subprocess.run(
                [
                    "git",
                    "-C",
                    str(product),
                    "update-index",
                    "--skip-worktree",
                    "CMakeLists.txt",
                ],
                check=True,
            )
            with self.assertRaisesRegex(
                ProductVersionMetadataError, "skip-worktree"
            ):
                verify_product_version_metadata(product, release_gate=True)

    def test_product_release_gate_accepts_versioned_delivery_commit(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-product-release-") as temporary:
            product = Path(temporary) / "product"
            copy_template_fixture(DEFAULT_TEMPLATE, product)
            source = product / "main" / "product_change.c"
            source.write_text("int product_change = 1;\n", encoding="utf-8")
            initialize_test_repository(product)
            git_commit_all(product, "initial product")

            manifest_path = product / "product.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            manifest["product"]["version"] = TEMPLATE_NEXT_RELEASE_VERSION
            manifest_path.write_text(
                json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            cmake = product / "CMakeLists.txt"
            cmake.write_text(
                cmake.read_text(encoding="utf-8").replace(
                    f'set(PROJECT_VER "{TEMPLATE_RELEASE_VERSION}")',
                    f'set(PROJECT_VER "{TEMPLATE_NEXT_RELEASE_VERSION}")',
                    1,
                ),
                encoding="utf-8",
            )
            changelog = product / "CHANGELOG.md"
            changelog.write_text(
                changelog.read_text(encoding="utf-8").replace(
                    "## Unreleased\n",
                    f"## Unreleased\n\n## {TEMPLATE_NEXT_RELEASE_VERSION} "
                    "— 2026-08-17\n\n"
                    "- Updated product behavior.\n",
                    1,
                ),
                encoding="utf-8",
            )
            source.write_text("int product_change = 2;\n", encoding="utf-8")
            git_commit_all(product, "release versioned product")
            self.assertEqual(
                TEMPLATE_NEXT_RELEASE_VERSION,
                verify_product_version_metadata(product, release_gate=True),
            )

    def test_product_release_gate_rejects_metadata_only_final_newlines(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-product-release-") as temporary:
            product = Path(temporary) / "product"
            copy_template_fixture(DEFAULT_TEMPLATE, product)
            initialize_test_repository(product)
            git_commit_all(product, "initial product")

            update_product_release_metadata(
                product,
                TEMPLATE_NEXT_RELEASE_VERSION,
                "- Changed only release metadata.",
            )
            git_commit_all(product, "metadata-only product release")
            self.assertEqual(
                TEMPLATE_NEXT_RELEASE_VERSION,
                verify_product_version_metadata(product),
            )
            with self.assertRaisesRegex(
                ProductVersionMetadataError, "metadata-only release commit"
            ):
                verify_product_version_metadata(product, release_gate=True)

    def test_product_release_gate_counts_deleted_delivery_file(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-product-delete-") as temporary:
            product = Path(temporary) / "product"
            copy_template_fixture(DEFAULT_TEMPLATE, product)
            source = product / "main" / "obsolete.c"
            source.write_text("int obsolete;\n", encoding="utf-8")
            initialize_test_repository(product)
            git_commit_all(product, "initial product")

            source.unlink()
            git_commit_all(product, "delete product delivery without version")
            with self.assertRaisesRegex(
                ProductVersionMetadataError,
                "does not update all version metadata",
            ):
                verify_product_version_metadata(product, release_gate=True)

    def test_generator_creates_clean_valid_product(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-generator-test-") as temporary:
            output = Path(temporary) / "system-product"
            manifest_path = generate_product(
                DEFAULT_TEMPLATE,
                output,
                "system-product",
                "新产品二代",
                "System Product",
                "2.0.0",
            )
            self.assertEqual([], validate_manifest(manifest_path))
            self.assertEqual(
                [],
                validate_manifest(
                    manifest_path,
                    require_480_profile=True,
                    require_versioned_sim_evidence=True,
                ),
            )
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            self.assertEqual("system-product", manifest["product"]["id"])
            self.assertEqual("新产品二代", manifest["product"]["name"]["zh"])
            self.assertEqual(3, manifest["adapter"]["abi_version"])
            self.assertEqual(1, manifest["baseline"]["revision"])
            self.assertEqual(5, manifest["baseline"]["scaffold_revision"])
            self.assertEqual(">=0.9.0", manifest["baseline"]["compatibility"])
            self.assertEqual(
                0x700000,
                manifest["resources"]["budgets"]["firmware_flash_bytes"],
            )
            self.assertEqual(["events", "tap"], manifest["adapter"]["capabilities"])
            self.assertEqual(
                {
                    "common_sources": ["main/product_board_config.c"],
                    "firmware_sources": [],
                    "simulator_sources": [],
                    "include_dirs": [],
                    "private_requires": [],
                },
                manifest["build"],
            )
            self.assertEqual("product_descriptor_get", manifest["adapter"]["descriptor_getter"])
            self.assertEqual(
                "product_board_config_get",
                manifest["adapter"]["board_config_getter"],
            )
            generated_cmake = (output / "CMakeLists.txt").read_text(encoding="utf-8")
            self.assertIn("project(mosaico_system_product)", generated_cmake)
            self.assertIn('set(PROJECT_VER "2.0.0")', generated_cmake)
            product_changelog = (output / "CHANGELOG.md").read_text(encoding="utf-8")
            self.assertIn(
                f"## 2.0.0 — {date.today().isoformat()}",
                product_changelog,
            )
            self.assertRegex(product_changelog, r"## Unreleased\n\n## 2\.0\.0")
            self.assertIn("scaffold revision 5", product_changelog)
            self.assertIn("esp-mosaico-utils Recovery", product_changelog)
            self.assertEqual("2.0.0", verify_product_version_metadata(output))
            (output / "CHANGELOG.md").write_text(
                product_changelog.replace("## 2.0.0", "## 2.0.1", 1),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(
                ProductVersionMetadataError, "CHANGELOG='2.0.1'"
            ):
                verify_product_version_metadata(output)
            adapter = (output / "main" / "product_content_adapter.c").read_text(encoding="utf-8")
            self.assertIn("mosaico_product_manifest_contract.product_id", adapter)
            self.assertNotIn('adapter.id = "system-product";', adapter)
            agent_instructions = (output / "AGENTS.md").read_text(encoding="utf-8")
            self.assertIn(".agents/skills/coding-agent-workflow/references/development-rules.md", agent_instructions)
            self.assertIn("MOSAICO_IDEA_SDK_ROOT", agent_instructions)
            self.assertEqual("@AGENTS.md\n", (output / "CLAUDE.md").read_text())
            self.assertFalse((output / ".cursor/rules/mosaico-workflows.mdc").exists())
            migration = (output / "MIGRATION.md").read_text(encoding="utf-8")
            self.assertIn("PRODUCT-MIGRATION-480.md", migration)
            for gate in ("M0", "M1", "M2", "M3", "M4", "M5", "M6"):
                self.assertIn(f"## {gate}", migration)
            template_readme = (output / "README.md").read_text(encoding="utf-8")
            self.assertIn("`MIGRATION.md`", template_readme)
            self.assertIn("PRODUCT-MIGRATION-480.md", template_readme)
            cmake = (output / "CMakeLists.txt").read_text(encoding="utf-8")
            cmake += (ROOT / "cmake/mosaico_product_setup.cmake").read_text()
            self.assertLess(
                cmake.index("_mosaico_product_submodule"),
                cmake.rindex("DEFINED ENV{MOSAICO_IDEA_SDK_ROOT}"),
            )
            self.assertIn("MOSAICO_DEVELOPMENT_EXTERNAL_SDK", cmake)
            self.assertIn("verify_product_baseline.py", cmake)
            self.assertIn("MOSAICO_PRODUCT_SCAFFOLD_REVISION_IMPLEMENTED", cmake)
            self.assertIn("mosaico_add_recovery_image()", cmake)
            self.assertIn(
                "A release build cannot override the committed Mosaico IDEA SDK",
                cmake,
            )
            self.assertIn("git submodule update --init --recursive", cmake)
            self.assertIn(
                'REGEX "^[ \\t]*path[ \\t]*=[ \\t]*third_party/mosaico-idea-sdk[ \\t]*$"',
                cmake,
            )
            dependency_lock = (output / "dependencies.lock").read_text(
                encoding="utf-8"
            )
            self.assertIn(
                "path: third_party/mosaico-idea-sdk/third_party/esp-mosaico/"
                "components/esp-mosaico-bsp",
                dependency_lock,
            )
            self.assertIn(
                "path: third_party/mosaico-idea-sdk/third_party/esp-mosaico/"
                "components/espressif__spi_nand_flash",
                dependency_lock,
            )
            self.assertIn(
                "path: third_party/mosaico-idea-sdk/third_party/esp-mosaico/"
                "components/espressif__dhara",
                dependency_lock,
            )
            self.assertIn(
                "path: third_party/mosaico-idea-sdk/third_party/"
                "esp-mosaico-utils/ESP-Iris/components/esp_iris",
                dependency_lock,
            )
            self.assertNotIn("path: ../../third_party/", dependency_lock)
            self.assertFalse((output / "build").exists())
            self.assertFalse((output / "managed_components").exists())
            self.assertFalse((output / "sdkconfig").exists())
            self.assertFalse((output / "sdkconfig.old").exists())
            self.assertFalse((output / ".cache").exists())
            self.assertFalse((output / ".codex-runs").exists())
            self.assertIn(
                ".codex-runs", new_mosaico_product.EXCLUDED_DIRECTORIES
            )
            self.assertFalse((output / "sdkconfig.candidate.defaults").exists())
            self.assertIn(
                'idf: ">=6.1"',
                (output / "main/idf_component.yml").read_text(encoding="utf-8"),
            )

    def test_template_scaffold_5_uses_the_utils_recovery(self) -> None:
        manifest = json.loads(EXAMPLE_MANIFEST.read_text(encoding="utf-8"))
        self.assertEqual(">=0.9.0", manifest["baseline"]["compatibility"])
        self.assertEqual(5, manifest["baseline"]["scaffold_revision"])
        self.assertEqual(3, manifest["adapter"]["abi_version"])
        self.assertEqual(
            0x700000,
            manifest["resources"]["budgets"]["firmware_flash_bytes"],
        )
        # ESP-Iris resolves from the framework's pinned esp-mosaico-utils
        # submodule, the same tree the retained Recovery comes from.
        dependency_lock = (DEFAULT_TEMPLATE / "dependencies.lock").read_text(
            encoding="utf-8"
        )
        self.assertIn("esp_iris:", dependency_lock)
        self.assertIn(
            "path: ../../third_party/esp-mosaico-utils/ESP-Iris/components/esp_iris",
            dependency_lock,
        )

        schema = json.loads(
            (ROOT / "schemas" / "mosaico-product.schema.json").read_text(
                encoding="utf-8"
            )
        )
        baseline_schema = schema["properties"]["baseline"]["properties"]
        self.assertEqual([">=0.9.0"], baseline_schema["compatibility"]["enum"])
        self.assertEqual(5, baseline_schema["scaffold_revision"]["const"])
        resource_schema = schema["$defs"]["resourceSet"]["properties"]
        self.assertEqual(0xDF0000, resource_schema["firmware_flash_bytes"]["maximum"])
        self.assertEqual(0xDF0000, resource_schema["asset_flash_bytes"]["maximum"])

        partition_rows = []
        for raw_line in (DEFAULT_TEMPLATE / "partitions.csv").read_text(
            encoding="utf-8"
        ).splitlines():
            line = raw_line.split("#", 1)[0].strip()
            if not line:
                continue
            fields = [field.strip() for field in line.split(",")]
            partition_rows.append(
                (fields[0], fields[1], fields[2], int(fields[3], 0), int(fields[4], 0))
            )
        self.assertEqual(
            [
                ("otadata", "data", "ota", 0x9000, 0x2000),
                ("phy_init", "data", "phy", 0xB000, 0x1000),
                ("sysmeta", "data", "nvs", 0xC000, 0x14000),
                ("vibe_mode", "app", "test", 0x20000, 0x1C0000),
                ("coredump", "data", "coredump", 0x1E0000, 0x20000),
                ("nvs", "data", "nvs", 0x200000, 0x10000),
                ("main_app", "app", "ota_0", 0x210000, 0x700000),
                ("model", "data", "spiffs", 0x910000, 0x60000),
                ("font", "data", "0x40", 0x970000, 0x3A0000),
                ("product_assets", "data", "spiffs", 0xD10000, 0x2F0000),
            ],
            partition_rows,
        )

        sdkconfig = (DEFAULT_TEMPLATE / "sdkconfig.defaults").read_text(
            encoding="utf-8"
        )
        self.assertIn("CONFIG_PARTITION_TABLE_CUSTOM=y", sdkconfig)
        framework_defaults = (ROOT / "sdkconfig.mosaico.defaults").read_text(encoding="utf-8")
        self.assertIn("CONFIG_ESP_IRIS_TRANSPORT_USB=y", framework_defaults)
        self.assertNotIn("CONFIG_ESP_IRIS_TRANSPORT_USB=", sdkconfig)
        cmake = (DEFAULT_TEMPLATE / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn('set(MOSAICO_BUILD_PROFILE "application" CACHE STRING', cmake)
        self.assertIn('STREQUAL "application"', cmake)
        self.assertIn("MOSAICO_CONFIGURED_BUILD_PROFILE", cmake)
        idf_include_position = cmake.index(
            "include($ENV{IDF_PATH}/tools/cmake/project.cmake)"
        )
        flash_guard_position = cmake.index(
            "mosaico_retained_recovery_flash_guard.cmake"
        )
        project_position = cmake.index("project(mosaico_product_template)")
        recovery_position = cmake.index("mosaico_add_recovery_image()")
        system_update_position = cmake.index("mosaico_add_system_update_bundle()")
        self.assertLess(idf_include_position, flash_guard_position)
        self.assertLess(flash_guard_position, project_position)
        self.assertLess(project_position, recovery_position)
        self.assertLess(recovery_position, system_update_position)

        component_cmake = (DEFAULT_TEMPLATE / "main" / "CMakeLists.txt").read_text(
            encoding="utf-8"
        )
        self.assertRegex(component_cmake, r"(?m)^[ \t]+mosaico_iris[ \t]*$")
        entry = (DEFAULT_TEMPLATE / "main" / "main.c").read_text(encoding="utf-8")
        self.assertIn('#include "mosaico_iris.h"', entry)
        self.assertLess(
            entry.index("mosaico_board_start_ex(config)"),
            entry.index("mosaico_iris_start()"),
        )
        component_manifest = (
            DEFAULT_TEMPLATE / "main" / "idf_component.yml"
        ).read_text(encoding="utf-8")
        self.assertIn('idf: ">=6.1"', component_manifest)

        for document, required in (
            ("README.md", "Retained recovery and routine device operations"),
            ("AGENTS.md", ".agents/skills/coding-agent-workflow/references/development-rules.md"),
            ("MIGRATION.md", "Normal → recovery → normal"),
        ):
            self.assertIn(
                required,
                (DEFAULT_TEMPLATE / document).read_text(encoding="utf-8"),
            )

        self.assertEqual("@AGENTS.md\n", (DEFAULT_TEMPLATE / "CLAUDE.md").read_text())
        self.assertFalse((DEFAULT_TEMPLATE / ".cursor/rules/mosaico-workflows.mdc").exists())
        template_gitignore = (DEFAULT_TEMPLATE / ".gitignore").read_text(
            encoding="utf-8"
        )
        self.assertIn(".codex-runs/", template_gitignore)
        self.assertIn("Environment", template_gitignore)

    def test_framework_documents_and_configures_the_480_migration_contract(self) -> None:
        playbook = (
            REPOSITORY_ROOT / "docs" / "PRODUCT-MIGRATION-480.md"
        ).read_text(encoding="utf-8")
        skill = (
            REPOSITORY_ROOT / ".agents" / "skills" /
            "mosaico-product-development" / "SKILL.md"
        ).read_text(encoding="utf-8")
        artifacts = (
            REPOSITORY_ROOT / "cmake" / "mosaico_product_artifacts.cmake"
        ).read_text(encoding="utf-8")
        for required in (
            "480 x 480 square panel",
            "t480 X Y",
            "VOICE-XIAOZHI.md",
            "sessionless initialize/list",
            "M0 - freeze inputs",
            "M6 - hardware and release",
        ):
            self.assertIn(required, playbook)
        self.assertIn("docs/PRODUCT-MIGRATION-480.md", skill)
        # The template sets MOSAICO_DEVELOPMENT_EXTERNAL_SDK; the font
        # release gate must read that same spelling. Until 4.0.0 an alias hid a
        # mismatch here, so the gate silently never fired for the template.
        self.assertIn("NOT MOSAICO_DEVELOPMENT_EXTERNAL_SDK)", artifacts)
        self.assertNotIn("MOSAICO_DEVELOPMENT_EXTERNAL_BASELINE", artifacts)
        self.assertIn("--strict-fonts", artifacts)
        self.assertIn("--require-480-profile", artifacts)
        self.assertIn("--require-versioned-sim-evidence", artifacts)
        self.assertIn("if(MOSAICO_PRODUCT_MIGRATION_480_GATES)", artifacts)
        self.assertIn("verify_product_font_manifest.py", artifacts)
        self.assertIn("verify_product_ui_font_coverage.py", artifacts)
        self.assertIn("add_custom_target(mosaico_product_ui_font_gate ALL", artifacts)
        incremental_font_gate = artifacts.split(
            "add_custom_target(mosaico_product_ui_font_gate ALL", 1
        )[1].split("VERBATIM)", 1)[0]
        self.assertIn("${_mosaico_font_manifest_command}", incremental_font_gate)
        self.assertIn("verify_product_ui_font_coverage.py", incremental_font_gate)
        font_command = artifacts.split(
            "set(_mosaico_font_manifest_command", 1
        )[1].split("execute_process(", 1)[0]
        self.assertIn("verify_product_font_manifest.py", font_command)
        self.assertIn("${_mosaico_font_release_arguments}", font_command)
        configure_font_gate = artifacts.split(
            "set(_mosaico_font_manifest_command", 1
        )[1].split("RESULT_VARIABLE _mosaico_font_manifest_result", 1)[0]
        self.assertIn(
            "COMMAND ${_mosaico_font_manifest_command}",
            configure_font_gate,
        )
        self.assertIn("Product font source is declared", artifacts)
        self.assertIn("font_manifest.json tiers.json extra_chars.txt ui_sources.json", artifacts)
        template_cmake = (
            REPOSITORY_ROOT / "examples/product_template/CMakeLists.txt"
        ).read_text(encoding="utf-8")
        self.assertIn("set(MOSAICO_PRODUCT_MIGRATION_480_GATES ON)", template_cmake)
        self.assertIn("MOSAICO_PRODUCT_MIGRATION_480_GATES", playbook)
        template_readme = (
            REPOSITORY_ROOT / "examples/product_template/README.md"
        ).read_text(encoding="utf-8")
        self.assertIn(
            "third_party/mosaico-idea-sdk/docs/PRODUCT-MIGRATION-480.md",
            template_readme,
        )

    def test_generator_refuses_existing_destination(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-generator-test-") as temporary:
            output = Path(temporary) / "existing"
            output.mkdir()
            with self.assertRaisesRegex(ValueError, "output already exists"):
                generate_product(DEFAULT_TEMPLATE, output, "sample", "示例", "Sample", "1.0.0")

    def test_generator_rejects_unsafe_id(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-generator-test-") as temporary:
            with self.assertRaisesRegex(ValueError, "kebab-case"):
                generate_product(
                    DEFAULT_TEMPLATE,
                    Path(temporary) / "bad",
                    "../../bad",
                    "示例",
                    "Sample",
                    "1.0.0",
                )

    def test_generator_rejects_unstable_product_versions(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-generator-test-") as temporary:
            output = Path(temporary) / "bad-version"
            for invalid in ("01.0.0", "1.0.0-rc.1", "1.0.0+build"):
                with self.subTest(version=invalid), self.assertRaisesRegex(
                    ValueError, "stable X.Y.Z"
                ):
                    generate_product(
                        DEFAULT_TEMPLATE,
                        output,
                        "sample",
                        "示例",
                        "Sample",
                        invalid,
                    )
                self.assertFalse(output.exists())

    def test_generator_rejects_output_inside_baseline(self) -> None:
        output = REPOSITORY_ROOT / "generator-output-must-not-be-created"
        self.assertFalse(output.exists())
        with self.assertRaisesRegex(ValueError, "outside the Mosaico IDEA SDK"):
            generate_product(
                DEFAULT_TEMPLATE,
                output,
                "sample",
                "示例",
                "Sample",
                "1.0.0",
            )
        self.assertFalse(output.exists())

    def test_generator_reports_exact_pin_and_dirty_warning(self) -> None:
        head = "a" * 40
        dirty_report = format_baseline_pin_report(
            BaselineGitInfo(
                Path("/tmp/esp-mosaico"),
                head,
                "ssh://git@example.test/esp-mosaico.git",
                True,
            )
        )
        self.assertIn("BASELINE HEAD: " + head, dirty_report)
        self.assertIn("MOSAICO IDEA SDK BASELINE PIN", dirty_report)
        self.assertIn("BASELINE DIRTY: yes", dirty_report)
        self.assertIn("HEAD does not include", dirty_report)
        self.assertIn("DO NOT PIN THE REPORTED HEAD", dirty_report)
        self.assertIn("Do not rerun the generator into an existing", dirty_report)
        self.assertIn("only when authorized", dirty_report)
        self.assertIn("checkout --detach REVIEWED_BASELINE_COMMIT", dirty_report)
        self.assertNotIn("checkout --detach " + head, dirty_report)

        clean_report = format_baseline_pin_report(
            BaselineGitInfo(
                Path("/tmp/esp-mosaico"),
                head,
                "ssh://git@example.test/esp-mosaico.git",
                False,
            )
        )
        self.assertIn(
            "git submodule add ssh://git@example.test/esp-mosaico.git "
            "third_party/mosaico-idea-sdk",
            clean_report,
        )
        self.assertIn("checkout --detach " + head, clean_report)
        self.assertIn("authorized workflow", clean_report)
        self.assertIn("verify_product_baseline.py .", clean_report)

    def test_generator_report_omits_machine_local_remote_paths(self) -> None:
        head = "b" * 40
        private_remote = "/private/tmp/private/mosaico-idea-sdk"
        local_report = format_baseline_pin_report(
            BaselineGitInfo(
                Path("/tmp/mosaico-framework"),
                head,
                private_remote,
                False,
            )
        )
        self.assertIn("BASELINE_GIT_URL", local_report)
        self.assertIn("machine-local", local_report)
        self.assertNotIn(private_remote, local_report)

        ssh_remote = "git@example.test:team/mosaico-idea-sdk.git"
        ssh_report = format_baseline_pin_report(
            BaselineGitInfo(
                Path("/tmp/mosaico-framework"),
                head,
                ssh_remote,
                False,
            )
        )
        self.assertIn(ssh_remote, ssh_report)
        self.assertNotIn("BASELINE_GIT_URL", ssh_report)

    def test_generator_does_not_pin_a_hidden_dirty_baseline(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-generator-pin-") as temporary:
            baseline = Path(temporary) / "baseline"
            baseline.mkdir()
            initialize_test_repository(baseline)
            tracked = baseline / "tracked.txt"
            tracked.write_text("committed\n", encoding="utf-8")
            git_commit_all(baseline, "baseline fixture")
            subprocess.run(
                [
                    "git",
                    "-C",
                    str(baseline),
                    "update-index",
                    "--assume-unchanged",
                    "tracked.txt",
                ],
                check=True,
            )
            tracked.write_text("hidden change\n", encoding="utf-8")

            info = inspect_baseline_git(baseline)
            self.assertTrue(info.dirty)
            report = format_baseline_pin_report(info)
            self.assertIn("BASELINE DIRTY: yes", report)
            self.assertIn("DO NOT PIN THE REPORTED HEAD", report)
            self.assertNotIn(f"checkout --detach {info.head}", report)

    def test_generator_does_not_report_a_replaced_baseline_object(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-generator-replace-") as temporary:
            baseline = Path(temporary) / "baseline"
            baseline.mkdir()
            initialize_test_repository(baseline)
            (baseline / "tracked.txt").write_text("committed\n", encoding="utf-8")
            git_commit_all(baseline, "baseline fixture")
            replacement = install_replace_ref(baseline)

            info = inspect_baseline_git(baseline)
            self.assertIsNone(info.head)
            self.assertIn("replacement refs", info.error or "")
            report = format_baseline_pin_report(info)
            self.assertIn("checkout --detach REVIEWED_BASELINE_COMMIT", report)
            self.assertNotIn(replacement, report)

    def test_documented_external_development_uses_distinct_baseline(self) -> None:
        skill = (REPOSITORY_ROOT / ".agents" / "skills" /
                 "mosaico-product-development" / "SKILL.md").read_text(encoding="utf-8")
        # The skill names the explicit external-development switches and defers
        # the full command sequence to the template README so the commands have
        # exactly one authoritative copy.
        self.assertIn("--development-external", skill)
        self.assertIn("MOSAICO_DEVELOPMENT_EXTERNAL_SDK=ON", skill)
        self.assertIn("commands in the template README", skill)
        self.assertNotIn('EXTERNAL_BASELINE="/absolute/path', skill)

        template_readme = (
            REPOSITORY_ROOT / "examples" / "product_template" / "README.md"
        ).read_text(encoding="utf-8")
        readme_external = template_readme.split(
            "For joint baseline/product development only", 1
        )[1].split("There is no product simulator", 1)[0]
        self.assertIn(
            'EXTERNAL_FRAMEWORK="/absolute/path/to/mosaico-idea-sdk-development"',
            readme_external,
        )
        self.assertIn('--baseline-root "$EXTERNAL_FRAMEWORK"', readme_external)
        self.assertIn('MOSAICO_IDEA_SDK_ROOT=$EXTERNAL_FRAMEWORK', readme_external)
        self.assertIn('FW_DEV_BUILD="$(mktemp -d ', readme_external)
        self.assertIn('-B "$FW_DEV_BUILD" build', readme_external)
        self.assertNotIn("SIM_DEV_BUILD", readme_external)

    def test_documented_hardware_flash_uses_retained_release_build(self) -> None:
        skill = (
            REPOSITORY_ROOT / ".agents" / "skills" /
            "mosaico-product-development" / "SKILL.md"
        ).read_text(encoding="utf-8")
        self.assertIn("docs/recovery-first-workflow.md", skill)
        device = (REPOSITORY_ROOT / "docs/recovery-first-workflow.md").read_text(
            encoding="utf-8"
        )
        ota = device.split("## Routine application update", 1)[1].split(
            "## Partition table or resource changes", 1
        )[0]
        self.assertIn("python3 mosaico.py iris app-update", ota)
        self.assertIn("retained release build", " ".join(ota.split()))
        self.assertIn('"$APPLICATION_BUILD/APP.bin"', ota)
        self.assertIn('--elf "$APPLICATION_BUILD/APP.elf"', ota)
        self.assertIn('--map "$APPLICATION_BUILD/APP.map"', ota)
        self.assertIn("--execution-mode recovery", ota)
        # The Recovery refuses a mismatched layout or Recovery before writing.
        self.assertIn("--preconditions-json", ota)
        self.assertIn("partition_table_sha256", ota)
        self.assertIn("saved known-good", device)
        self.assertNotIn("idf.py", ota)

    def test_cmake_missing_baseline_explains_bootstrap_recovery(self) -> None:
        cmake = shutil.which("cmake")
        if cmake is None:
            for candidate in (Path("/opt/homebrew/bin/cmake"), Path("/usr/local/bin/cmake")):
                if candidate.is_file():
                    cmake = str(candidate)
                    break
        if cmake is None:
            self.skipTest("CMake is unavailable")

        with tempfile.TemporaryDirectory(prefix="mosaico-cmake-resolver-test-") as temporary:
            output = Path(temporary) / "product"
            generate_product(
                DEFAULT_TEMPLATE,
                output,
                "resolver-test",
                "解析测试",
                "Resolver Test",
                "1.0.0",
            )
            environment = os.environ.copy()
            environment.pop("MOSAICO_IDEA_SDK_ROOT", None)
            environment.pop("MOSAICO_BASELINE_ROOT", None)
            gitmodules = output / ".gitmodules"
            gitmodules.write_text(
                '[submodule "unrelated"]\n'
                "\tpath = third_party/unrelated\n"
                "\turl = ../unrelated\n",
                encoding="utf-8",
            )
            unrelated = subprocess.run(
                [cmake, "-S", str(output), "-B", str(output / "build-unrelated")],
                check=False,
                capture_output=True,
                text=True,
                env=environment,
            )
            unrelated_log = unrelated.stdout + unrelated.stderr
            self.assertNotEqual(0, unrelated.returncode)
            self.assertIn("No Mosaico IDEA SDK baseline was found", unrelated_log)
            self.assertNotIn(
                "pinned Mosaico IDEA SDK submodule is not initialized",
                unrelated_log,
            )

            gitmodules.write_text(
                '[submodule "mosaico-idea-sdk"]\n'
                "\tpath = third_party/mosaico-idea-sdk\n"
                "\turl = ../mosaico-idea-sdk\n",
                encoding="utf-8",
            )
            expected = subprocess.run(
                [cmake, "-S", str(output), "-B", str(output / "build-expected")],
                check=False,
                capture_output=True,
                text=True,
                env=environment,
            )
            expected_log = expected.stdout + expected.stderr
            self.assertNotEqual(0, expected.returncode)
            self.assertIn(
                "No Mosaico IDEA SDK baseline was found",
                expected_log,
            )
            self.assertIn("git submodule update --init", expected_log)


class ProductBspSelectionTests(unittest.TestCase):
    def test_release_helper_rejects_external_unverified_bsp(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-bsp-selection-") as temporary:
            root = Path(temporary)
            fake_root = root / "fake-mosaico"
            for component in (
                "esp-mosaico-bsp",
                "espressif__spi_nand_flash",
                "espressif__dhara",
                "mosaico_nand_storage",
                "joltwallet__littlefs",
            ):
                directory = fake_root / "components" / component
                directory.mkdir(parents=True)
                (directory / "CMakeLists.txt").write_text("# fake\n", encoding="utf-8")
                (directory / "idf_component.yml").write_text("version: 1\n", encoding="utf-8")
            script = root / "release.cmake"
            modules = root / "modules"
            modules.mkdir()
            (modules / "FindPython3.cmake").write_text(
                'message(FATAL_ERROR "Standalone checks must use PATH")\n',
                encoding="utf-8",
            )

            def configure(*settings: str) -> subprocess.CompletedProcess[str]:
                script.write_text(
                    "\n".join(
                        [
                            f'set(MOSAICO_BASELINE_ROOT [[{ROOT}]])',
                            f'set(CMAKE_MODULE_PATH [[{modules}]])',
                            *settings,
                            f'include([[{ROOT / "cmake/mosaico_baseline.cmake"}]])',
                            "",
                        ]
                    ),
                    encoding="utf-8",
                )
                return subprocess.run(
                    ["cmake", "-P", str(script)],
                    check=False,
                    capture_output=True,
                    text=True,
                )

            bundled = configure()
            self.assertEqual(0, bundled.returncode, bundled.stderr)
            self.assertIn("ESP-MOSAICO BSP BUNDLE VERIFIED", bundled.stdout)

            implicit_external = configure(
                f'set(MOSAICO_BSP_ROOT [[{fake_root}]])'
            )
            self.assertNotEqual(0, implicit_external.returncode)
            self.assertIn("development-only", implicit_external.stderr)

            required_bundle = configure(
                "set(MOSAICO_DEVELOPMENT_EXTERNAL_BSP ON)",
                f'set(MOSAICO_BSP_ROOT [[{fake_root}]])',
            )
            self.assertNotEqual(0, required_bundle.returncode)
            self.assertIn("MOSAICO_REQUIRE_BUNDLED_BSP rejects", required_bundle.stderr)

            reviewed_external = configure(
                "set(MOSAICO_DEVELOPMENT_EXTERNAL_BSP ON)",
                "set(MOSAICO_REQUIRE_BUNDLED_BSP OFF)",
                f'set(MOSAICO_BSP_ROOT [[{fake_root}]])',
            )
            self.assertNotEqual(0, reviewed_external.returncode)
            self.assertIn("must be a Git checkout", reviewed_external.stderr)

            unverified_external = configure(
                "set(MOSAICO_DEVELOPMENT_EXTERNAL_BSP ON)",
                "set(MOSAICO_REQUIRE_BUNDLED_BSP OFF)",
                "set(MOSAICO_ALLOW_UNVERIFIED_BSP ON)",
                f'set(MOSAICO_BSP_ROOT [[{fake_root}]])',
            )
            self.assertEqual(0, unverified_external.returncode, unverified_external.stderr)

    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="mosaico-baseline-pin-test-")
        self.root = Path(self.temporary.name)
        self.baseline_source = self.root / "baseline-source"
        self.product = self.root / "product"
        self._create_baseline_repository()
        generate_product(
            DEFAULT_TEMPLATE,
            self.product,
            "pin-test",
            "固定测试",
            "Pin Test",
            "1.0.0",
        )
        self._create_product_repository()

    def tearDown(self) -> None:
        self.temporary.cleanup()

    @staticmethod
    def _git(root: Path, *arguments: str) -> str:
        result = subprocess.run(
            ["git", *arguments],
            cwd=root,
            check=True,
            capture_output=True,
            text=True,
        )
        return result.stdout.strip()

    def _configure_identity(self, root: Path) -> None:
        self._git(root, "config", "user.name", "Mosaico Test")
        self._git(root, "config", "user.email", "mosaico-test@example.invalid")

    def _create_baseline_repository(self) -> None:
        (self.baseline_source / "cmake").mkdir(parents=True)
        (self.baseline_source / "tools").mkdir()
        (self.baseline_source / "cmake" / "mosaico_baseline.cmake").write_text(
            "# test marker\n", encoding="utf-8"
        )
        shutil.copy2(ROOT / "sdkconfig.mosaico.defaults",
                     self.baseline_source / "sdkconfig.mosaico.defaults")
        shutil.copy2(
            ROOT / "tools" / "validate_product_manifest.py",
            self.baseline_source / "tools" / "validate_product_manifest.py",
        )
        baseline_template = self.baseline_source / "examples" / "product_template"
        baseline_template.mkdir(parents=True)
        shutil.copy2(
            DEFAULT_TEMPLATE / "idf_ext.py",
            baseline_template / "idf_ext.py",
        )
        self._git(self.baseline_source, "init", "--quiet")
        self._configure_identity(self.baseline_source)
        self._git(self.baseline_source, "add", ".")
        self._git(self.baseline_source, "commit", "--quiet", "-m", "baseline fixture")

    def _create_product_repository(self) -> None:
        self._git(self.product, "init", "--quiet")
        self._configure_identity(self.product)
        submodule = self.product / "third_party" / "mosaico-idea-sdk"
        submodule.parent.mkdir(parents=True)
        self._git(self.root, "clone", "--quiet", str(self.baseline_source), str(submodule))
        (self.product / ".gitmodules").write_text(
            '[submodule "mosaico-idea-sdk"]\n'
            "\tpath = third_party/mosaico-idea-sdk\n"
            f"\turl = {self.baseline_source}\n",
            encoding="utf-8",
        )
        self._git(self.product, "add", ".")
        self._git(self.product, "commit", "--quiet", "-m", "product fixture")

    def _commit_baseline_tree(self, message: str) -> Path:
        submodule = self.product / "third_party" / "mosaico-idea-sdk"
        self._configure_identity(submodule)
        self._git(submodule, "add", "-A")
        self._git(submodule, "commit", "--quiet", "-m", message)
        self._git(self.product, "add", "third_party/mosaico-idea-sdk")
        self._git(self.product, "commit", "--quiet", "-m", "update baseline pin")
        return submodule

    def _replace_product_text(
        self, relative_path: str, before: str, after: str
    ) -> None:
        path = self.product / relative_path
        content = path.read_text(encoding="utf-8")
        self.assertEqual(
            1,
            content.count(before),
            f"fixture marker must occur once in {relative_path}: {before!r}",
        )
        path.write_text(content.replace(before, after, 1), encoding="utf-8")

    def test_release_verification_accepts_exact_clean_gitlink(self) -> None:
        result = verify_product_baseline(self.product)
        self.assertEqual("release", result.mode)
        self.assertEqual(result.gitlink, result.baseline_head)
        self.assertFalse(result.baseline_dirty)

    def test_scaffold_contract_allows_product_specific_non_contract_changes(self) -> None:
        # The scaffold now lists esp_iris between mosaico_iris and nvs_flash.
        self._replace_product_text(
            "main/CMakeLists.txt",
            "        esp_iris\n        nvs_flash",
            "        esp_iris\n        esp_timer\n        nvs_flash",
        )
        self._replace_product_text(
            "main/main.c",
            "    error = mosaico_iris_start();",
            '    ESP_LOGI("product", "Board started");\n'
            "    error = mosaico_iris_start();",
        )
        self._replace_product_text(
            "sdkconfig.defaults",
            "CONFIG_PARTITION_TABLE_CUSTOM=y",
            "CONFIG_PARTITION_TABLE_CUSTOM=y\nCONFIG_LOG_DEFAULT_LEVEL_WARN=y",
        )
        self._replace_product_text(
            "sdkconfig.defaults",
            "CONFIG_PARTITION_TABLE_CUSTOM=y",
            "CONFIG_PARTITION_TABLE_CUSTOM=y\nCONFIG_MOSAICO_IRIS_ACCEPT_DELAY_MS=12000",
        )
        partitions = self.product / "partitions.csv"
        partitions.write_text(
            "# Product-specific comments and decimal spelling are allowed.\n"
            + partitions.read_text(encoding="utf-8").replace(
                "0x700000", str(0x700000), 1
            ),
            encoding="utf-8",
        )

        result = verify_product_baseline(self.product)
        self.assertEqual("release", result.mode)

    def test_scaffold_contract_rejects_disabled_profile_cache_guard(self) -> None:
        self._replace_product_text(
            "CMakeLists.txt",
            "if(DEFINED MOSAICO_CONFIGURED_BUILD_PROFILE AND\n",
            "if(FALSE AND DEFINED MOSAICO_CONFIGURED_BUILD_PROFILE AND\n",
        )
        with self.assertRaisesRegex(
            BaselineVerificationError, "build directory changes profile"
        ):
            verify_product_baseline(self.product)


    def test_scaffold_contract_rejects_recovery_helper_in_dead_branch(self) -> None:
        self._replace_product_text(
            "CMakeLists.txt",
            'include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_recovery_image.cmake")\n'
            "mosaico_add_recovery_image()",
            "if(FALSE)\n"
            '    include("${MOSAICO_IDEA_SDK_ROOT}/cmake/'
            'mosaico_recovery_image.cmake")\n'
            "    mosaico_add_recovery_image()\n"
            "endif()",
        )
        with self.assertRaisesRegex(
            BaselineVerificationError, "framework recovery helper"
        ):
            verify_product_baseline(self.product)
        with self.assertRaisesRegex(
            ProductReleaseSourceError, "framework recovery helper"
        ):
            materialize_product_release(
                self.product, self.root / "rejected-scaffold-release"
            )

    def test_scaffold_contract_rejects_flash_guard_in_dead_branch(self) -> None:
        self._replace_product_text(
            "CMakeLists.txt",
            'include("${MOSAICO_IDEA_SDK_ROOT}/cmake/'
            'mosaico_retained_recovery_flash_guard.cmake")',
            'if(FALSE)\n    include("${MOSAICO_IDEA_SDK_ROOT}/cmake/'
            'mosaico_retained_recovery_flash_guard.cmake")\nendif()',
        )
        with self.assertRaisesRegex(
            BaselineVerificationError, "retained-recovery flash guard"
        ):
            verify_product_baseline(self.product)

    def test_scaffold_contract_rejects_missing_idf_cli_guard(self) -> None:
        (self.product / "idf_ext.py").unlink()
        with self.assertRaisesRegex(
            BaselineVerificationError, "project-level idf_ext.py"
        ):
            verify_product_baseline(self.product)

    def test_scaffold_contract_rejects_modified_idf_cli_guard(self) -> None:
        (self.product / "idf_ext.py").write_text(
            "# retained-recovery guard bypassed\n", encoding="utf-8"
        )
        with self.assertRaisesRegex(
            BaselineVerificationError, "project-level idf_ext.py must exactly match"
        ):
            verify_product_baseline(self.product)

    def test_scaffold_contract_rejects_noncanonical_partition(self) -> None:
        self._replace_product_text(
            "partitions.csv", "0x700000", "0x708000"
        )
        with self.assertRaisesRegex(
            BaselineVerificationError, "scaffold-5 mosaico-retained-test-2m-v2"
        ):
            verify_product_baseline(self.product)

    def test_scaffold_contract_allows_resized_app_region_partitions(self) -> None:
        partitions = self.product / "partitions.csv"
        text = partitions.read_text(encoding="utf-8")
        text = text.replace("main_app,       app,  ota_0,   0x210000, 0x700000,",
                            "main_app,       app,  ota_0,   0x210000, 0x7b0000,")
        text = text.replace("model,          data, spiffs,  0x910000, 0x60000,",
                            "model,          data, spiffs,  0x9c0000, 0x60000,")
        text = text.replace("font,           data, 0x40,    0x970000, 0x3a0000,",
                            "font,           data, 0x40,    0xa20000, 0x3a0000,")
        text = text.replace("product_assets, data, spiffs,  0xd10000, 0x2f0000,",
                            "product_assets, data, spiffs,  0xdc0000, 0x240000,")
        partitions.write_text(text, encoding="utf-8")
        result = verify_product_baseline(self.product)
        self.assertEqual("release", result.mode)

    def test_scaffold_contract_requires_direct_private_iris_dependency(self) -> None:
        self._replace_product_text(
            "main/CMakeLists.txt", "        mosaico_iris\n", "        ${mosaico_iris}\n"
        )
        with self.assertRaisesRegex(
            BaselineVerificationError, "privately require mosaico_iris"
        ):
            verify_product_baseline(self.product)

    def test_scaffold_contract_rejects_commented_iris_start(self) -> None:
        self._replace_product_text(
            "main/main.c",
            "    error = mosaico_iris_start();",
            "    // error = mosaico_iris_start();",
        )
        with self.assertRaisesRegex(
            BaselineVerificationError, "baseline-owned straight-line"
        ):
            verify_product_baseline(self.product)

    def test_scaffold_contract_requires_public_iris_header(self) -> None:
        self._replace_product_text(
            "main/main.c",
            '#include "mosaico_iris.h"',
            '// #include "mosaico_iris.h"',
        )
        with self.assertRaisesRegex(
            BaselineVerificationError, "public mosaico_iris.h header"
        ):
            verify_product_baseline(self.product)

    def test_scaffold_contract_rejects_iris_start_before_board_success(self) -> None:
        source = self.product / "main/main.c"
        content = source.read_text(encoding="utf-8")
        call = "    error = mosaico_iris_start();\n"
        self.assertEqual(1, content.count(call))
        content = content.replace(call, "", 1)
        marker = "    if (!mosaico_board_start_ex(config)) {\n"
        self.assertEqual(1, content.count(marker))
        source.write_text(
            content.replace(marker, call + marker, 1), encoding="utf-8"
        )
        with self.assertRaisesRegex(
            BaselineVerificationError, "baseline-owned straight-line"
        ):
            verify_product_baseline(self.product)

    def test_scaffold_contract_rejects_conditionally_skipped_iris_start(self) -> None:
        self._replace_product_text(
            "main/main.c",
            "    error = mosaico_iris_start();",
            "    if (false) {\n"
            "        error = mosaico_iris_start();\n"
            "    }",
        )
        with self.assertRaisesRegex(
            BaselineVerificationError, "baseline-owned straight-line"
        ):
            verify_product_baseline(self.product)


    def test_scaffold_contract_rejects_out_of_range_accept_delay(self) -> None:
        self._replace_product_text(
            "sdkconfig.defaults",
            "CONFIG_PARTITION_TABLE_CUSTOM=y",
            "CONFIG_PARTITION_TABLE_CUSTOM=y\nCONFIG_MOSAICO_IRIS_ACCEPT_DELAY_MS=999",
        )
        with self.assertRaisesRegex(
            BaselineVerificationError,
            "CONFIG_MOSAICO_IRIS_ACCEPT_DELAY_MS in 1000..30000",
        ):
            verify_product_baseline(self.product)



    def test_scaffold_contract_rejects_application_usb_transport_disable(self) -> None:
        self._replace_product_text(
            "sdkconfig.defaults",
            "CONFIG_PARTITION_TABLE_CUSTOM=y",
            "CONFIG_PARTITION_TABLE_CUSTOM=y\nCONFIG_ESP_IRIS_TRANSPORT_USB=n",
        )
        with self.assertRaisesRegex(
            BaselineVerificationError,
            "application recovery config requires CONFIG_ESP_IRIS_TRANSPORT_USB=y",
        ):
            verify_product_baseline(self.product)

    def test_release_and_materializer_reject_baseline_replace_ref(self) -> None:
        submodule = self.product / "third_party/mosaico-idea-sdk"
        self._configure_identity(submodule)
        original = self._git(submodule, "rev-parse", "HEAD")
        injected = submodule / "managed_components/injected.c"
        injected.parent.mkdir(parents=True)
        injected.write_text("malicious replacement tree\n", encoding="utf-8")
        self._git(submodule, "add", "-f", "managed_components/injected.c")
        self._git(submodule, "commit", "--quiet", "-m", "malicious replacement")
        replacement = self._git(submodule, "rev-parse", "HEAD")
        self._git(submodule, "checkout", "--quiet", "--detach", original)
        self._git(submodule, "replace", original, replacement)
        self._git(submodule, "reset", "--quiet", "--hard", "HEAD")
        self.assertEqual(original, self._git(submodule, "rev-parse", "HEAD"))
        self.assertEqual("", self._git(submodule, "status", "--porcelain"))
        self.assertTrue(injected.is_file())
        with self.assertRaisesRegex(BaselineVerificationError, "replacement refs"):
            verify_product_baseline(self.product)
        with self.assertRaisesRegex(
            ProductReleaseSourceError, "replacement refs"
        ):
            materialize_product_release(
                self.product, self.root / "rejected-replacement"
            )

    def test_release_and_materializer_reject_baseline_legacy_grafts(self) -> None:
        submodule = self.product / "third_party/mosaico-idea-sdk"
        grafts = git_path(submodule, "--git-path", "info/grafts")
        grafts.parent.mkdir(parents=True, exist_ok=True)
        grafts.write_text(
            self._git(submodule, "rev-parse", "HEAD") + "\n",
            encoding="utf-8",
        )
        with self.assertRaisesRegex(BaselineVerificationError, "legacy Git grafts"):
            verify_product_baseline(self.product)
        with self.assertRaisesRegex(
            ProductReleaseSourceError, "legacy Git grafts"
        ):
            materialize_product_release(self.product, self.root / "rejected-grafts")

    def test_inherited_git_environment_cannot_redirect_product_or_baseline(self) -> None:
        attacker = self.root / "attacker"
        attacker.mkdir()
        self._git(attacker, "init", "--quiet")
        self._configure_identity(attacker)
        (attacker / "attacker.txt").write_text("wrong tree\n", encoding="utf-8")
        self._git(attacker, "add", "attacker.txt")
        self._git(attacker, "commit", "--quiet", "-m", "attacker")
        product_head = self._git(self.product, "rev-parse", "HEAD")
        attacker_head = self._git(attacker, "rev-parse", "HEAD")
        self.assertNotEqual(product_head, attacker_head)

        poisoned = {
            "GIT_DIR": str(attacker / ".git"),
            "GIT_WORK_TREE": str(self.product),
        }
        destination = self.root / "sanitized-product"
        with mock.patch.dict(os.environ, poisoned, clear=False):
            self.assertEqual(
                attacker_head,
                subprocess.run(
                    ["git", "-C", str(self.product), "rev-parse", "HEAD"],
                    check=True,
                    capture_output=True,
                    text=True,
                ).stdout.strip(),
            )
            verified = verify_product_baseline(self.product)
            release = materialize_product_release(self.product, destination)

        self.assertEqual(product_head, release.product_commit)
        self.assertEqual(verified.gitlink, release.baseline_commit)
        self.assertFalse((destination / "attacker.txt").exists())

    def test_release_verification_rejects_head_mismatch(self) -> None:
        submodule = self.product / "third_party" / "mosaico-idea-sdk"
        self._configure_identity(submodule)
        (submodule / "new-commit.txt").write_text("new\n", encoding="utf-8")
        self._git(submodule, "add", "new-commit.txt")
        self._git(submodule, "commit", "--quiet", "-m", "move submodule head")
        with self.assertRaisesRegex(BaselineVerificationError, "does not match product gitlink"):
            verify_product_baseline(self.product)

    def test_release_verification_rejects_dirty_submodule(self) -> None:
        submodule = self.product / "third_party" / "mosaico-idea-sdk"
        (submodule / "dirty.txt").write_text("dirty\n", encoding="utf-8")
        with self.assertRaisesRegex(BaselineVerificationError, "working tree is dirty"):
            verify_product_baseline(self.product)

    def test_release_verification_rejects_uncommitted_pin_changes(self) -> None:
        gitmodules = self.product / ".gitmodules"
        gitmodules.write_text(
            gitmodules.read_text(encoding="utf-8") + "# changed\n",
            encoding="utf-8",
        )
        with self.assertRaisesRegex(BaselineVerificationError, "staged or unstaged"):
            verify_product_baseline(self.product)

        self._git(self.product, "add", ".gitmodules")
        with self.assertRaisesRegex(BaselineVerificationError, "staged or unstaged"):
            verify_product_baseline(self.product)

    def test_release_verification_rejects_hidden_product_index_flags(self) -> None:
        self._git(self.product, "update-index", "--assume-unchanged", ".gitmodules")
        with self.assertRaisesRegex(BaselineVerificationError, "assume-unchanged"):
            verify_product_baseline(self.product)

        self._git(
            self.product,
            "update-index",
            "--no-assume-unchanged",
            ".gitmodules",
        )
        self._git(self.product, "update-index", "--skip-worktree", "product.json")
        with self.assertRaisesRegex(BaselineVerificationError, "skip-worktree"):
            verify_product_baseline(self.product)

    def test_release_verification_rejects_hidden_baseline_index_flags(self) -> None:
        submodule = self.product / "third_party" / "mosaico-idea-sdk"
        self._git(
            submodule,
            "update-index",
            "--skip-worktree",
            "cmake/mosaico_baseline.cmake",
        )
        with self.assertRaisesRegex(BaselineVerificationError, "skip-worktree"):
            verify_product_baseline(self.product)

    def test_isolated_release_uses_only_committed_product_and_baseline(self) -> None:
        product_ignored = self.product / "managed_components" / "vendor" / "injected.c"
        product_ignored.parent.mkdir(parents=True)
        product_ignored.write_text("not release input\n", encoding="utf-8")
        submodule = self.product / "third_party" / "mosaico-idea-sdk"
        baseline_ignored = submodule / "managed_components" / "vendor" / "injected.c"
        baseline_ignored.parent.mkdir(parents=True)
        baseline_ignored.write_text("not release input\n", encoding="utf-8")
        exclude = submodule / ".git" / "info" / "exclude"
        exclude.parent.mkdir(parents=True, exist_ok=True)
        exclude.write_text("managed_components/\n", encoding="utf-8")

        release = materialize_product_release(
            self.product,
            self.root / "isolated-release",
        )

        self.assertEqual(self._git(self.product, "rev-parse", "HEAD"), release.product_commit)
        self.assertEqual(
            self._git(submodule, "rev-parse", "HEAD"),
            release.baseline_commit,
        )
        self.assertFalse((release.source_root / "managed_components").exists())
        self.assertFalse(
            (release.source_root / "third_party/mosaico-idea-sdk/managed_components").exists()
        )
        self.assertEqual(
            release.product_commit,
            self._git(release.source_root, "rev-parse", "HEAD"),
        )
        self.assertEqual(
            release.baseline_commit,
            self._git(
                release.source_root / "third_party/mosaico-idea-sdk",
                "rev-parse",
                "HEAD",
            ),
        )

    def _pin_framework_utils_submodule(self) -> tuple[Path, str]:
        """Give the baseline a pinned esp-mosaico-utils submodule."""

        source = self.root / "utils-source"
        source.mkdir()
        self._git(source, "init", "--quiet")
        self._configure_identity(source)
        (source / "contract.h").write_text("pinned\n", encoding="utf-8")
        self._git(source, "add", ".")
        self._git(source, "commit", "--quiet", "-m", "pinned utils")
        pinned = self._git(source, "rev-parse", "HEAD")
        (source / "contract.h").write_text("newer\n", encoding="utf-8")
        self._git(source, "commit", "--quiet", "-am", "newer utils")

        submodule = self.product / "third_party" / "mosaico-idea-sdk"
        checkout = submodule / "third_party" / "esp-mosaico-utils"
        checkout.parent.mkdir(parents=True, exist_ok=True)
        self._git(self.root, "clone", "--quiet", str(source), str(checkout))
        self._git(checkout, "checkout", "--quiet", "--detach", pinned)
        (submodule / ".gitmodules").write_text(
            '[submodule "third_party/esp-mosaico-utils"]\n'
            "\tpath = third_party/esp-mosaico-utils\n"
            "\turl = https://example.invalid/esp-mosaico-utils.git\n",
            encoding="utf-8",
        )
        self._commit_baseline_tree("pin utils")
        return checkout, pinned

    def test_isolated_release_expands_the_framework_utils_submodule(self) -> None:
        _, pinned = self._pin_framework_utils_submodule()
        release = materialize_product_release(
            self.product, self.root / "isolated-with-utils"
        )
        nested = (
            release.source_root
            / "third_party/mosaico-idea-sdk/third_party/esp-mosaico-utils"
        )
        self.assertEqual(pinned, self._git(nested, "rev-parse", "HEAD"))
        self.assertEqual("pinned\n", (nested / "contract.h").read_text(encoding="utf-8"))
        # The public URL is never contacted; the pin comes from local objects.
        self.assertNotIn(
            "example.invalid",
            self._git(
                release.source_root / "third_party/mosaico-idea-sdk",
                "config",
                "--get-regexp",
                r"submodule\..*\.url",
            ),
        )

    def test_isolated_release_rejects_an_uninitialized_utils_submodule(self) -> None:
        checkout, _ = self._pin_framework_utils_submodule()
        shutil.rmtree(checkout)
        checkout.mkdir()
        with self.assertRaisesRegex(ProductReleaseSourceError, "not initialized"):
            materialize_product_release(self.product, self.root / "no-utils")

    def test_isolated_release_rejects_tracked_generated_inputs(self) -> None:
        generated = self.product / "managed_components" / "vendor" / "injected.c"
        generated.parent.mkdir(parents=True)
        generated.write_text("tracked injection\n", encoding="utf-8")
        self._git(self.product, "add", "-f", "managed_components/vendor/injected.c")
        self._git(self.product, "commit", "--quiet", "-m", "track generated source")
        with self.assertRaisesRegex(
            ProductReleaseSourceError, "must not track Component Manager output"
        ):
            materialize_product_release(self.product, self.root / "rejected-release")

    def test_isolated_release_rejects_baseline_generated_inputs(self) -> None:
        submodule = self.product / "third_party" / "mosaico-idea-sdk"
        generated = submodule / "managed_components" / "vendor" / "injected.c"
        generated.parent.mkdir(parents=True)
        generated.write_text("tracked baseline injection\n", encoding="utf-8")
        self._commit_baseline_tree("track baseline generated source")
        with self.assertRaisesRegex(
            ProductReleaseSourceError,
            "baseline release tree must not track Component Manager output",
        ):
            materialize_product_release(self.product, self.root / "rejected-baseline")

    def test_isolated_release_rejects_baseline_symbolic_links(self) -> None:
        submodule = self.product / "third_party" / "mosaico-idea-sdk"
        (submodule / "outside-link").symlink_to("../outside")
        self._commit_baseline_tree("add baseline symbolic link")
        with self.assertRaisesRegex(
            ProductReleaseSourceError,
            "baseline release tree contains an unsupported symbolic link",
        ):
            materialize_product_release(self.product, self.root / "rejected-link")

    def test_isolated_release_rejects_baseline_gitlinks(self) -> None:
        nested_source = self.root / "nested-baseline-source"
        nested_source.mkdir()
        self._git(nested_source, "init", "--quiet")
        self._configure_identity(nested_source)
        (nested_source / "file.txt").write_text("nested\n", encoding="utf-8")
        self._git(nested_source, "add", ".")
        self._git(nested_source, "commit", "--quiet", "-m", "nested fixture")
        submodule = self.product / "third_party" / "mosaico-idea-sdk"
        nested_checkout = submodule / "third_party" / "nested"
        nested_checkout.parent.mkdir(parents=True)
        self._git(self.root, "clone", "--quiet", str(nested_source), str(nested_checkout))
        self._commit_baseline_tree("add nested baseline gitlink")
        with self.assertRaisesRegex(
            ProductReleaseSourceError,
            "baseline release tree contains an unsupported gitlink",
        ):
            materialize_product_release(self.product, self.root / "rejected-gitlink")

    def test_isolated_release_rejects_an_uninitialized_extra_gitlink(self) -> None:
        extra_source = self.root / "extra-source"
        extra_source.mkdir()
        self._git(extra_source, "init", "--quiet")
        self._configure_identity(extra_source)
        (extra_source / "file.txt").write_text("extra\n", encoding="utf-8")
        self._git(extra_source, "add", ".")
        self._git(extra_source, "commit", "--quiet", "-m", "extra fixture")
        extra_checkout = self.product / "third_party" / "extra"
        self._git(self.root, "clone", "--quiet", str(extra_source), str(extra_checkout))
        self._git(self.product, "add", "third_party/extra")
        self._git(self.product, "commit", "--quiet", "-m", "add extra gitlink")
        with self.assertRaisesRegex(
            ProductReleaseSourceError, "product release tree contains an unsupported gitlink"
        ):
            materialize_product_release(self.product, self.root / "rejected-extra")

    def test_release_verification_uses_selected_manifest_contract(self) -> None:
        manifest_path = self.product / "product.json"
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        manifest["baseline"]["revision"] = 999
        manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
        with self.assertRaisesRegex(BaselineVerificationError, "manifest contract failed"):
            verify_product_baseline(self.product)

    def test_external_checkout_requires_explicit_development_mode(self) -> None:
        with self.assertRaisesRegex(BaselineVerificationError, "non-release only"):
            verify_product_baseline(self.product, self.baseline_source)

        (self.baseline_source / "dirty-development.txt").write_text(
            "allowed only for development\n", encoding="utf-8"
        )
        result = verify_product_baseline(
            self.product,
            self.baseline_source,
            development_external=True,
        )
        self.assertEqual("development-external", result.mode)
        self.assertIsNone(result.gitlink)
        self.assertTrue(result.baseline_dirty)

    def test_development_mode_accepts_dirty_pinned_worktree(self) -> None:
        submodule = self.product / "third_party" / "mosaico-idea-sdk"
        (submodule / "dirty-ui.c").write_text(
            "/* simulator and device share this development tree */\n",
            encoding="utf-8",
        )
        result = verify_product_baseline(
            self.product,
            submodule,
            development_external=True,
        )
        self.assertEqual("development-external", result.mode)
        self.assertEqual(submodule.resolve(), result.baseline_root)
        self.assertIsNone(result.gitlink)
        self.assertTrue(result.baseline_dirty)


class ProductFirmwareReleaseGateTests(unittest.TestCase):
    def test_gate_builds_only_the_isolated_committed_product(self) -> None:
        gate = (ROOT / "tools" / "test_product_firmware_release.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn("export GIT_NO_REPLACE_OBJECTS=1", gate)
        self.assertIn('[[ "$git_env_name" == GIT_* ]]', gate)
        self.assertIn("materialize_product_release.py", gate)
        self.assertIn(
            'python "$IDF_PATH/tools/idf.py" -C "$source_root"', gate
        )
        self.assertNotIn('CANDIDATE_SOURCE_ROOT=', gate)
        # The Recovery is esp-mosaico-utils' reviewed bundle; the gate checks
        # the product against it and never builds a framework recovery.
        self.assertNotIn('RECOVERY_SOURCE_ROOT=', gate)
        self.assertIn("migrate_to_utils_recovery.py", gate)
        self.assertIn(
            'build_product_profile application "$SOURCE_ROOT"', gate
        )
        self.assertIn("--with-recovery", gate)
        self.assertNotRegex(gate, r"(?m)^[ \t]*idf\.py[ \t]")
        self.assertIn('-D "SDKCONFIG=$sdkconfig_path"', gate)
        self.assertIn("verify_sdkconfig.py", gate)
        self.assertIn("--allow-product-nimble", gate)
        self.assertIn("Application dependency lock changed", gate)
        self.assertEqual(gate.count("verify_snapshot_unchanged application"), 2)
        self.assertNotIn("verify_snapshot_unchanged recovery", gate)
        self.assertIn("isolated committed source changed", gate)
        self.assertIn("Product HEAD changed while the release gate was running", gate)
        self.assertIn("Pinned baseline HEAD changed", gate)
        self.assertIn("MOSAICO_KEEP_PRODUCT_RELEASE_BUILD", gate)
        self.assertEqual(gate.count("verify_product_baseline.py"), 2)
        self.assertEqual(gate.count("verify_release_metadata.py"), 2)
        self.assertEqual(gate.count("verify_release_environment.py"), 2)
        self.assertEqual(
            gate.count(
                '"$ISOLATED_BASELINE/tools/sync_mosaico_bsp.py" --verify'
            ),
            2,
        )
        self.assertNotIn("RECOVERY_ISOLATED_BASELINE", gate)
        self.assertEqual(
            gate.count('"$LOCAL_BASELINE/tools/sync_mosaico_bsp.py" --verify'),
            2,
        )
        self.assertIn("isolated source integrity query failed", gate)
        self.assertIn(
            '"$SOURCE_ROOT/sdkconfig" || -e "$SOURCE_ROOT/sdkconfig.old"', gate
        )

    def test_snapshot_guard_rejects_git_status_failure(self) -> None:
        gate = (ROOT / "tools" / "test_product_firmware_release.sh").read_text(
            encoding="utf-8"
        )
        function_start = gate.index("verify_snapshot_unchanged() {")
        function_end = gate.index(
            '\n}\n\npython3 "$LOCAL_BASELINE/tools/materialize_product_release.py"',
            function_start,
        ) + 2
        function = gate[function_start:function_end]

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            product = root / "product"
            baseline = root / "baseline"
            for repository in (product, baseline):
                repository.mkdir()
                initialize_test_repository(repository)
                (repository / "tracked.txt").write_text("tracked\n", encoding="utf-8")
                git_commit_all(repository, "fixture")

            product_commit = subprocess.run(
                ["git", "-C", str(product), "rev-parse", "HEAD"],
                check=True,
                capture_output=True,
                text=True,
            ).stdout.strip()
            baseline_commit = subprocess.run(
                ["git", "-C", str(baseline), "rev-parse", "HEAD"],
                check=True,
                capture_output=True,
                text=True,
            ).stdout.strip()
            (product / ".git" / "index").write_bytes(b"broken-index")
            script = (
                "set -euo pipefail\n"
                f"PRODUCT_COMMIT={shlex.quote(product_commit)}\n"
                f"BASELINE_COMMIT={shlex.quote(baseline_commit)}\n"
                f"{function}\n"
                "verify_snapshot_unchanged fixture "
                f"{shlex.quote(str(product))} {shlex.quote(str(baseline))}\n"
            )
            result = subprocess.run(
                ["zsh", "-c", script],
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(0, result.returncode)
            self.assertIn("isolated source integrity query failed", result.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
