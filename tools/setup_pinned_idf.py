#!/usr/bin/env python3
"""Materialise an exact, clean ESP-IDF checkout from local objects or a CI download.

ESP-Mosaico applications are built with one reviewed ESP-IDF commit
(tools/verify_release_environment.py's ESP_IDF_MASTER_COMMIT; the build refuses
another). This tool clones that commit, and every submodule it records, from
the object stores of an existing local checkout (``git clone --shared``). No
network is needed, the source checkout is never modified, and the result is
verified clean and described in ``<target>-setup.json`` next to it.
``--download`` is an explicit network bootstrap for a clean CI runner; it
fetches the exact commit and every recursive submodule from official upstream.
"""

from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path


DEFAULT_SOURCE = Path.home() / ".espressif" / "esp-idf-master"
DEFAULT_CACHE = Path.home() / ".cache" / "mosaico"
UPSTREAM_URL = "https://github.com/espressif/esp-idf.git"


class PinnedIdfError(RuntimeError):
    """Raised when the pinned checkout cannot be created or verified."""


@dataclass(frozen=True)
class Repository:
    path: Path
    commit: str
    object_source: Path


def _git(repository: Path, *arguments: str, check: bool = True) -> str:
    result = subprocess.run(
        ["git", "-C", str(repository), *arguments],
        check=False,
        capture_output=True,
        text=True,
    )
    if check and result.returncode != 0:
        reason = result.stderr.strip() or result.stdout.strip() or "git failed"
        raise PinnedIdfError(f"git {' '.join(arguments)} in {repository}: {reason}")
    return result.stdout.strip()


def _has_commit(repository: Path, commit: str) -> bool:
    if not (repository / ".git").exists():
        return False
    result = subprocess.run(
        ["git", "-C", str(repository), "cat-file", "-e", f"{commit}^{{commit}}"],
        check=False,
        capture_output=True,
    )
    return result.returncode == 0


def _gitlinks(repository: Path, commit: str) -> list[tuple[str, str]]:
    """Return (path, commit) for every submodule recorded at *commit*."""

    links = []
    listing = _git(repository, "ls-tree", "-r", "-z", commit)
    for entry in listing.split("\0"):
        if not entry:
            continue
        metadata, _, path = entry.partition("\t")
        mode, kind, object_id = metadata.split(" ")
        if mode == "160000" and kind == "commit":
            links.append((path, object_id))
    return links


def _submodule_names(repository: Path, commit: str) -> dict[str, str]:
    """Map submodule path to name from the .gitmodules recorded at *commit*."""

    blob = subprocess.run(
        ["git", "-C", str(repository), "show", f"{commit}:.gitmodules"],
        check=False,
        capture_output=True,
        text=True,
    )
    if blob.returncode != 0:
        return {}
    parsed = subprocess.run(
        ["git", "config", "--file", "-", "--get-regexp", r"^submodule\..*\.path$"],
        input=blob.stdout,
        check=False,
        capture_output=True,
        text=True,
    )
    names = {}
    for line in parsed.stdout.splitlines():
        key, _, path = line.partition(" ")
        names[path] = key[len("submodule."):-len(".path")]
    return names


def _clone_at(object_source: Path, destination: Path, commit: str) -> None:
    subprocess.run(
        ["git", "clone", "--quiet", "--shared", "--no-checkout", "--",
         str(object_source), str(destination)],
        check=True,
        capture_output=True,
    )
    _git(destination, "checkout", "--quiet", "--detach", commit)


def _populate(
    repository: Path,
    source: Path,
    commit: str,
    target_root: Path,
    recorded: list[Repository],
) -> None:
    names = _submodule_names(repository, commit)
    for path, link_commit in _gitlinks(repository, commit):
        object_source = source / path
        if not _has_commit(object_source, link_commit):
            raise PinnedIdfError(
                f"submodule {path} commit {link_commit} is not in the local "
                f"object store {object_source}; fetch it there first "
                "(this tool never uses the network)"
            )
        destination = repository / path
        if destination.exists() and any(destination.iterdir()):
            raise PinnedIdfError(f"submodule path is not empty: {destination}")
        destination.mkdir(parents=True, exist_ok=True)
        _clone_at(object_source, destination, link_commit)
        name = names.get(path, path)
        _git(repository, "config", f"submodule.{name}.url", str(object_source))
        _git(repository, "config", f"submodule.{name}.active", "true")
        recorded.append(Repository(
            destination.relative_to(target_root), link_commit, object_source
        ))
        _populate(destination, object_source, link_commit, target_root, recorded)


def verify_clean(target: Path, commit: str) -> None:
    """Require *target* to be exactly *commit* with every submodule in place."""

    head = _git(target, "rev-parse", "--verify", "HEAD")
    if head != commit:
        raise PinnedIdfError(f"{target} HEAD is {head}, expected {commit}")
    status = _git(target, "status", "--porcelain=v1", "--untracked-files=all")
    if status:
        raise PinnedIdfError(f"{target} is not clean:\n{status}")
    submodules = _git(target, "submodule", "status", "--recursive")
    invalid = [line for line in submodules.splitlines() if line[:1] in "-+U"]
    if invalid:
        raise PinnedIdfError(
            f"{target} has missing or mismatched submodules:\n" + "\n".join(invalid)
        )


