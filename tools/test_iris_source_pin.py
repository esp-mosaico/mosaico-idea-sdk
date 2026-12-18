#!/usr/bin/env python3
"""Prevent a clean configure from silently using a different ESP-Iris protocol."""

from pathlib import Path
import tempfile
import unittest
import json
from unittest import mock

import verify_iris_source_pin as iris


class IrisSourcePinTests(unittest.TestCase):
    def test_environment_uses_the_canonical_pinned_cli(self):
        tool = f"{iris.UTILS}/ESP-Iris/components/esp_iris/tools/esp_iris.py"
        environment = (iris.ROOT / "Environment.template").read_text(encoding="utf-8")
        self.assertIn(f"iris_cli_path: {tool}", environment)
        self.assertTrue((iris.ROOT / tool).is_file())

    def test_manifest_version_parser_ignores_neighbor_and_nested_dependency_versions(self):
        text = ("dependencies:\n  esp_iris:\n    dependencies:\n    - name: idf\n"
                "      version: '>=5.5'\n    source:\n      type: git\n    version: " +
                "a" * 40 + "\n  next:\n    version: " + "b" * 40 + "\n")
        self.assertEqual("a" * 40, iris.version_of_iris(text))
        with self.assertRaisesRegex(ValueError, "exact"):
            iris.version_of_iris(text.replace("a" * 40, "main"))

    def test_repository_identity_accepts_equivalent_ssh_and_https_urls(self):
        expected = "github.com/dream-inception/esp-mosaico-utils"
        for url in ("https://github.com/dream-inception/esp-mosaico-utils.git",
                    "git@github.com:dream-inception/esp-mosaico-utils.git",
                    "ssh://git@github.com:22/dream-inception/esp-mosaico-utils/",
                    "https://GITHUB.COM:443/dream-inception/esp-mosaico-utils.git/"):
            with self.subTest(url=url):
                self.assertEqual(expected, iris.repository_identity(url))
        self.assertNotEqual(expected, iris.repository_identity(
            "https://github.com/esp-mosaico/esp-mosaico-utils.git"))
        self.assertNotEqual(expected, iris.repository_identity(
            "https://example.com/dream-inception/esp-mosaico-utils.git"))
        for url in ("../esp-mosaico-utils", "https://github.com/owner/../repo",
                    "https://github.com/owner/repo.git?ref=main",
                    "https://fake-secret@github.com/owner/repo.git",
                    "https://git:fake-secret@github.com/owner/repo.git"):
            with self.subTest(url=url), self.assertRaises(ValueError):
                iris.repository_identity(url)

    def test_protocol_and_source_pins_must_match_the_submodule(self):
        with tempfile.TemporaryDirectory(prefix="iris-pin-") as directory:
            root = Path(directory)
            pin = "a" * 40
            repository = "https://github.com/esp-mosaico/esp-mosaico-utils.git"
            (root / ".gitmodules").write_text(f'[submodule "utils"]\n  path = {iris.UTILS}\n'
                                              f'  url = git@github.com:esp-mosaico/esp-mosaico-utils.git\n')
            text = (f"dependencies:\n  esp_iris:\n    git: {repository}\n"
                    f"    source:\n      type: git\n      git: {repository}\n"
                    "    version: '" + pin + "'\n")
            names = ("components/mosaico_iris/idf_component.yml", "dependencies.lock",
                     "examples/product_template/dependencies.lock")
            for name in names:
                (root / name).parent.mkdir(parents=True, exist_ok=True)
                (root / name).write_text(text)
            header = root / iris.UTILS / "ESP-Iris/components/esp_iris/include/esp_iris_protocol.h"
            header.parent.mkdir(parents=True)
            header.write_text("/* prior #define ESP_IRIS_PROTOCOL_VERSION 1U */\n"
                              "#define ESP_IRIS_PROTOCOL_VERSION 2U\n")
            with mock.patch.object(iris.subprocess, "check_output", side_effect=lambda command, **kw:
                                   f"160000 {pin} 0\t{iris.UTILS}\n" if "ls-files" in command else
                                   "" if "status" in command else pin + "\n"):
                self.assertEqual([], iris.verify(root))
                (root / names[2]).write_text(text.replace(pin, "b" * 40))
                self.assertTrue(any(names[2] in problem for problem in iris.verify(root)))
                managed = root / "managed_components/esp_iris/include/esp_iris_protocol.h"
                managed.parent.mkdir(parents=True)
                managed.write_text("#define ESP_IRIS_PROTOCOL_VERSION 1U\n")
                self.assertTrue(any("wire protocol 1" in problem for problem in iris.verify(root)))
                # Local overrides may leave an old inactive managed copy. The
                # canonical source and IDF's selected component are decisive.
                (header.parent.parent / "idf_component.yml").write_text('version: "0.2.0"\n')
                for name, relative in ((names[1], f"{iris.UTILS}/ESP-Iris/components/esp_iris"),
                                       (names[2], f"../../{iris.UTILS}/ESP-Iris/components/esp_iris")):
                    (root / name).write_text("dependencies:\n  esp_iris:\n    source:\n      type: local\n"
                                            f"      path: {relative}\n    version: 0.2.0\n")
                build = root / "build-test"
                build.mkdir()
                metadata = {"build_component_info": {"esp_iris": {"dir": str(header.parent.parent)}}}
                (build / "project_description.json").write_text(json.dumps(metadata))
                self.assertEqual([], iris.verify(root, build))
                # A local override must not hide an unusable standalone URL.
                (root / names[0]).write_text(text.replace("esp-mosaico/esp-mosaico-utils",
                                                       "other-owner/esp-mosaico-utils"))
                self.assertTrue(any("standalone git repository" in p for p in iris.verify(root, build)))
                (root / names[0]).write_text(text)
                metadata["build_component_info"]["esp_iris"]["dir"] = str(managed.parent.parent)
                (build / "project_description.json").write_text(json.dumps(metadata))
                self.assertTrue(any("configured ESP-Iris" in problem for problem in iris.verify(root, build)))

    def test_git_lock_repository_must_follow_the_submodule_fork(self):
        with tempfile.TemporaryDirectory(prefix="iris-url-") as directory:
            root = Path(directory)
            pin = "a" * 40
            fork = "https://github.com/dream-inception/esp-mosaico-utils.git"
            (root / ".gitmodules").write_text(f'[submodule "utils"]\npath = {iris.UTILS}\nurl = {fork}\n')
            fallback = root / "components/mosaico_iris/idf_component.yml"
            fallback.parent.mkdir(parents=True)
            fallback.write_text(f"dependencies:\n  esp_iris:\n    git: {fork}\n    version: {pin}\n")
            lock = (f"dependencies:\n  esp_iris:\n    source:\n      type: git\n"
                    f"      git: {fork}\n    version: {pin}\n")
            for name in ("dependencies.lock", "examples/product_template/dependencies.lock"):
                target = root / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text(lock)
            header = root / iris.UTILS / "ESP-Iris/components/esp_iris/include/esp_iris_protocol.h"
            header.parent.mkdir(parents=True)
            header.write_text("#define ESP_IRIS_PROTOCOL_VERSION 2U\n")
            with mock.patch.object(iris.subprocess, "check_output", side_effect=lambda command, **kw:
                                   f"160000 {pin} 0\t{iris.UTILS}\n" if "ls-files" in command else
                                   "" if "status" in command else pin + "\n"):
                self.assertEqual([], iris.verify(root))
                for name in ("dependencies.lock", "examples/product_template/dependencies.lock"):
                    target = root / name
                    target.write_text(lock.replace("dream-inception/", "esp-mosaico/"))
                    self.assertTrue(any(name in p and "git repository" in p for p in iris.verify(root)))
                    target.write_text(lock)
                fallback.write_text(fallback.read_text().replace("dream-inception/", "esp-mosaico/"))
                self.assertTrue(any("standalone git repository" in p for p in iris.verify(root)))


if __name__ == "__main__":
    unittest.main(verbosity=2)
