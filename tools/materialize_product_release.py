#!/usr/bin/env python3
"""Create an isolated product release checkout from exact committed Git objects."""

from __future__ import annotations

import argparse
import configparser
import shutil
import sys
from dataclasses import dataclass
from pathlib import Path, PurePosixPath

from git_release_security import (
    GitReleaseSecurityError,
    require_no_git_object_overrides,
    run_no_replace,
    verify_worktree_matches_commit,
)

from materialize_release_source import EXPANDED_GITLINKS
from verify_product_baseline import (
    SUBMODULE_PATH,
    BaselineVerificationError,
    verify_product_baseline,
)


class ProductReleaseSourceError(ValueError):
    """Raised when an isolated product release checkout cannot be created."""


@dataclass(frozen=True)
class ProductReleaseSource:
    """Immutable identity of one materialized product release checkout."""

    product_commit: str
    baseline_commit: str
    source_root: Path


def _run(command: list[str], cwd: Path | None = None) -> str:
    try:
        result = run_no_replace(
            command,
            cwd=cwd,
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError as exc:
        raise ProductReleaseSourceError(
            f"cannot execute {command[0]}: {exc}"
        ) from exc
    if result.returncode != 0:
        reason = result.stderr.strip() or result.stdout.strip() or "command failed"
        raise ProductReleaseSourceError(reason)
    return result.stdout.strip()


def _git(repository: Path, *arguments: str) -> str:
    return _run(["git", "-C", str(repository), *arguments])


def _submodule_name(
    product_root: Path, commit: str, path: str = SUBMODULE_PATH
) -> str:
    gitmodules = _git(product_root, "show", f"{commit}:.gitmodules")
    parser = configparser.ConfigParser(interpolation=None, strict=True)
    try:
        parser.read_string(gitmodules)
    except configparser.Error as exc:
        raise ProductReleaseSourceError(
            f"committed .gitmodules is invalid: {exc}"
        ) from exc

    names: list[str] = []
    for section in parser.sections():
        if not section.startswith('submodule "') or not section.endswith('"'):
            continue
        if parser.get(section, "path", fallback="").strip() != path:
            continue
        name = section[len('submodule "') : -1]
        if not name or any(character in name for character in "\0\r\n"):
            raise ProductReleaseSourceError("committed baseline submodule name is invalid")
        names.append(name)
    if len(names) != 1:
        raise ProductReleaseSourceError(
            f"committed .gitmodules must declare {path} exactly once"
        )
    return names[0]


def _validate_release_tree(
    repository: Path,
    commit: str,
    *,
    label: str,
    allowed_gitlink: str | None = None,
    optional_gitlinks: tuple[str, ...] = (),
    reject_generated_sdkconfig: bool = False,
) -> tuple[tuple[str, str], ...]:
    """Validate a tree; return (path, commit) of the optional gitlinks in it."""

    listing = _git(repository, "ls-tree", "-r", "-z", commit)
    allowed_gitlink_found = False
    present_optional: list[tuple[str, str]] = []
    for entry in listing.split("\0"):
        if not entry:
            continue
        metadata, separator, relative = entry.partition("\t")
        if not separator:
            raise ProductReleaseSourceError(
                f"cannot parse {label} Git tree inventory"
            )
        mode = metadata.split(" ", 1)[0]
        if mode == "160000":
            if relative in optional_gitlinks:
                fields = metadata.split(" ")
                if len(fields) != 3:
                    raise ProductReleaseSourceError(
                        f"cannot parse {label} gitlink {relative}"
                    )
                present_optional.append((relative, fields[2]))
                continue
            if allowed_gitlink is None or relative != allowed_gitlink:
                raise ProductReleaseSourceError(
                    f"{label} release tree contains an unsupported gitlink: "
                    + relative
                )
            allowed_gitlink_found = True
        if mode == "120000":
            raise ProductReleaseSourceError(
                f"{label} release tree contains an unsupported symbolic link: {relative}"
            )
        if "managed_components" in PurePosixPath(relative).parts:
            raise ProductReleaseSourceError(
                f"{label} release tree must not track Component Manager output: "
                + relative
            )
        if reject_generated_sdkconfig and relative in {"sdkconfig", "sdkconfig.old"}:
            raise ProductReleaseSourceError(
                f"{label} release tree must use sdkconfig.defaults, not track "
                + relative
            )
    if allowed_gitlink is not None and not allowed_gitlink_found:
        raise ProductReleaseSourceError(
            f"{label} release tree has no required gitlink at {allowed_gitlink}"
        )
    return tuple(present_optional)


def _validate_destination(destination: Path) -> None:
    if destination.exists():
        if not destination.is_dir():
            raise ProductReleaseSourceError(
                f"destination is not a directory: {destination}"
            )
        if any(destination.iterdir()):
            raise ProductReleaseSourceError(
                f"destination is not empty: {destination}"
            )


def materialize_product_release(
    product_root: Path,
    destination: Path,
) -> ProductReleaseSource:
    """Clone committed product and baseline objects without copying worktrees."""

    product_root = product_root.resolve()
    destination = destination.resolve()
    _validate_destination(destination)
    try:
        verified = verify_product_baseline(product_root)
    except BaselineVerificationError as exc:
        raise ProductReleaseSourceError(str(exc)) from exc
    if verified.gitlink is None:
        raise ProductReleaseSourceError("a product release requires a committed baseline gitlink")

    try:
        require_no_git_object_overrides(product_root)
        require_no_git_object_overrides(verified.baseline_root)
    except GitReleaseSecurityError as exc:
        raise ProductReleaseSourceError(
            f"product release source rejects Git object identity overrides: {exc}"
        ) from exc

    product_commit = _git(product_root, "rev-parse", "--verify", "HEAD^{commit}")
    _validate_release_tree(
        product_root,
        product_commit,
        label="product",
        allowed_gitlink=SUBMODULE_PATH,
        reject_generated_sdkconfig=True,
    )
    nested_gitlinks = _validate_release_tree(
        verified.baseline_root,
        verified.gitlink,
        label="baseline",
        optional_gitlinks=EXPANDED_GITLINKS,
    )
    submodule_name = _submodule_name(product_root, product_commit)

    try:
        _run(
            [
                "git",
                "clone",
                "--quiet",
                "--no-local",
                "--no-checkout",
                "--no-recurse-submodules",
                "--",
                str(product_root),
                str(destination),
            ]
        )
        _git(destination, "checkout", "--quiet", "--detach", product_commit)
        _git(
            destination,
            "config",
            f"submodule.{submodule_name}.url",
            str(verified.baseline_root),
        )
        _run(
            [
                "git",
                "-c",
                "protocol.file.allow=always",
                "-C",
                str(destination),
                "submodule",
                "update",
                "--quiet",
                "--init",
                "--",
                SUBMODULE_PATH,
            ]
        )
        # Nested framework submodules come from the local initialized
        # checkout, never from their public URL: a release must not depend on
        # network state or on a remote that could have moved.
        isolated_baseline = destination / SUBMODULE_PATH
        for nested, _ in nested_gitlinks:
            nested_source = verified.baseline_root / nested
            if not (nested_source / ".git").exists():
                raise ProductReleaseSourceError(
                    f"framework submodule {nested} is not initialized; run "
                    "`git submodule update --init --recursive` in the product"
                )
            require_no_git_object_overrides(nested_source)
            nested_name = _submodule_name(
                isolated_baseline, verified.gitlink, nested
            )
            _git(isolated_baseline, "config", f"submodule.{nested_name}.url",
                 str(nested_source))
            _run(
                [
                    "git",
                    "-c",
                    "protocol.file.allow=always",
                    "-C",
                    str(isolated_baseline),
                    "submodule",
                    "update",
                    "--quiet",
                    "--init",
                    "--",
                    nested,
                ]
            )
        isolated = verify_product_baseline(destination)
        verify_worktree_matches_commit(
            destination,
            product_commit,
            root=destination,
        )
        verify_worktree_matches_commit(
            isolated_baseline,
            verified.gitlink,
            root=isolated_baseline,
        )
        # The worktree check above skips gitlink paths; check each nested
        # checkout against the commit the baseline tree records.
        for nested, nested_commit in nested_gitlinks:
            nested_checkout = isolated_baseline / nested
            if _git(nested_checkout, "rev-parse", "--verify",
                    "HEAD^{commit}") != nested_commit:
                raise ProductReleaseSourceError(
                    f"isolated {nested} differs from the baseline gitlink"
                )
            verify_worktree_matches_commit(
                nested_checkout, nested_commit, root=nested_checkout
            )
        if isolated.gitlink != verified.gitlink:
            raise ProductReleaseSourceError(
                "isolated baseline gitlink differs from the verified product pin"
            )
        if _git(destination, "rev-parse", "--verify", "HEAD^{commit}") != product_commit:
            raise ProductReleaseSourceError("isolated product HEAD changed during checkout")
        if any(
            path.name == "managed_components"
            for path in destination.rglob("managed_components")
        ):
            raise ProductReleaseSourceError(
                "isolated product unexpectedly contains managed_components"
            )
    except (
        ProductReleaseSourceError,
        BaselineVerificationError,
        GitReleaseSecurityError,
    ) as exc:
        shutil.rmtree(destination, ignore_errors=True)
        if isinstance(exc, ProductReleaseSourceError):
            raise
        raise ProductReleaseSourceError(str(exc)) from exc

    if _git(product_root, "rev-parse", "--verify", "HEAD^{commit}") != product_commit:
        shutil.rmtree(destination, ignore_errors=True)
        raise ProductReleaseSourceError("product HEAD changed while creating release source")
    try:
        final_verified = verify_product_baseline(product_root)
    except BaselineVerificationError as exc:
        shutil.rmtree(destination, ignore_errors=True)
        raise ProductReleaseSourceError(
            f"product baseline changed while creating release source: {exc}"
        ) from exc
    if final_verified.gitlink != verified.gitlink:
        shutil.rmtree(destination, ignore_errors=True)
        raise ProductReleaseSourceError(
            "product baseline gitlink changed while creating release source"
        )
    return ProductReleaseSource(product_commit, verified.gitlink, destination)


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("product_root", type=Path)
    parser.add_argument("destination", type=Path)
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    try:
        result = materialize_product_release(args.product_root, args.destination)
    except ProductReleaseSourceError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    print(f"PRODUCT RELEASE SOURCE: {result.product_commit}")
    print(f"BASELINE RELEASE SOURCE: {result.baseline_commit}")
    print(f"ISOLATED SOURCE ROOT: {result.source_root}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
