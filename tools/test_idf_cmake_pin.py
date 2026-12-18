#!/usr/bin/env python3
"""Exercise the IDF commit guard with actual CMake and tagged/shallow metadata."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class IdfCmakePinTests(unittest.TestCase):
    def check(self, *, expected=None, version="188e3e55", allow=False, missing=False):
        with tempfile.TemporaryDirectory(prefix="mosaico-idf-cmake-") as directory:
            root = Path(directory)
            subprocess.run(["git", "init", "-q", str(root)], check=True)
            subprocess.run(["git", "-C", str(root), "-c", "user.name=Test", "-c", "user.email=test@example.invalid", "commit", "-qm", "fixture", "--allow-empty"], check=True)
            commit = subprocess.check_output(["git", "-C", str(root), "rev-parse", "HEAD"], text=True).strip()
            path = root / "missing" if missing else root
            script = root / "check.cmake"
            script.write_text(f'''
include("{ROOT}/cmake/mosaico_recovery_image.cmake")
set(MOSAICO_ESP_IDF_COMMIT "{expected or commit}")
set(MOSAICO_ALLOW_IDF_MISMATCH {"ON" if allow else "OFF"})
function(idf_build_get_property output property)
  if(property STREQUAL "IDF_PATH")
    set(${{output}} "{path}" PARENT_SCOPE)
  else()
    set(${{output}} "{version}" PARENT_SCOPE)
  endif()
endfunction()
_mosaico_require_pinned_idf()
''', encoding="utf-8")
            return subprocess.run(["cmake", "-P", str(script)], capture_output=True, text=True)

    def test_exact_checkout_accepts_bare_shallow_and_tagged_display_versions(self):
        for version in ("188e3e55", "v6.2-dev-99-g188e3e55"):
            with self.subTest(version=version):
                result = self.check(version=version)
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_other_commit_and_missing_checkout_fail_even_if_display_is_forged(self):
        for missing in (False, True):
            with self.subTest(missing=missing):
                result = self.check(expected="1" * 40, version="v6.2-dev-0-g1111111", missing=missing)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("framework is pinned", " ".join(result.stderr.split()))

    def test_explicit_development_override_remains_a_warning(self):
        result = self.check(expected="1" * 40, allow=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("never install this build", result.stderr)


if __name__ == "__main__":
    unittest.main()
