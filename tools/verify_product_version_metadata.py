#!/usr/bin/env python3
"""Verify one Mosaico product's manifest, CMake and changelog versions."""

from __future__ import annotations

import argparse
import copy
import json
import re
import sys
from datetime import date
from pathlib import Path

from git_release_security import (
    GitReleaseSecurityError,
    require_no_git_object_overrides,
    run_no_replace,
)


SEMVER_CORE = r"(?:0|[1-9][0-9]*)"
SEMVER_PATTERN = rf"{SEMVER_CORE}\.{SEMVER_CORE}\.{SEMVER_CORE}"


class ProductVersionMetadataError(ValueError):
    """Raised when product release metadata is missing or inconsistent."""


def _read(path: Path, label: str) -> str:
    try:
        return path.read_text(encoding="utf-8")
    except OSError as exc:
        raise ProductVersionMetadataError(
            f"cannot read product {label}: {path}: {exc}"
        ) from exc


def _match(content: str, pattern: str, label: str) -> str:
    match = re.search(pattern, content, re.MULTILINE)
    if match is None:
        raise ProductVersionMetadataError(f"cannot find product {label}")
    return match.group(1)


def _latest_release_version(changelog: str) -> str:
    latest: str | None = None
    for heading in re.finditer(
        r"^##[ \t]+(?P<title>[^\r\n]+?)[ \t]*$", changelog, re.MULTILINE
    ):
        title = heading.group("title").strip()
        if title == "Unreleased":
            continue
        release = re.fullmatch(
            rf"(?P<version>{SEMVER_PATTERN}) — "
            r"(?P<date>[0-9]{4}-[0-9]{2}-[0-9]{2})",
            title,
        )
        if release is None:
            raise ProductVersionMetadataError(
                "every product CHANGELOG release heading must use "
                f"'## <SemVer> — YYYY-MM-DD': found '## {title}'"
            )
        release_date = release.group("date")
        try:
            date.fromisoformat(release_date)
        except ValueError as exc:
            raise ProductVersionMetadataError(
                f"product CHANGELOG release date is invalid: {release_date}"
            ) from exc
        following = changelog[heading.end() :]
        next_heading = re.search(r"^##[ \t]+", following, re.MULTILINE)
        body = following[: next_heading.start()] if next_heading else following
        if not body.strip():
            raise ProductVersionMetadataError(
                "product CHANGELOG release section must contain an entry: "
                + release.group("version")
            )
        if latest is None:
            latest = release.group("version")
    if latest is None:
        raise ProductVersionMetadataError(
            "cannot find latest dated product CHANGELOG release"
        )
    return latest


