#!/usr/bin/env python3
"""Regression tests for the deterministic default provisioning portal asset."""

from __future__ import annotations

import gzip
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
GENERATOR = (
    ROOT / "components/mosaico_board/tools/generate_portal_asset.py"
)
PORTAL_HTML = (
    ROOT / "components/mosaico_board/assets/provisioning/portal.html"
)


def generated_bytes(c_source: str) -> bytes:
    array = c_source[
        c_source.index("const uint8_t g_board_prov_portal_gzip[]") :
        c_source.index("const size_t g_board_prov_portal_gzip_size")
    ]
    return bytes(
        int(value, 16)
        for value in re.findall(r"0x([0-9a-f]{2})", array)
    )


class ProvisioningPortalAssetTests(unittest.TestCase):
    def run_generator(
        self, source: Path, output: Path
    ) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [
                sys.executable,
                str(GENERATOR),
                "--input",
                str(source),
                "--output",
                str(output),
            ],
            check=False,
            capture_output=True,
            text=True,
        )

    def test_output_is_deterministic_and_round_trips(self) -> None:
        source = PORTAL_HTML.read_bytes()
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            first = directory / "first.c"
            second = directory / "second.c"
            self.assertEqual(
                0, self.run_generator(PORTAL_HTML, first).returncode
            )
            self.assertEqual(
                0, self.run_generator(PORTAL_HTML, second).returncode
            )
            self.assertEqual(first.read_bytes(), second.read_bytes())

            compressed = generated_bytes(first.read_text(encoding="utf-8"))
            self.assertEqual(source, gzip.decompress(compressed))
            self.assertEqual(
                bytes.fromhex("1f8b08000000000002ff"), compressed[:10]
            )
            self.assertLess(len(compressed), len(source) * 0.35)

    def test_invalid_html_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            invalid = directory / "invalid.html"
            invalid.write_text("not a portal", encoding="utf-8")
            result = self.run_generator(invalid, directory / "output.c")
            self.assertNotEqual(0, result.returncode)
            self.assertIn("does not start with an HTML doctype", result.stderr)


if __name__ == "__main__":
    unittest.main()
