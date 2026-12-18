#!/usr/bin/env python3
"""Deterministic tests for the product link-budget gate."""

from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path

from check_product_budget import check_budget


class ProductBudgetTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        self.manifest = self.root / "product.json"
        self.app = self.root / "product.bin"
        self.map = self.root / "product.map"
        self.size_json = self.root / "size.json"
        self.asset = self.root / "product_assets.bin"
        self.manifest.write_text(
            json.dumps(
                {
                    "resources": {
                        "budgets": {
                            "firmware_flash_bytes": 100,
                            "internal_ram_bytes": 80,
                            "psram_bytes": 1024,
                            "asset_flash_bytes": 50,
                        }
                    }
                }
            ),
            encoding="utf-8",
        )
        self.app.write_bytes(b"A" * 90)
        self.map.write_text("unused with --size-json", encoding="utf-8")
        self.size_json.write_text(
            json.dumps({"used_diram": 60, "used_dram": 0, "used_iram": 0}),
            encoding="utf-8",
        )
        self.asset.write_bytes(b"B" * 40)

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def test_passes_and_reports_measured_static_values(self) -> None:
        report = check_budget(
            self.manifest, self.app, self.map, self.asset, self.size_json
        )
        self.assertEqual(report["firmware_flash_bytes"], 90)
        self.assertEqual(report["internal_ram_bytes"], 60)
        self.assertEqual(report["asset_flash_bytes"], 40)
        self.assertEqual(report["psram_budget_bytes"], 1024)
        self.assertEqual(report["asset_psram_working_bytes"], 0)
        self.assertEqual(report["asset_internal_ram_working_bytes"], 0)
        self.assertEqual(report["internal_ram_with_asset_working_bytes"], 60)

    def test_idf6_json2_layout_reports_internal_ram(self) -> None:
        self.size_json.write_text(
            json.dumps(
                {
                    "version": "1.2",
                    "total_size": 123,
                    "layout": [
                        {"name": "Flash Code", "used": 100},
                        {"name": "DIRAM", "used": 60},
                    ],
                }
            ),
            encoding="utf-8",
        )
        report = check_budget(
            self.manifest, self.app, self.map, self.asset, self.size_json
        )
        self.assertEqual(report["internal_ram_bytes"], 60)

    def test_rejects_every_hard_budget_overrun(self) -> None:
        self.app.write_bytes(b"A" * 101)
        self.asset.write_bytes(b"B" * 51)
        self.size_json.write_text(
            json.dumps({"used_diram": 81}), encoding="utf-8"
        )
        with self.assertRaisesRegex(ValueError, "firmware Flash 101") as raised:
            check_budget(
                self.manifest, self.app, self.map, self.asset, self.size_json
            )
        message = str(raised.exception)
        self.assertIn("static internal RAM 81", message)
        self.assertIn("asset Flash 51", message)

    def test_rejects_malformed_size_report(self) -> None:
        self.size_json.write_text(
            json.dumps({"used_diram": -1}), encoding="utf-8"
        )
        with self.assertRaisesRegex(ValueError, "used_diram"):
            check_budget(
                self.manifest, self.app, self.map, self.asset, self.size_json
            )

    def test_enforces_declared_asset_working_sets(self) -> None:
        with self.assertRaisesRegex(
            ValueError, "static internal RAM plus asset working set 81"
        ):
            check_budget(
                self.manifest,
                self.app,
                self.map,
                self.asset,
                self.size_json,
                asset_internal_ram_working_bytes=21,
            )
        with self.assertRaisesRegex(ValueError, "asset PSRAM working set 1025"):
            check_budget(
                self.manifest,
                self.app,
                self.map,
                self.asset,
                self.size_json,
                asset_psram_working_bytes=1025,
            )


if __name__ == "__main__":
    unittest.main()