def _git_output(repository: Path, *arguments: str) -> str:
    try:
        result = run_no_replace(
            ["git", "-C", str(repository), *arguments],
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError as exc:
        raise ProductVersionMetadataError(f"cannot execute git: {exc}") from exc
    if result.returncode != 0:
        reason = result.stderr.strip() or result.stdout.strip() or "git command failed"
        raise ProductVersionMetadataError(
            f"product release commit verification failed: {reason}"
        )
    return result.stdout.strip()


def _require_default_index_flags(repository: Path) -> None:
    entries = _git_output(repository, "ls-files", "-v", "-z").split("\0")
    hidden = [entry for entry in entries if entry and not entry.startswith("H ")]
    if hidden:
        rendered = "\n".join(hidden[:20])
        if len(hidden) > 20:
            rendered += f"\n... and {len(hidden) - 20} more"
        raise ProductVersionMetadataError(
            "product release gate rejects non-default Git index flags "
            "(for example assume-unchanged or skip-worktree):\n" + rendered
        )


def _git_blob(repository: Path, revision_path: str) -> str:
    try:
        result = run_no_replace(
            ["git", "-C", str(repository), "show", revision_path],
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError as exc:
        raise ProductVersionMetadataError(f"cannot execute git: {exc}") from exc
    if result.returncode != 0:
        reason = result.stderr.strip() or result.stdout.strip() or "git command failed"
        raise ProductVersionMetadataError(
            f"product release commit verification failed: {reason}"
        )
    return result.stdout


def _verify_release_commit(product_root: Path, current_version: str) -> None:
    try:
        repository = Path(
            _git_output(product_root, "rev-parse", "--show-toplevel")
        ).resolve()
        product_prefix = product_root.relative_to(repository)
    except ValueError as exc:
        raise ProductVersionMetadataError(
            f"product root is outside its Git repository: {product_root}"
        ) from exc

    try:
        require_no_git_object_overrides(repository)
    except GitReleaseSecurityError as exc:
        raise ProductVersionMetadataError(
            f"product release gate rejects Git object identity overrides: {exc}"
        ) from exc

    _require_default_index_flags(repository)
    dirty = _git_output(repository, "status", "--porcelain", "--untracked-files=all")
    if dirty:
        raise ProductVersionMetadataError(
            "product release gate requires a clean committed worktree; "
            "use --development while work is in progress"
        )
    if _git_output(repository, "rev-parse", "--is-shallow-repository") == "true":
        raise ProductVersionMetadataError(
            "product release gate rejects shallow repositories because HEAD^ "
            "history is required"
        )

    parent = run_no_replace(
        ["git", "-C", str(repository), "rev-parse", "--verify", "HEAD^"],
        check=False,
        capture_output=True,
        text=True,
    )
    if parent.returncode != 0:
        return

    prefix = "" if product_prefix == Path(".") else product_prefix.as_posix() + "/"
    changed_repository_paths = set(
        filter(
            None,
            _git_output(
                repository,
                "diff",
                "--name-only",
                "--diff-filter=ACMRTD",
                "HEAD^",
                "HEAD",
            ).splitlines(),
        )
    )
    changed_paths = {
        path[len(prefix) :]
        for path in changed_repository_paths
        if not prefix or path.startswith(prefix)
    }
    metadata_paths = {"product.json", "CMakeLists.txt", "CHANGELOG.md"}
    missing = sorted(metadata_paths - changed_paths)
    if missing:
        raise ProductVersionMetadataError(
            "product release commit changes delivery files but does not update all "
            "version metadata in the same commit; missing: " + ", ".join(missing)
        )

    manifest_git_path = prefix + "product.json"
    try:
        previous_manifest = json.loads(_git_blob(repository, f"HEAD^:{manifest_git_path}"))
        previous_version = previous_manifest["product"]["version"]
    except (json.JSONDecodeError, KeyError, TypeError) as exc:
        raise ProductVersionMetadataError(
            "cannot read the parent product version for the release commit"
        ) from exc
    if not isinstance(previous_version, str):
        raise ProductVersionMetadataError(
            "parent product version is not a string"
        )
    if re.fullmatch(SEMVER_PATTERN, previous_version) is None:
        raise ProductVersionMetadataError(
            f"parent product version is not SemVer: {previous_version!r}"
        )

    delivery_paths = changed_paths - {"CHANGELOG.md"}
    if "product.json" in delivery_paths:
        current_manifest = json.loads(
            (product_root / "product.json").read_text(encoding="utf-8")
        )
        normalized_current = copy.deepcopy(current_manifest)
        normalized_previous = copy.deepcopy(previous_manifest)
        normalized_current["product"]["version"] = "<VERSION>"
        normalized_previous["product"]["version"] = "<VERSION>"
        if normalized_current == normalized_previous:
            delivery_paths.remove("product.json")
    if "CMakeLists.txt" in delivery_paths:
        current_cmake = (product_root / "CMakeLists.txt").read_text(encoding="utf-8")
        previous_cmake = _git_blob(repository, f"HEAD^:{prefix}CMakeLists.txt")
        version_pattern = rf'(^set\(PROJECT_VER[ \t]+")({SEMVER_PATTERN})("\))'
        normalized_current = re.sub(
            version_pattern, r"\1<VERSION>\3", current_cmake, flags=re.MULTILINE
        )
        normalized_previous = re.sub(
            version_pattern, r"\1<VERSION>\3", previous_cmake, flags=re.MULTILINE
        )
        if normalized_current == normalized_previous:
            delivery_paths.remove("CMakeLists.txt")
    if not delivery_paths:
        raise ProductVersionMetadataError(
            "product release gate requires delivery changes and their version "
            "metadata in the same commit; squash a metadata-only release commit "
            "with the product changes"
        )

    current_core = tuple(int(value) for value in current_version.split("."))
    previous_core = tuple(int(value) for value in previous_version.split("."))
    if current_core <= previous_core:
        raise ProductVersionMetadataError(
            "product release commit changes delivery files without a SemVer "
            f"major/minor/patch increment: {previous_version} -> {current_version}"
        )


def verify_product_version_metadata(
    product_root: Path, *, development: bool = False, release_gate: bool = False
) -> str:
    """Return the synchronized product version or raise on a mismatch."""

    product_root = product_root.resolve()
    manifest_path = product_root / "product.json"
    try:
        manifest = json.loads(_read(manifest_path, "manifest"))
        manifest_version = manifest["product"]["version"]
    except (json.JSONDecodeError, KeyError, TypeError) as exc:
        raise ProductVersionMetadataError(
            f"product manifest version is invalid: {manifest_path}: {exc}"
        ) from exc
    if not isinstance(manifest_version, str) or re.fullmatch(
        SEMVER_PATTERN, manifest_version
    ) is None:
        raise ProductVersionMetadataError(
            "product manifest version must use stable X.Y.Z without leading "
            f"zeros, prerelease, or build metadata: {manifest_version!r}"
        )

    cmake = _read(product_root / "CMakeLists.txt", "CMakeLists.txt")
    changelog = _read(product_root / "CHANGELOG.md", "CHANGELOG")
    versions = {
        "product.json": manifest_version,
        "CMakeLists.txt": _match(
            cmake,
            rf'^set\(PROJECT_VER[ \t]+"({SEMVER_PATTERN})"\)',
            "PROJECT_VER",
        ),
        "CHANGELOG": _latest_release_version(changelog),
    }
    mismatches = [
        f"{source}={version!r}"
        for source, version in versions.items()
        if version != manifest_version
    ]
    if mismatches:
        raise ProductVersionMetadataError(
            f"product version metadata differs from product.json={manifest_version!r}: "
            + ", ".join(mismatches)
        )

    unreleased = re.search(
        r"^##[ \t]+Unreleased[ \t]*\n(?P<body>.*?)(?=^##[ \t]+)",
        changelog,
        re.MULTILINE | re.DOTALL,
    )
    if unreleased is None:
        raise ProductVersionMetadataError(
            "product CHANGELOG Unreleased section must be present"
        )
    if not development and unreleased.group("body").strip():
        raise ProductVersionMetadataError(
            "product CHANGELOG Unreleased section must be empty for a release; "
            "use --development only for an explicitly non-release build"
        )
    if development and release_gate:
        raise ProductVersionMetadataError(
            "--development and --release-gate cannot be used together"
        )
    if release_gate:
        _verify_release_commit(product_root, manifest_version)
    return manifest_version


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "product_root",
        nargs="?",
        type=Path,
        default=Path.cwd(),
        help="Product repository root (defaults to the current directory)",
    )
    parser.add_argument(
        "--development",
        action="store_true",
        help="Allow pending entries in Unreleased for an explicitly non-release build",
    )
    parser.add_argument(
        "--release-gate",
        action="store_true",
        help="Require the clean HEAD commit to version every delivery-file change",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    try:
        version = verify_product_version_metadata(
            args.product_root,
            development=args.development,
            release_gate=args.release_gate,
        )
    except ProductVersionMetadataError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    mode = "DEVELOPMENT" if args.development else "RELEASE"
    print(f"PRODUCT VERSION METADATA VERIFIED ({mode}): {version}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
