#!/usr/bin/env python3
"""Tests for the deterministic UI cue asset generator and provenance gate."""

from __future__ import annotations

import json
import hashlib
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import wave
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools/generate_ui_cue_assets.py"
ASSETS = ROOT / "components/mosaico_core/assets/ui_cues"
GENERATED = ROOT / "components/mosaico_core/src/ui/mosaico_ui_cue_assets.inc"


class UiCueAssetTests(unittest.TestCase):
    def run_tool(self, *arguments: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [sys.executable, str(TOOL), *arguments],
            capture_output=True,
            text=True,
            check=False,
        )

    def test_checked_in_asset_is_current(self) -> None:
        result = self.run_tool("--check")
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)

    def test_generation_is_deterministic(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-ui-cue-test-") as temp:
            first = Path(temp) / "first.inc"
            second = Path(temp) / "second.inc"
            for output in (first, second):
                result = self.run_tool("--output", str(output))
                self.assertEqual(0, result.returncode, result.stdout)
            self.assertEqual(first.read_bytes(), second.read_bytes())
            self.assertEqual(GENERATED.read_bytes(), first.read_bytes())

    def test_modified_pcm_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-ui-cue-test-") as temp:
            copied = Path(temp) / "ui_cues"
            shutil.copytree(ASSETS, copied)
            wav = copied / "kenney/tap.wav"
            data = bytearray(wav.read_bytes())
            data[-1] ^= 0x01
            wav.write_bytes(data)
            result = self.run_tool(
                "--manifest", str(copied / "manifest.json"),
                "--output", str(Path(temp) / "out.inc"),
            )
            self.assertEqual(1, result.returncode)
            self.assertIn("WAV SHA-256 mismatch", result.stdout)

    def test_changed_event_order_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-ui-cue-test-") as temp:
            copied = Path(temp) / "ui_cues"
            shutil.copytree(ASSETS, copied)
            manifest_path = copied / "manifest.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            manifest["cues"][0]["event"] = "KEY"
            manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
            result = self.run_tool(
                "--manifest", str(manifest_path),
                "--output", str(Path(temp) / "out.inc"),
            )
            self.assertEqual(1, result.returncode)
            self.assertIn("cue 0 must map to TAP", result.stdout)

    def test_non_silent_boundary_is_rejected_even_with_updated_hashes(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mosaico-ui-cue-test-") as temp:
            copied = Path(temp) / "ui_cues"
            shutil.copytree(ASSETS, copied)
            manifest_path = copied / "manifest.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            entry = manifest["cues"][0]
            wav = copied / entry["file"]
            with wave.open(str(wav), "rb") as source:
                params = source.getparams()
                pcm = bytearray(source.readframes(source.getnframes()))
            struct.pack_into("<h", pcm, 0, 1024)
            with wave.open(str(wav), "wb") as destination:
                destination.setparams(params)
                destination.writeframes(pcm)
            entry["pcm_sha256"] = hashlib.sha256(pcm).hexdigest()
            entry["wav_sha256"] = hashlib.sha256(wav.read_bytes()).hexdigest()
            manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
            result = self.run_tool(
                "--manifest", str(manifest_path),
                "--output", str(Path(temp) / "out.inc"),
            )
            self.assertEqual(1, result.returncode)
            self.assertIn("non-silent UI cue endpoint", result.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
