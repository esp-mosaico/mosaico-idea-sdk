#!/usr/bin/env python3
"""Require vendored sources to equal recorded pristine upstream plus mosaico.patch."""

from __future__ import annotations

import argparse
import gzip
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
LOCK = ROOT / "tools/vendor_sources.lock.json"


def file_hash(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify_component(root: Path, name: str, entry: dict) -> list[str]:
    source = root / "vendor" / name
    problems = []
    generated = entry.get("generated", {})
    ignored_outputs = set(entry.get("ignored_generated_files", []))
    if ignored_outputs & entry["pristine_files"].keys():
        return ["generated output exclusions overlap retained pristine sources"]
    for name, specification in generated.items():
        try:
            digest = hashlib.sha256(gzip.decompress((source / name).read_bytes())).hexdigest()
            if digest != specification["content_sha256"]:
                problems.append(f"generated content changed: {name}")
            for path, expected in specification["input_sha256"].items():
                if file_hash(root / path) != expected:
                    problems.append(f"generated input changed: {path}; reconstruct from pinned upstream")
        except (OSError, EOFError) as error:
            problems.append(f"generated asset {name}: {error}")
    with tempfile.TemporaryDirectory(prefix="mosaico-vendor-verify-") as directory:
        restored = Path(directory) / "restored"
        shutil.copytree(source, restored)
        patch = restored / "mosaico.patch"
        result = subprocess.run(["patch", "--batch", "--fuzz=0", "-R", "-p1", "-E",
                                 "-i", str(patch)], cwd=restored, capture_output=True, text=True)
        if result.returncode:
            return problems + ["mosaico.patch cannot be reversed without fuzz: " +
                               (result.stdout + result.stderr)[-1200:]]
        actual = {path.relative_to(restored).as_posix(): file_hash(path)
                  for path in restored.rglob("*") if path.is_file() and
                  path.name != "mosaico.patch" and
                  path.relative_to(restored).as_posix() not in generated and
                  path.relative_to(restored).as_posix() not in ignored_outputs}
        expected = entry["pristine_files"]
        for name in sorted(actual.keys() | expected.keys()):
            if name not in expected:
                problems.append(f"unrecorded pristine file after reverse patch: {name}")
            elif name not in actual:
                problems.append(f"missing pristine file after reverse patch: {name}")
            elif actual[name] != expected[name]:
                problems.append(f"pristine upstream hash differs after reverse patch: {name}")
    return problems


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lock", type=Path, default=LOCK)
    args = parser.parse_args(argv)
    entries = json.loads(args.lock.read_text())["components"]
    problems = []
    for name, entry in entries.items():
        problems += [f"{name}: {problem}" for problem in verify_component(ROOT, name, entry)]
    for problem in problems:
        print(f"VENDOR: {problem}")
    print(f"VENDOR {'FAIL' if problems else 'OK'}: {len(entries)} upstream source reconstructions")
    return int(bool(problems))


if __name__ == "__main__":
    raise SystemExit(main())
