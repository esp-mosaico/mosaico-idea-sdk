#!/usr/bin/env python3
"""Verify clean Git inputs for reproducible Mosaico IDEA SDK builds."""

from __future__ import annotations

import argparse
import os
import re
import sys
from pathlib import Path

from git_release_security import (
    GitReleaseSecurityError,
    require_no_git_object_overrides,
    run_no_replace,
    verify_worktree_matches_commit,
)


# The reviewed ESP-IDF master commit applications are built and verified with.
# Keep it exact rather than following master: board_supply.c follows this
# ESP-IDF's S31 supply and restart code. tools/setup_pinned_idf.py materialises
# it; cmake/mosaico_recovery_image.cmake holds the same commit for the build's
# check (a test keeps the two equal). The Recovery bundle's own ESP-IDF is
# recorded by a test, not matched.
ESP_IDF_MASTER_COMMIT = "188e3e55bb20505b5fa9dc49ee390bf42c58b4ee"
GIT_OBJECT_RE = re.compile(r"^[0-9a-f]{40,64}$")


class ReleaseEnvironmentError(ValueError):
    """Raised when a release build input is not exact and clean."""


def _git(root: Path, *arguments: str) -> str:
    try:
        result = run_no_replace(
            ["git", "-C", str(root), *arguments],
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError as exc:
        raise ReleaseEnvironmentError(f"cannot execute git: {exc}") from exc
    if result.returncode != 0:
        reason = result.stderr.strip() or result.stdout.strip() or "git failed"
        raise ReleaseEnvironmentError(reason)
    return result.stdout.strip()


def _require_root(root: Path, label: str) -> None:
    try:
        actual = Path(_git(root, "rev-parse", "--show-toplevel")).resolve()
    except ReleaseEnvironmentError as exc:
        raise ReleaseEnvironmentError(f"{label} is not a Git checkout: {root}: {exc}") from exc
    if actual != root:
        raise ReleaseEnvironmentError(
            f"{label} must name its Git repository root: expected {root}, got {actual}"
        )
    try:
        require_no_git_object_overrides(root)
    except GitReleaseSecurityError as exc:
        raise ReleaseEnvironmentError(
            f"{label} rejects Git object identity overrides: {exc}"
        ) from exc


def _require_default_index_flags(root: Path, label: str) -> None:
    entries = _git(root, "ls-files", "-v", "-z").split("\0")
    hidden = [entry for entry in entries if entry and not entry.startswith("H ")]
    if hidden:
        rendered = "\n".join(hidden[:20])
        if len(hidden) > 20:
            rendered += f"\n... and {len(hidden) - 20} more"
        raise ReleaseEnvironmentError(
            f"{label} has non-default Git index flags (for example "
            f"assume-unchanged or skip-worktree):\n{rendered}"
        )


def _require_clean_worktree(
    root: Path, label: str, *, allow_ignored_extras: bool = False
) -> None:
    _require_default_index_flags(root, label)
    status = _git(root, "status", "--porcelain=v1", "--untracked-files=all")
    if status:
        raise ReleaseEnvironmentError(
            f"{label} has tracked, untracked, or submodule changes:\n{status}"
        )
    submodules = _git(root, "submodule", "status", "--recursive")
    invalid = [line for line in submodules.splitlines() if line[:1] in {"-", "+", "U"}]
    if invalid:
        raise ReleaseEnvironmentError(
            f"{label} has uninitialized or mismatched submodules:\n"
            + "\n".join(invalid)
        )
    try:
        verify_worktree_matches_commit(
            root,
            "HEAD",
            root=root,
            allow_extra_files=allow_ignored_extras,
        )
    except GitReleaseSecurityError as exc:
        raise ReleaseEnvironmentError(
            f"{label} checkout differs from its committed tree: {exc}"
        ) from exc
    try:
        nested = run_no_replace(
            [
                "git",
                "-C",
                str(root),
                "submodule",
                "foreach",
                "--quiet",
                "--recursive",
                'status="$(git status --porcelain=v1 --untracked-files=all)"; '
                'flags="$(git ls-files -v | LC_ALL=C sed -n \'/^[^H] /p\')"; '
                'replace_refs="$(git for-each-ref --format="%(refname)" refs/replace/)"; '
                'grafts="$(git rev-parse --git-path info/grafts)"; '
                'test -z "$status" && test -z "$flags" && '
                'test -z "$replace_refs" && ! test -s "$grafts" || { '
                'printf "%s\\n" "$displaypath"; '
                'test -z "$status" || printf "worktree changes:\\n%s\\n" "$status"; '
                'test -z "$flags" || printf "non-default index flags:\\n%s\\n" "$flags"; '
                'test -z "$replace_refs" || printf "replacement refs:\\n%s\\n" "$replace_refs"; '
                'test ! -s "$grafts" || printf "legacy grafts: %s\\n" "$grafts"; '
                'exit 1; }',
            ],
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError as exc:
        raise ReleaseEnvironmentError(f"cannot inspect {label} submodules: {exc}") from exc
    if nested.returncode != 0:
        reason = nested.stdout.strip() or nested.stderr.strip() or "dirty submodule"
        raise ReleaseEnvironmentError(
            f"{label} contains worktree changes, non-default index flags, "
            "or Git object identity overrides "
            f"inside a submodule:\n{reason}"
        )
    nested_roots = run_no_replace(
        [
            "git",
            "-C",
            str(root),
            "submodule",
            "foreach",
            "--quiet",
            "--recursive",
            'printf "%s\\0" "$PWD"',
        ],
        check=False,
        capture_output=True,
    )
    if nested_roots.returncode != 0:
        raise ReleaseEnvironmentError(
            f"cannot inventory {label} submodules: "
            + os.fsdecode(nested_roots.stderr).strip()
        )
    for raw_root in nested_roots.stdout.split(b"\0"):
        if not raw_root:
            continue
        submodule_root = Path(os.fsdecode(raw_root)).resolve()
        try:
            require_no_git_object_overrides(submodule_root)
            # Mirror the top-level allowance into nested submodules (for example
            # ESP-IDF's mbedtls, whose scripts leave pyc caches): the per-
            # submodule git status check above already rejects tracked
            # modifications and non-ignored files, so ignored outputs must not
            # force a destructive clean of a submodule either.
            verify_worktree_matches_commit(
                submodule_root,
                "HEAD",
                root=submodule_root,
                allow_extra_files=allow_ignored_extras,
            )
        except GitReleaseSecurityError as exc:
            raise ReleaseEnvironmentError(
                f"{label} submodule checkout differs from its committed tree: {exc}"
            ) from exc


def verify_release_environment(
    repository: Path,
    idf_path: Path,
    expected_idf_commit: str = ESP_IDF_MASTER_COMMIT,
) -> None:
    """Require exact clean repository and ESP-IDF inputs."""

    repository = repository.resolve()
    idf_path = idf_path.resolve()
    if not GIT_OBJECT_RE.fullmatch(expected_idf_commit):
        raise ReleaseEnvironmentError(
            f"invalid expected ESP-IDF commit: {expected_idf_commit}"
        )
    _require_root(repository, "Mosaico IDEA SDK repository")
    # The baseline artifact is produced from a verified commit archive, so
    # ignored build/cache outputs cannot enter it. Still hash every committed
    # file, but do not force developers to delete local generated directories.
    _require_clean_worktree(
        repository, "Mosaico IDEA SDK repository", allow_ignored_extras=True
    )
    _require_root(idf_path, "ESP-IDF checkout")
    actual_idf_commit = _git(idf_path, "rev-parse", "--verify", "HEAD")
    if actual_idf_commit != expected_idf_commit:
        raise ReleaseEnvironmentError(
            f"ESP-IDF HEAD is {actual_idf_commit}; expected reviewed master commit "
            f"{expected_idf_commit}"
        )
    # ESP-IDF is only the toolchain; committed firmware is built from a verified
    # commit archive, so IDF's ignored build/cache outputs (pyc caches, example
    # build trees) cannot enter a release artifact. Apply the same allowance as
    # the repository check above rather than a stricter one: the git status and
    # index-flag checks inside _require_clean_worktree still reject every tracked
    # modification and non-ignored new file, which is the real tamper surface, so
    # normal IDF use does not force a destructive `git clean` of the toolchain.
    _require_clean_worktree(
        idf_path, "ESP-IDF checkout", allow_ignored_extras=True
    )


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("repository", type=Path)
    parser.add_argument("idf_path", type=Path)
    parser.add_argument(
        "--expected-idf-commit",
        default=ESP_IDF_MASTER_COMMIT,
        help="Exact reviewed ESP-IDF commit",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    try:
        verify_release_environment(
            args.repository,
            args.idf_path,
            args.expected_idf_commit,
        )
    except ReleaseEnvironmentError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    print(
        "RELEASE ENVIRONMENT VERIFIED: "
        f"ESP-IDF {args.expected_idf_commit} and clean source inputs"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
