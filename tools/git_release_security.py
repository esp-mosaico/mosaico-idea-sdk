#!/usr/bin/env python3
"""Harden release Git reads against replacement objects and legacy grafts."""

from __future__ import annotations

import os
import stat
import subprocess
from pathlib import Path
from typing import Any, Mapping, Sequence


class GitReleaseSecurityError(ValueError):
    """Raised when Git object identity is overridden or cannot be inspected."""


def no_replace_environment(
    base: Mapping[str, str] | None = None,
) -> dict[str, str]:
    """Return a Git environment detached from caller-selected repositories."""

    environment = dict(os.environ if base is None else base)
    for name in tuple(environment):
        if name.startswith("GIT_"):
            environment.pop(name)
    environment["GIT_NO_REPLACE_OBJECTS"] = "1"
    environment["GIT_ATTR_NOSYSTEM"] = "1"
    return environment


def run_no_replace(command: Sequence[str], **kwargs: Any) -> subprocess.CompletedProcess:
    """Run a command while forcing child Git processes to ignore replacements."""

    environment = no_replace_environment(kwargs.pop("env", None))
    return subprocess.run(command, env=environment, **kwargs)


def _git_text(repository: Path, *arguments: str) -> str:
    try:
        result = run_no_replace(
            ["git", "-C", str(repository), *arguments],
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError as exc:
        raise GitReleaseSecurityError(f"cannot execute git: {exc}") from exc
    if result.returncode != 0:
        reason = result.stderr.strip() or result.stdout.strip() or "git failed"
        raise GitReleaseSecurityError(reason)
    return result.stdout.strip()


def _resolve_git_path(repository: Path, value: str) -> Path:
    path = Path(value)
    if not path.is_absolute():
        path = repository / path
    return path.resolve(strict=False)


def require_no_git_object_overrides(repository: Path) -> None:
    """Reject replacement refs and effective legacy graft files for a checkout."""

    repository = repository.resolve()
    replacement_refs = _git_text(
        repository,
        "for-each-ref",
        "--format=%(refname)",
        "refs/replace/",
    ).splitlines()
    if replacement_refs:
        raise GitReleaseSecurityError(
            "Git replacement refs are not allowed for release provenance: "
            + ", ".join(replacement_refs)
        )

    git_dir = _resolve_git_path(
        repository, _git_text(repository, "rev-parse", "--git-dir")
    )
    common_dir = _resolve_git_path(
        repository, _git_text(repository, "rev-parse", "--git-common-dir")
    )
    effective_grafts = _resolve_git_path(
        repository,
        _git_text(repository, "rev-parse", "--git-path", "info/grafts"),
    )
    graft_paths = {
        git_dir / "info/grafts",
        common_dir / "info/grafts",
        effective_grafts,
    }
    for graft_path in sorted(graft_paths, key=str):
        try:
            content = graft_path.read_bytes()
        except FileNotFoundError:
            continue
        except OSError as exc:
            raise GitReleaseSecurityError(
                f"cannot inspect legacy Git grafts file {graft_path}: {exc}"
            ) from exc
        if content.strip():
            raise GitReleaseSecurityError(
                "legacy Git grafts are not allowed for release provenance: "
                + str(graft_path)
            )


def _tree_files(
    repository: Path, commit: str
) -> tuple[dict[str, tuple[str, str]], tuple[str, ...]]:
    try:
        result = run_no_replace(
            ["git", "-C", str(repository), "ls-tree", "-r", "-z", commit],
            check=False,
            capture_output=True,
        )
    except OSError as exc:
        raise GitReleaseSecurityError(f"cannot execute git: {exc}") from exc
    if result.returncode != 0:
        reason = os.fsdecode(result.stderr).strip() or "git ls-tree failed"
        raise GitReleaseSecurityError(reason)

    files: dict[str, tuple[str, str]] = {}
    gitlinks: list[str] = []
    for raw_entry in result.stdout.split(b"\0"):
        if not raw_entry:
            continue
        metadata, separator, raw_path = raw_entry.partition(b"\t")
        fields = metadata.split()
        if not separator or len(fields) != 3:
            raise GitReleaseSecurityError("cannot parse Git tree inventory")
        mode = fields[0].decode("ascii")
        object_type = fields[1].decode("ascii")
        object_id = fields[2].decode("ascii")
        relative = os.fsdecode(raw_path)
        if mode == "160000":
            gitlinks.append(relative)
            continue
        if object_type != "blob" or mode not in {"100644", "100755", "120000"}:
            raise GitReleaseSecurityError(
                f"unsupported release tree mode {mode} for {relative}"
            )
        files[relative] = (object_id, mode)
    return files, tuple(gitlinks)


def verify_worktree_matches_commit(
    repository: Path,
    commit: str,
    *,
    root: Path | None = None,
    excluded_prefixes: Sequence[str] = (),
    allow_extra_files: bool = False,
) -> None:
    """Match ordinary file paths, raw blob IDs and executable bits to a tree."""

    repository = repository.resolve()
    checkout = repository if root is None else root.resolve()
    expected, gitlinks = _tree_files(repository, commit)
    normalized_prefixes = tuple(
        prefix.strip("/") for prefix in (*excluded_prefixes, *gitlinks)
    )

    def excluded(relative: str) -> bool:
        return relative == ".git" or relative.startswith(".git/") or any(
            relative == prefix or relative.startswith(prefix + "/")
            for prefix in normalized_prefixes
        )

    expected_paths = {path for path in expected if not excluded(path)}
    actual: dict[str, Path] = {}
    try:
        if allow_extra_files:
            for relative in expected_paths:
                path = checkout / relative
                if not os.path.lexists(path):
                    continue
                mode = path.lstat().st_mode
                if not (stat.S_ISREG(mode) or stat.S_ISLNK(mode)):
                    raise GitReleaseSecurityError(
                        f"unsupported committed path in release checkout: {relative}"
                    )
                actual[relative] = path
        else:
            for directory, child_dirs, child_files in os.walk(checkout):
                directory_path = Path(directory)
                retained_dirs = []
                for name in child_dirs:
                    path = directory_path / name
                    relative = path.relative_to(checkout).as_posix()
                    if excluded(relative):
                        continue
                    mode = path.lstat().st_mode
                    if stat.S_ISDIR(mode):
                        retained_dirs.append(name)
                    elif stat.S_ISLNK(mode):
                        actual[relative] = path
                    else:
                        raise GitReleaseSecurityError(
                            f"unsupported special path in release checkout: {relative}"
                        )
                child_dirs[:] = retained_dirs
                for name in child_files:
                    path = directory_path / name
                    relative = path.relative_to(checkout).as_posix()
                    if excluded(relative):
                        continue
                    mode = path.lstat().st_mode
                    if not (stat.S_ISREG(mode) or stat.S_ISLNK(mode)):
                        raise GitReleaseSecurityError(
                            f"unsupported special path in release checkout: {relative}"
                        )
                    actual[relative] = path
    except OSError as exc:
        raise GitReleaseSecurityError(
            f"cannot inventory release checkout {checkout}: {exc}"
        ) from exc

    actual_paths = set(actual)
    missing = sorted(expected_paths - actual_paths)
    extra = sorted(actual_paths - expected_paths)
    if missing or extra:
        details = []
        if missing:
            details.append("missing: " + ", ".join(missing[:20]))
        if extra:
            details.append("extra: " + ", ".join(extra[:20]))
        raise GitReleaseSecurityError(
            "release checkout file inventory differs from committed tree; "
            + "; ".join(details)
        )

    regular_paths = []
    for relative in sorted(expected_paths):
        expected_hash, expected_mode = expected[relative]
        actual_mode = actual[relative].lstat().st_mode
        if expected_mode == "120000":
            if not stat.S_ISLNK(actual_mode):
                raise GitReleaseSecurityError(
                    f"release checkout path is not the committed symlink: {relative}"
                )
            link_target = os.fsencode(os.readlink(actual[relative]))
            result = run_no_replace(
                [
                    "git",
                    "-C",
                    str(repository),
                    "hash-object",
                    "--no-filters",
                    "--stdin",
                ],
                input=link_target,
                check=False,
                capture_output=True,
            )
            actual_hash = os.fsdecode(result.stdout).strip()
            if result.returncode != 0 or actual_hash != expected_hash:
                raise GitReleaseSecurityError(
                    f"release checkout symlink differs from committed tree: {relative}"
                )
        else:
            if not stat.S_ISREG(actual_mode):
                raise GitReleaseSecurityError(
                    f"release checkout path is not the committed file: {relative}"
                )
            regular_paths.append(relative)

    ordered = regular_paths
    for offset in range(0, len(ordered), 128):
        paths = ordered[offset : offset + 128]
        command = [
            "git",
            "-C",
            str(repository),
            "hash-object",
            "--no-filters",
            "--",
            *(str(actual[path]) for path in paths),
        ]
        try:
            result = run_no_replace(
                command,
                check=False,
                capture_output=True,
                text=True,
            )
        except OSError as exc:
            raise GitReleaseSecurityError(f"cannot execute git: {exc}") from exc
        hashes = result.stdout.splitlines()
        if result.returncode != 0 or len(hashes) != len(paths):
            reason = result.stderr.strip() or "git hash-object failed"
            raise GitReleaseSecurityError(reason)
        for relative, actual_hash in zip(paths, hashes):
            expected_hash, expected_mode = expected[relative]
            if actual_hash != expected_hash:
                raise GitReleaseSecurityError(
                    f"release checkout blob differs from committed tree: {relative}"
                )
            actual_executable = bool(actual[relative].stat().st_mode & 0o111)
            if actual_executable != (expected_mode == "100755"):
                raise GitReleaseSecurityError(
                    f"release checkout executable mode differs from committed tree: {relative}"
                )
