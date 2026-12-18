#!/usr/bin/env python3
"""Create or verify the reviewed, minimal ESP-Mosaico BSP source bundle.

The bundle is the part of github.com/esp-mosaico/esp-mosaico-bsp that the
framework firmware builds: the BSP component and the boot-splash hand-off
component it requires. Creation reads Git objects at one reviewed commit and
never the source checkout's HEAD, index or working tree, so any clone that
holds that commit is a valid source even with unrelated local edits.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import stat
import sys
import tempfile
from pathlib import Path

from git_release_security import (
    GitReleaseSecurityError,
    require_no_git_object_overrides,
    run_no_replace,
)


REPOSITORY_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_OUTPUT = REPOSITORY_ROOT / "third_party" / "esp-mosaico"
SOURCE_MANIFEST = "SOURCE.json"
MANIFEST_SCHEMA = 2
LICENSE_FILE = "LICENSE"
LICENSE_SOURCE_PATH = "components/esp-mosaico-bsp/LICENSE"
LICENSE_SHA256 = "cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30"

UPSTREAM_URL = "https://github.com/esp-mosaico/esp-mosaico-bsp"
CANONICAL_REVISION = "92216013548b15d39ee760a7fe7cd3d86a55f2f3"
CANONICAL_TREE = "04723fdcd430727daa64be6063831654b72a633d"
SOURCE_TREES = {
    "components/esp-mosaico-bsp": "97b2022359c80d15d62b7e07e0f456e992682e6e",
    "components/espressif__spi_nand_flash": "7bf076b157a4135d842934235671b361b07a76a2",
    "components/espressif__dhara": "176a4ae799e07831e611cc5c57c8fef403eef10a",
    "components/mosaico_nand_storage": "8abf9083c7857674af2240fad0def4f4446b4f79",
    "components/joltwallet__littlefs": "c8e582c42aa8c8b65b68beae713181bd635474e4",
}
# A needed deviation from upstream is a reviewed patch under tools/patches/,
# pinned here by SHA-256 and applied on creation. Upstream 9221601 already
# carries the v1.0/v1.1/v1.2 board mapping, bsp/mosaico_boot_handoff.h,
# native SPI2 NAND / SPI3 LCD routing, and vendored spi_nand_flash 1.4.4 +
# dhara 1.1.0; the one deviation left declares esp_lcd_touch public, because
# bsp/display.h includes it and nothing else provides it once the LVGL display
# is off.
LOCAL_PATCHES = {
    "tools/patches/esp-mosaico-bsp-lcd-touch-public.patch":
        "3f9b48ded151f6009f5f8e19353a7125cee4df9230abe8b1d333173749f81e72",
}


class BundleError(ValueError):
    """Raised when the reviewed source bundle is missing or has drifted."""


OS_METADATA_FILES = frozenset({".DS_Store", "Thumbs.db", "desktop.ini"})


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256(path: Path) -> str:
    return _sha256_bytes(path.read_bytes())


def _git(source: Path, *arguments: str, binary: bool = False):
    try:
        result = run_no_replace(
            ["git", "-C", str(source), *arguments],
            check=False,
            capture_output=True,
            text=not binary,
        )
    except OSError as exc:
        raise BundleError(f"cannot execute git: {exc}") from exc
    if result.returncode != 0:
        stdout = os.fsdecode(result.stdout) if binary else result.stdout
        stderr = os.fsdecode(result.stderr) if binary else result.stderr
        reason = stderr.strip() or stdout.strip() or "git failed"
        raise BundleError(reason)
    return result.stdout


def _assert_reviewed_source(source: Path) -> None:
    if not source.is_dir():
        raise BundleError(f"ESP-Mosaico BSP source does not exist: {source}")
    try:
        require_no_git_object_overrides(source)
    except GitReleaseSecurityError as exc:
        raise BundleError(
            f"ESP-Mosaico BSP source rejects Git object identity overrides: {exc}"
        ) from exc
    commit = _git(
        source, "rev-parse", "--verify", f"{CANONICAL_REVISION}^{{commit}}"
    ).strip()
    if commit != CANONICAL_REVISION:
        raise BundleError(
            f"ESP-Mosaico BSP commit resolves to {commit}; "
            f"expected {CANONICAL_REVISION}"
        )
    tree = _git(source, "rev-parse", f"{CANONICAL_REVISION}^{{tree}}").strip()
    if tree != CANONICAL_TREE:
        raise BundleError(
            f"ESP-Mosaico BSP tree is {tree}; expected {CANONICAL_TREE}"
        )
    for relative, expected in SOURCE_TREES.items():
        actual = _git(
            source, "rev-parse", f"{CANONICAL_REVISION}:{relative}"
        ).strip()
        if actual != expected:
            raise BundleError(
                f"ESP-Mosaico BSP {relative} tree is {actual}; expected {expected}"
            )


def _source_inventory(source: Path) -> dict[str, tuple[str, bytes]]:
    output = _git(
        source,
        "ls-tree",
        "-r",
        "-z",
        CANONICAL_REVISION,
        "--",
        *SOURCE_TREES,
        binary=True,
    )
    inventory: dict[str, tuple[str, bytes]] = {}
    for record in output.split(b"\0"):
        if not record:
            continue
        metadata, raw_path = record.split(b"\t", 1)
        mode, object_type, object_id = metadata.decode("ascii").split()
        if object_type != "blob" or mode not in {"100644", "100755"}:
            raise BundleError(
                f"unsupported source entry {os.fsdecode(raw_path)!r}: "
                f"{mode} {object_type}"
            )
        relative = os.fsdecode(raw_path)
        blob = _git(source, "cat-file", "blob", object_id, binary=True)
        inventory[relative] = (mode, blob)
    if not inventory:
        raise BundleError("reviewed ESP-Mosaico BSP source inventory is empty")
    return inventory


def _expected_metadata() -> dict[str, object]:
    return {
        "schema": MANIFEST_SCHEMA,
        "upstream": UPSTREAM_URL,
        "canonical_revision": CANONICAL_REVISION,
        "canonical_tree": CANONICAL_TREE,
        "source_trees": SOURCE_TREES,
        "local_patches": LOCAL_PATCHES,
        "license": "Apache-2.0",
        "license_file": LICENSE_FILE,
        "license_source": LICENSE_SOURCE_PATH,
        "license_sha256": LICENSE_SHA256,
    }


def _manifest_for(inventory: dict[str, tuple[str, bytes]]) -> dict[str, object]:
    return {
        **_expected_metadata(),
        "files": {
            relative: {
                "mode": mode,
                "sha256": _sha256_bytes(blob),
                "size": len(blob),
            }
            for relative, (mode, blob) in sorted(inventory.items())
        },
    }


def _verified_patch_paths() -> list[Path]:
    patches: list[Path] = []
    for relative, expected_sha256 in LOCAL_PATCHES.items():
        patch = REPOSITORY_ROOT / relative
        if not patch.is_file():
            raise BundleError(f"ESP-Mosaico BSP local patch is missing: {patch}")
        if _sha256(patch) != expected_sha256:
            raise BundleError(f"ESP-Mosaico BSP local patch has drifted: {relative}")
        patches.append(patch)
    return patches


def _apply_local_patches(staged: Path) -> None:
    for patch in _verified_patch_paths():
        try:
            # Same release rule as every other Git call: ignore replace refs.
            result = run_no_replace(
                [
                    "git",
                    "apply",
                    "--no-index",
                    "--unsafe-paths",
                    f"--directory={staged}",
                    "--unidiff-zero",
                    "--whitespace=nowarn",
                    str(patch),
                ],
                cwd=REPOSITORY_ROOT,
                check=False,
                capture_output=True,
                text=True,
            )
        except OSError as exc:
            raise BundleError(
                f"cannot apply ESP-Mosaico BSP local patch: {exc}"
            ) from exc
        if result.returncode != 0:
            reason = result.stderr.strip() or result.stdout.strip() or "git apply failed"
            raise BundleError(f"cannot apply {patch.name}: {reason}")


def _inventory_from_staged(
    staged: Path, source_inventory: dict[str, tuple[str, bytes]]
) -> dict[str, tuple[str, bytes]]:
    return {
        relative: (mode, (staged / relative).read_bytes())
        for relative, (mode, _blob) in source_inventory.items()
    }


def sync_bundle(source: Path, output: Path) -> None:
    source = source.resolve()
    output = output.resolve()
    _assert_reviewed_source(source)
    inventory = _source_inventory(source)
    try:
        license_blob = inventory[LICENSE_SOURCE_PATH][1]
    except KeyError as exc:
        raise BundleError(
            f"the reviewed source omits its Apache-2.0 license: {LICENSE_SOURCE_PATH}"
        ) from exc
    if _sha256_bytes(license_blob) != LICENSE_SHA256:
        raise BundleError("the reviewed Apache-2.0 license blob has changed")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(
        prefix="mosaico-bsp-bundle-", dir=output.parent
    ) as temporary:
        staged = Path(temporary) / output.name
        staged.mkdir()
        for relative, (mode, blob) in inventory.items():
            destination = staged / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            destination.write_bytes(blob)
            destination.chmod(0o755 if mode == "100755" else 0o644)
        _apply_local_patches(staged)
        manifest = _manifest_for(_inventory_from_staged(staged, inventory))
        (staged / LICENSE_FILE).write_bytes(license_blob)
        (staged / SOURCE_MANIFEST).write_text(
            json.dumps(manifest, indent=2, sort_keys=True) + "\n",
            encoding="utf-8",
        )
        verify_bundle(staged)
        if output.exists():
            if output == Path(output.anchor) or len(output.parts) < 3:
                raise BundleError(f"refusing unsafe output replacement: {output}")
            shutil.rmtree(output)
        shutil.copytree(staged, output)
    verify_bundle(output)


def verify_bundle(output: Path) -> None:
    output = output.resolve()
    manifest_path = output / SOURCE_MANIFEST
    if not manifest_path.is_file():
        raise BundleError(
            f"ESP-Mosaico BSP source manifest is missing: {manifest_path}"
        )
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise BundleError(
            f"cannot read ESP-Mosaico BSP source manifest: {exc}"
        ) from exc
    if not isinstance(manifest, dict):
        raise BundleError("ESP-Mosaico BSP source manifest is not an object")

    for key, expected in _expected_metadata().items():
        if manifest.get(key) != expected:
            raise BundleError(
                f"ESP-Mosaico BSP source manifest {key} does not match the "
                "reviewed value"
            )
    unknown = sorted(set(manifest) - set(_expected_metadata()) - {"files"})
    if unknown:
        raise BundleError(
            f"ESP-Mosaico BSP source manifest has unreviewed keys: {unknown}"
        )
    _verified_patch_paths()

    recorded = manifest.get("files")
    if not isinstance(recorded, dict) or not recorded:
        raise BundleError("ESP-Mosaico BSP source manifest has no file inventory")
    outside = sorted(
        relative
        for relative in recorded
        if not any(relative.startswith(f"{tree}/") for tree in SOURCE_TREES)
    )
    if outside:
        raise BundleError(
            f"ESP-Mosaico BSP inventory names files outside the reviewed trees: "
            f"{outside}"
        )
    expected_files = set(recorded) | {SOURCE_MANIFEST, LICENSE_FILE}
    actual_files: set[str] = set()
    for path in output.rglob("*"):
        mode = path.lstat().st_mode
        if stat.S_ISLNK(mode) or not (stat.S_ISREG(mode) or stat.S_ISDIR(mode)):
            raise BundleError(f"unsupported bundled filesystem entry: {path}")
        if stat.S_ISREG(mode):
            # Desktop file managers write these by merely browsing a folder.
            # They can never be reviewed source, and failing the inventory on
            # one makes the release gate hostage to whether somebody opened a
            # Finder window. Excluded by exact basename only: no wildcard, so
            # this cannot mask a real file.
            if path.name in OS_METADATA_FILES:
                continue
            actual_files.add(path.relative_to(output).as_posix())
    if actual_files != expected_files:
        missing = sorted(expected_files - actual_files)
        extra = sorted(actual_files - expected_files)
        raise BundleError(
            "ESP-Mosaico BSP bundle inventory mismatch: "
            f"missing={missing}, extra={extra}"
        )

    for relative, metadata in recorded.items():
        if not isinstance(metadata, dict):
            raise BundleError(f"invalid inventory metadata for {relative}")
        path = output / relative
        expected_mode = metadata.get("mode")
        actual_mode = "100755" if path.stat().st_mode & stat.S_IXUSR else "100644"
        if expected_mode != actual_mode:
            raise BundleError(
                f"ESP-Mosaico BSP bundle mode mismatch: {relative}: "
                f"{actual_mode} != {expected_mode}"
            )
        data = path.read_bytes()
        if metadata.get("size") != len(data) or metadata.get("sha256") != _sha256_bytes(data):
            raise BundleError(f"ESP-Mosaico BSP bundle content mismatch: {relative}")
    if _sha256(output / LICENSE_FILE) != LICENSE_SHA256:
        raise BundleError("ESP-Mosaico BSP bundled Apache-2.0 license has changed")
    if (output / LICENSE_FILE).read_bytes() != (output / LICENSE_SOURCE_PATH).read_bytes():
        raise BundleError(
            "ESP-Mosaico BSP root license does not match its reviewed source blob"
        )


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--source",
        type=Path,
        help=(
            "Git repository holding the reviewed esp-mosaico-bsp commit; "
            "required unless --verify is used"
        ),
    )
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--verify", action="store_true")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    try:
        if args.verify:
            if args.source is not None:
                raise BundleError("--source and --verify are mutually exclusive")
            verify_bundle(args.output)
            print(f"ESP-MOSAICO BSP BUNDLE VERIFIED: {args.output.resolve()}")
        else:
            if args.source is None:
                raise BundleError("--source is required when creating the bundle")
            sync_bundle(args.source, args.output)
            print(f"ESP-MOSAICO BSP BUNDLE UPDATED: {args.output.resolve()}")
    except BundleError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
