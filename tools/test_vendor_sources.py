#!/usr/bin/env python3
"""Detect both patched and unpatched vendor drift against pristine source hashes."""

import hashlib
from pathlib import Path
import tempfile
import unittest

from verify_vendor_sources import verify_component


class VendorSourcesTests(unittest.TestCase):
    def test_reverse_patch_and_unpatched_file_integrity(self):
        with tempfile.TemporaryDirectory(prefix="vendor-integrity-") as directory:
            root = Path(directory)
            source = root / "vendor/example"
            source.mkdir(parents=True)
            (source / "changed.c").write_text("framework\n")
            (source / "plain.c").write_text("upstream\n")
            (source / "mosaico.patch").write_text(
                "--- a/changed.c\n+++ b/changed.c\n@@ -1 +1 @@\n-upstream\n+framework\n")
            digest = hashlib.sha256(b"upstream\n").hexdigest()
            entry = {"pristine_files": {"changed.c": digest, "plain.c": digest}}
            self.assertEqual([], verify_component(root, "example", entry))
            # Explicitly recorded test outputs are not retained source and can
            # be present locally while absent from a clean Git checkout.
            entry["ignored_generated_files"] = ["coverage.xml"]
            (source / "coverage.xml").write_text("local test result\n")
            self.assertEqual([], verify_component(root, "example", entry))
            entry["ignored_generated_files"].append("plain.c")
            self.assertTrue(any("overlap" in problem for problem in
                                verify_component(root, "example", entry)))
            entry["ignored_generated_files"].remove("plain.c")
            (source / "plain.c").write_text("unreviewed drift\n")
            self.assertTrue(any("plain.c" in problem for problem in
                                verify_component(root, "example", entry)))
            (source / "changed.c").write_text("unreviewed patch drift\n")
            self.assertTrue(any("cannot be reversed" in problem for problem in
                                verify_component(root, "example", entry)))


if __name__ == "__main__":
    unittest.main(verbosity=2)
