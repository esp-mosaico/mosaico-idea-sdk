#!/usr/bin/env python3
"""Host-only tests for the retained-recovery idf.py extension."""

from __future__ import annotations

import importlib.util
from pathlib import Path
import sys
from types import SimpleNamespace
import tempfile
import unittest
from unittest import mock

import new_mosaico_product


ROOT = Path(__file__).resolve().parents[1]
EXTENSION_PATHS = (
    ROOT / "idf_ext.py",
    ROOT / "examples" / "product_template" / "idf_ext.py",
)


def load_extension(path: Path):
    spec = importlib.util.spec_from_file_location(
        f"test_mosaico_idf_ext_{path.parent.name}", path
    )
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")
    module = importlib.util.module_from_spec(spec)
    # Never write __pycache__ beside an extension under test.
    with mock.patch.object(sys, "dont_write_bytecode", True):
        spec.loader.exec_module(module)
    return module


BSP_BUNDLE = ROOT / "third_party" / "esp-mosaico"


class IdfExtFlashGuardTests(unittest.TestCase):
    def test_bundled_bsp_adds_no_idf_extension(self) -> None:
        # The bundled BSP ships no idf.py extension of its own (the earlier
        # esp-mosaico bundle registered mosaico-flash). One added by a re-sync
        # would register actions this guard has not reviewed.
        self.assertEqual([], sorted(BSP_BUNDLE.rglob("idf_ext.py")))
        for path in EXTENSION_PATHS:
            extension = load_extension(path)
            self.assertIn("mosaico-flash", extension.BLOCKED_IDF_ACTIONS, str(path))
            with self.assertRaisesRegex(RuntimeError, "Refused action.*mosaico-flash"):
                extension.refuse_retained_recovery_writes(
                    None, None, [SimpleNamespace(name="mosaico-flash")]
                )

    def test_all_project_extensions_are_identical(self) -> None:
        canonical = EXTENSION_PATHS[0].read_bytes()
        for path in EXTENSION_PATHS[1:]:
            self.assertEqual(canonical, path.read_bytes(), str(path))

    def test_extension_registers_one_global_callback(self) -> None:
        for path in EXTENSION_PATHS:
            extension = load_extension(path)
            contract = extension.action_extensions({}, str(path.parent))
            self.assertEqual("1.0.0", contract["version"])
            self.assertEqual(
                [extension.refuse_retained_recovery_writes],
                contract["global_action_callbacks"],
            )
            self.assertNotIn("actions", contract)

    def test_safe_host_actions_remain_available(self) -> None:
        safe = (
            SimpleNamespace(name="build"),
            SimpleNamespace(name="size"),
            SimpleNamespace(name="monitor"),
            SimpleNamespace(name="read-otadata"),
        )
        for path in EXTENSION_PATHS:
            extension = load_extension(path)
            extension.refuse_retained_recovery_writes(None, None, safe)

    def test_every_reviewed_write_or_aggregate_action_is_refused(self) -> None:
        for path in EXTENSION_PATHS:
            extension = load_extension(path)
            for action in extension.BLOCKED_IDF_ACTIONS:
                with self.subTest(path=path, action=action):
                    with self.assertRaisesRegex(RuntimeError, action):
                        extension.refuse_retained_recovery_writes(
                            None, None, [SimpleNamespace(name=action)]
                        )

    def test_mixed_request_reports_all_blocked_actions(self) -> None:
        extension = load_extension(EXTENSION_PATHS[0])
        with self.assertRaisesRegex(
            RuntimeError, r"Refused action\(s\): erase-flash, merge-bin"
        ):
            extension.refuse_retained_recovery_writes(
                None,
                None,
                (
                    SimpleNamespace(name="build"),
                    SimpleNamespace(name="merge-bin"),
                    SimpleNamespace(name="erase-flash"),
                ),
            )

    def test_generator_copies_the_project_extension(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-idf-ext-") as temporary:
            output = Path(temporary) / "generated-product"
            new_mosaico_product.generate_product(
                new_mosaico_product.DEFAULT_TEMPLATE,
                output,
                "guard-test",
                "守护测试",
                "Guard Test",
                "1.0.0",
            )
            self.assertEqual(
                EXTENSION_PATHS[1].read_bytes(), (output / "idf_ext.py").read_bytes()
            )

    def test_framework_owns_no_recovery_project(self) -> None:
        # The retained Recovery comes from esp-mosaico-utils; a local recovery
        # project or prebuilt would be a second, unreviewed writer.
        # (Ignored build output from before the migration may still sit in
        # recovery/; only the project and prebuilt sources matter.)
        for stale in ("recovery/CMakeLists.txt", "recovery/main",
                      "prebuilt/recovery/manifest.json",
                      "tools/prepare_recovery.py"):
            self.assertFalse((ROOT / stale).exists(), stale)

if __name__ == "__main__":
    unittest.main()
