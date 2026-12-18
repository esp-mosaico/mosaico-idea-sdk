#!/usr/bin/env python3
"""Materialize a release source tree from one exact Git commit."""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path, PurePosixPath

from git_release_security import (
    GitReleaseSecurityError,
    require_no_git_object_overrides,
    run_no_replace,
    verify_worktree_matches_commit,
)


class ReleaseSourceError(ValueError):
    """Raised when an exact isolated release source cannot be created."""


# Pinned submodules a release expands from their own committed objects. The
# esp-mosaico-utils checkout supplies ESP-Iris, the Recovery contract header and
# the reviewed Recovery bundle, so a release cannot be built without it.
EXPANDED_GITLINKS = ("third_party/esp-mosaico-utils",)


def _git(repository: Path, *arguments: str) -> subprocess.CompletedProcess:
    try:
        result = run_no_replace(
            ["git", "-C", str(repository), *arguments],
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError as exc:
        raise ReleaseSourceError(f"cannot execute git: {exc}") from exc
    if result.returncode != 0:
        raise ReleaseSourceError(
            result.stderr.strip() or result.stdout.strip() or "git failed"
        )
    return result


def _validate_destination(destination: Path) -> None:
    if destination.exists():
        if not destination.is_dir():
            raise ReleaseSourceError(f"destination is not a directory: {destination}")
        if any(destination.iterdir()):
            raise ReleaseSourceError(f"destination is not empty: {destination}")


def _validate_tree(repository: Path, commit: str) -> dict[str, str]:
    """Validate the tree and return {path: commit} for expandable gitlinks."""

    gitlinks: dict[str, str] = {}
    listing = _git(repository, "ls-tree", "-r", "-z", commit).stdout
    for entry in listing.split("\0"):
        if not entry:
            continue
        metadata, separator, relative = entry.partition("\t")
        if not separator:
            raise ReleaseSourceError("cannot parse Git tree inventory")
        fields = metadata.split(" ")
        mode = fields[0]
        if mode == "160000":
            if relative not in EXPANDED_GITLINKS:
                raise ReleaseSourceError(
                    f"release tree contains an unexpanded gitlink: {relative}"
                )
            gitlinks[relative] = fields[2]
            continue
        if "managed_components" in PurePosixPath(relative).parts:
            raise ReleaseSourceError(
                "release tree must not track Component Manager output: " + relative
            )
    return gitlinks


def _extract_commit(repository: Path, commit: str, destination: Path) -> None:
    """Extract one exact commit of *repository* into *destination*."""

    file_descriptor, archive_name = tempfile.mkstemp(
        prefix="mosaico-release-source.", suffix=".tar", dir=destination.parent
    )
    os.close(file_descriptor)
    archive_path = Path(archive_name)
    try:
        result = run_no_replace(
            [
                "git",
                "-C",
                str(repository),
                "archive",
                "--format=tar",
                f"--output={archive_path}",
                commit,
            ],
            check=False,
            capture_output=True,
            text=True,
        )
        if result.returncode != 0:
            raise ReleaseSourceError(
                result.stderr.strip() or result.stdout.strip() or "git archive failed"
            )
        with tarfile.open(archive_path, mode="r:") as archive:
            _validate_archive_members(archive)
            archive.extractall(destination)
    finally:
        archive_path.unlink(missing_ok=True)


def _expand_gitlink(
    repository: Path, relative: str, commit: str, destination: Path
) -> None:
    """Materialize a pinned submodule from the local checkout's objects."""

    submodule = repository / relative
    if not (submodule / ".git").exists():
        raise ReleaseSourceError(
            f"pinned submodule {relative} is not initialized; run "
            "`git submodule update --init --recursive`"
        )
    try:
        require_no_git_object_overrides(submodule)
    except GitReleaseSecurityError as exc:
        raise ReleaseSourceError(
            f"release source rejects Git object identity overrides in {relative}: {exc}"
        ) from exc
    _git(submodule, "cat-file", "-e", f"{commit}^{{commit}}")
    target = destination / relative
    target.mkdir(parents=True, exist_ok=True)
    _extract_commit(submodule, commit, target)
    try:
        verify_worktree_matches_commit(submodule, commit, root=target)
    except GitReleaseSecurityError as exc:
        raise ReleaseSourceError(
            f"materialized submodule {relative} differs from its pin: {exc}"
        ) from exc


def _validate_archive_members(archive: tarfile.TarFile) -> None:
    for member in archive.getmembers():
        path = PurePosixPath(member.name)
        if path.is_absolute() or ".." in path.parts:
            raise ReleaseSourceError(f"unsafe path in Git archive: {member.name}")
        if (
            member.issym()
            or member.islnk()
            or member.ischr()
            or member.isblk()
            or member.isfifo()
        ):
            raise ReleaseSourceError(f"unsupported special file in Git archive: {member.name}")


def materialize_release_source(
    repository: Path,
    destination: Path,
    revision: str = "HEAD",
) -> str:
    """Extract *revision* into an empty directory and return its commit ID.

    Ignored working-tree files are never read. Component Manager output is
    intentionally absent so every firmware build resolves a new project-local
    managed-components tree from the committed dependency lock.
    """

    repository = repository.resolve()
    destination = destination.resolve()
    top = Path(_git(repository, "rev-parse", "--show-toplevel").stdout.strip()).resolve()
    if top != repository:
        raise ReleaseSourceError(
            f"repository must name its Git root: expected {repository}, got {top}"
        )
    try:
        require_no_git_object_overrides(repository)
    except GitReleaseSecurityError as exc:
        raise ReleaseSourceError(
            f"release source rejects Git object identity overrides: {exc}"
        ) from exc
    commit = _git(repository, "rev-parse", "--verify", f"{revision}^{{commit}}").stdout.strip()
    _validate_destination(destination)
    gitlinks = _validate_tree(repository, commit)

    destination.mkdir(parents=True, exist_ok=True)
    try:
        _extract_commit(repository, commit, destination)
        try:
            verify_worktree_matches_commit(
                repository,
                commit,
                root=destination,
            )
        except GitReleaseSecurityError as exc:
            raise ReleaseSourceError(
                f"materialized release tree differs from commit: {exc}"
            ) from exc
        for relative, gitlink_commit in gitlinks.items():
            _expand_gitlink(repository, relative, gitlink_commit, destination)
    except ReleaseSourceError:
        shutil.rmtree(destination, ignore_errors=True)
        raise
    except (OSError, tarfile.TarError) as exc:
        shutil.rmtree(destination, ignore_errors=True)
        raise ReleaseSourceError(f"cannot extract release source: {exc}") from exc

    if any(path.name == "managed_components" for path in destination.rglob("managed_components")):
        shutil.rmtree(destination, ignore_errors=True)
        raise ReleaseSourceError("isolated release source unexpectedly contains managed_components")
    return commit


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("repository", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--revision", default="HEAD")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    try:
        commit = materialize_release_source(
            args.repository,
            args.destination,
            args.revision,
        )
    except ReleaseSourceError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    print(f"RELEASE SOURCE MATERIALIZED: {commit} -> {args.destination.resolve()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
