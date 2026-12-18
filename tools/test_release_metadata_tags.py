#!/usr/bin/env python3
"""Keep published release headings immutable, with one exact legacy tag."""
from pathlib import Path
import unittest
from unittest.mock import patch

import verify_release_metadata as release


class ReleaseTagHistory(unittest.TestCase):
    def verify(self, tag, published, current, commit='0' * 40):
        def git(_root, *args):
            return tag if args[0] == 'tag' else commit
        with patch.object(release, '_git_output', side_effect=git), \
             patch.object(release, '_git_blob_optional', return_value=published):
            release._verify_tagged_release_headings(Path('.'), current)

    def test_frozen_legacy_tag(self):
        self.verify('v1.4.1', '## Unreleased\n', '',
                    '3dfcf43ecf350f0a825b85168ecd2a9e4aad6e0d')

    def test_legacy_exception_rejects_another_commit(self):
        with self.assertRaises(release.ReleaseMetadataError):
            self.verify('v1.4.1', '## Unreleased\n', '')

    def test_other_undated_tag_is_rejected(self):
        with self.assertRaises(release.ReleaseMetadataError):
            self.verify('v8.1.0', '## Unreleased\n', '',
                        '3dfcf43ecf350f0a825b85168ecd2a9e4aad6e0d')

    def test_published_heading_is_immutable(self):
        published = '## 8.0.0 — 2026-10-18\n'
        self.verify('v8.0.0', published, published)
        for current in ['', '## 8.0.0 — 2026-10-19\n']:
            with self.subTest(current=current), self.assertRaises(release.ReleaseMetadataError):
                self.verify('v8.0.0', published, current)


if __name__ == '__main__':
    unittest.main()
