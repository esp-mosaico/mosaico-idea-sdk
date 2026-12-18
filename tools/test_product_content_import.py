#!/usr/bin/env python3
"""Tests for deterministic product delivery content normalization."""

from __future__ import annotations

import unittest

from import_product_content import ImportError, normalize_copy, normalize_layout


class CopyImportTests(unittest.TestCase):
    def test_delivery_catalog_is_normalized(self) -> None:
        source = {
            "meta": {"version": "1.1"},
            "strings": {
                "product.title": {"zh-CN": "标题", "en-US": "Title"},
                "system.skip": {"zh-CN": "跳过", "en-US": "Skip"},
            },
        }
        self.assertEqual(
            {"product.title": {"zh": "标题", "en": "Title"}},
            normalize_copy(source, "product."),
        )

    def test_missing_translation_fails(self) -> None:
        with self.assertRaisesRegex(ImportError, r"\.en"):
            normalize_copy({"title": {"zh": "标题"}})


class LayoutImportTests(unittest.TestCase):
    def test_screen_elements_and_flat_layouts_are_extracted(self) -> None:
        source = {
            "screens": {
                "product.home": {
                    "elements": [
                        {"id": "product.clock", "frame": {"x": 10, "y": 20, "w": 80, "h": 40}},
                        {"x": 100, "y": 120, "w": 30, "h": 20},
                    ]
                },
                "system.panel": {
                    "elements": [{"id": "ignored", "frame": {"x": 0, "y": 0, "w": 1, "h": 1}}]
                },
            }
        }
        result = normalize_layout(source, prefix="product.")
        self.assertEqual({"width": 480, "height": 480}, result["screen"])
        self.assertEqual(2, len(result["regions"]))
        self.assertEqual("product-clock", result["regions"][0]["id"])
        self.assertEqual(30, result["regions"][1]["width"])

    def test_fractional_or_offscreen_geometry_fails(self) -> None:
        with self.assertRaisesRegex(ImportError, "fractional"):
            normalize_layout({"layouts": {"bad": {"x": 1.5, "y": 0, "w": 2, "h": 2}}})
        with self.assertRaisesRegex(ImportError, "outside"):
            normalize_layout({"layouts": {"bad": {"x": 479, "y": 0, "w": 2, "h": 2}}})

    def test_duplicate_normalized_ids_fail(self) -> None:
        source = {
            "layouts": {
                "one": {"id": "same.id", "x": 0, "y": 0, "w": 1, "h": 1},
                "two": {"id": "same-id", "x": 1, "y": 0, "w": 1, "h": 1},
            }
        }
        with self.assertRaisesRegex(ImportError, "duplicate"):
            normalize_layout(source)

    def test_normalized_layout_cannot_bypass_bounds_validation(self) -> None:
        source = {
            "screen": {"width": 480, "height": 480},
            "regions": [
                {"id": "bad", "x": 470, "y": 0, "width": 20, "height": 20}
            ],
        }
        with self.assertRaisesRegex(ImportError, "outside"):
            normalize_layout(source)

    def test_normalized_layout_screen_must_match_target(self) -> None:
        source = {
            "screen": {"width": 320, "height": 240},
            "regions": [
                {"id": "ok", "x": 0, "y": 0, "width": 10, "height": 10}
            ],
        }
        with self.assertRaisesRegex(ImportError, "expected 480x480"):
            normalize_layout(source)


if __name__ == "__main__":
    unittest.main(verbosity=2)