def materialise(source: Path, commit: str, target: Path | None = None) -> Path:
    """Create (or verify) the pinned checkout and return its path."""

    source = source.expanduser().resolve()
    if not (source / ".git").exists():
        raise PinnedIdfError(f"source is not a Git checkout: {source}")
    full = _git(source, "rev-parse", "--verify", f"{commit}^{{commit}}")
    target = (target or DEFAULT_CACHE / f"esp-idf-{full[:12]}").expanduser()
    target = target.resolve() if target.exists() else target.absolute()
    manifest_path = target.with_name(target.name + "-setup.json")

    if target.exists():
        verify_clean(target, full)
        print(f"PINNED ESP-IDF ALREADY PRESENT: {target} @ {full}")
        return target

    staging = target.with_name(target.name + ".partial")
    if staging.exists():
        shutil.rmtree(staging)
    staging.parent.mkdir(parents=True, exist_ok=True)
    recorded: list[Repository] = []
    try:
        _clone_at(source, staging, full)
        _populate(staging, source, full, staging, recorded)
        verify_clean(staging, full)
    except (PinnedIdfError, subprocess.CalledProcessError) as error:
        shutil.rmtree(staging, ignore_errors=True)
        if isinstance(error, subprocess.CalledProcessError):
            detail = (error.stderr or b"").decode(errors="replace").strip()
            raise PinnedIdfError(f"git clone failed: {detail}") from error
        raise
    staging.rename(target)

    manifest = {
        "source": str(source),
        "target": str(target),
        "commit": full,
        "describe": _git(target, "describe", "--tags", "--always"),
        "repositories": [
            {"path": ".", "commit": full, "object_source": str(source)},
            *[
                {"path": str(item.path), "commit": item.commit,
                 "object_source": str(item.object_source)}
                for item in recorded
            ],
        ],
        "clean": True,
        "created_unix": int(time.time()),
        "clone_strategy": (
            "Independent --shared local clones; object alternates borrow the "
            "source ESP-IDF and submodule Git object stores."
        ),
    }
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"PINNED ESP-IDF CREATED: {target} @ {full} "
          f"({len(recorded)} submodules); manifest {manifest_path}")
    return target


def download(commit: str, target: Path | None = None, *, url: str = UPSTREAM_URL) -> Path:
    """Fetch an exact IDF and its recorded submodules for a clean CI runner.

    Unlike local materialisation this checkout has its own object stores, so
    it can be retained as a runner cache without borrowing a source checkout.
    An existing target is only verified, never reset or repaired silently.
    """
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise PinnedIdfError("--download requires a full 40-character commit")
    target = (target or DEFAULT_CACHE / f"esp-idf-{commit[:12]}").expanduser().absolute()
    if target.exists():
        verify_clean(target, commit)
        print(f"PINNED ESP-IDF ALREADY PRESENT: {target} @ {commit}")
        return target
    staging = target.with_name(target.name + ".partial")
    if staging.exists():
        raise PinnedIdfError(f"incomplete download exists: {staging}; inspect it before retrying")
    staging.parent.mkdir(parents=True, exist_ok=True)
    try:
        subprocess.run(["git", "init", "--quiet", str(staging)], check=True,
                       capture_output=True)
        _git(staging, "remote", "add", "origin", url)
        _git(staging, "fetch", "--quiet", "--depth=1", "origin", commit)
        _git(staging, "checkout", "--quiet", "--detach", commit)
        _git(staging, "submodule", "update", "--init", "--recursive", "--depth=1", "--jobs", "8")
        verify_clean(staging, commit)
    except (PinnedIdfError, subprocess.CalledProcessError):
        shutil.rmtree(staging, ignore_errors=True)
        raise
    staging.rename(target)
    manifest = {
        "source": url, "target": str(target), "commit": commit,
        "clean": True, "created_unix": int(time.time()),
        "clone_strategy": "Exact network fetch with recorded recursive submodules; no alternates.",
    }
    target.with_name(target.name + "-setup.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"PINNED ESP-IDF DOWNLOADED: {target} @ {commit}")
    return target


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--commit", required=True,
                        help="ESP-IDF commit (the pinned Recovery's)")
    parser.add_argument("--source", type=Path, default=DEFAULT_SOURCE,
                        help=f"local ESP-IDF checkout to borrow objects from "
                             f"(default: {DEFAULT_SOURCE})")
    parser.add_argument("--download", action="store_true",
                        help="download the exact commit and recursive submodules from official "
                             "ESP-IDF GitHub; intended for clean CI runners")
    parser.add_argument("--target", type=Path,
                        help="checkout to create (default: "
                             "~/.cache/mosaico/esp-idf-<commit[:12]>)")
    args = parser.parse_args(argv)
    try:
        if args.download:
            download(args.commit, args.target)
        else:
            materialise(args.source, args.commit, args.target)
    except PinnedIdfError as error:
        print(f"setup_pinned_idf: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
