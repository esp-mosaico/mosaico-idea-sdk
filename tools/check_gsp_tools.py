#!/usr/bin/env python3
"""Check the installed ESP-GSP host tools against tools/gsp_tools.lock.json.

The GSP port builds scenes with gspc and replays the parity corpus in the GSP
simulator; both must be the pinned releases. Espressif's esp-gsp-tools manager
installs them into its cache after checking each archive's Ed25519 signature;
this check hashes the cached binaries, so a replaced or different binary is
caught. A missing tool prints the manager command that installs it.

`--locate PRODUCT` prints the path of one pinned tool for the build
(cmake/mosaico_gsp_bundle.cmake) and the simulator runner, after the same hash
check. It asks the manager for its cached copy (`GspManager.cached`) when the
manager is installed in this Python, and otherwise reads the manager's cache
layout directly. It never downloads: a tool that is not installed fails with
the command that installs it.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_LOCK = ROOT / "tools" / "gsp_tools.lock.json"


def host_id() -> str:
    system = {"Darwin": "macos", "Linux": "linux", "Windows": "windows"}.get(
        platform.system(), platform.system().lower())
    machine = platform.machine().lower()
    machine = {"arm64": "aarch64", "amd64": "x86_64"}.get(machine, machine)
    return f"{system}-{machine}"


def default_cache() -> Path:
    return Path(os.environ.get("ESP_GSP_TOOLS_CACHE", Path.home() / ".espressif" / "esp-gsp-tools"))


def install_hint(product: str, version: str) -> str:
    return (f"run `python -m gsp.manager install {version} {product}` "
            "in the ESP-IDF Python environment")


def cached_binary(cache: Path, product: str, version: str, host: str) -> Path:
    """Where the esp-gsp-tools manager keeps a product's executable."""
    return cache / product / f"v{version}" / host / "bin" / (
        product + (".exe" if host.startswith("windows") else ""))


def check(lock: dict, cache: Path, host: str, products: list[str] | None = None) -> list[str]:
    """Problems with the installed tools; empty when every pinned binary matches."""
    problems = []
    for product, entry in sorted(lock["tools"].items()):
        if products is not None and product not in products:
            continue
        pinned = entry["hosts"].get(host)
        if pinned is None:
            problems.append(f"{product} {entry['version']}: no pin for host {host}")
            continue
        binary = cached_binary(cache, product, entry["version"], host)
        if not binary.is_file():
            problems.append(f"{product} {entry['version']}: not installed ({binary}); "
                            + install_hint(product, entry["version"]))
            continue
        problems += check_binary(lock, product, binary, host)
    return problems


def check_binary(lock: dict, product: str, binary: Path, host: str) -> list[str]:
    """Problems with one executable against the lock's pin for `product`."""
    entry = lock["tools"].get(product)
    if entry is None:
        return [f"{product}: not pinned in the lock"]
    pinned = entry["hosts"].get(host)
    if pinned is None:
        return [f"{product} {entry['version']}: no pin for host {host}"]
    digest = hashlib.sha256(Path(binary).resolve().read_bytes()).hexdigest()
    if digest != pinned["binary_sha256"]:
        return [f"{product} {entry['version']}: {binary} has sha256 {digest}, "
                f"pinned {pinned['binary_sha256']}"]
    return []


def manager_cached(product: str, version: str) -> Path | None:
    """The manager's own verified cached copy, or None when it has none.

    Raises ImportError when esp-gsp-tools is not installed in this Python.
    `GspManager.cached` never touches the network.
    """
    from gsp.manager import GspManager  # esp-gsp-tools, optional

    return GspManager(product=product).cached(version)


def locate(lock: dict, product: str, cache: Path | None = None, host: str | None = None,
           use_manager: bool = True) -> tuple[Path | None, list[str]]:
    """The pinned, hash-checked executable of `product`, or the problems finding it."""
    host = host or host_id()
    entry = lock["tools"].get(product)
    if entry is None:
        return None, [f"{product}: not pinned in {DEFAULT_LOCK.name}"]
    version = entry["version"]
    binary = None
    if use_manager and cache is None:
        try:
            binary = manager_cached(product, version)
        except ImportError:
            pass  # read the manager's cache layout below
        except Exception as exc:  # the manager refused its cached copy
            return None, [f"{product} {version}: the esp-gsp-tools cache is unusable: {exc}"]
        else:
            if binary is None:
                return None, [f"{product} {version}: not installed in the esp-gsp-tools cache; "
                              + install_hint(product, version)]
    if binary is None:
        binary = cached_binary(cache or default_cache(), product, version, host)
        if not binary.is_file():
            return None, [f"{product} {version}: not installed ({binary}); "
                          + install_hint(product, version)]
    problems = check_binary(lock, product, binary, host)
    return (None if problems else Path(binary)), problems


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lock", type=Path, default=DEFAULT_LOCK)
    parser.add_argument("--cache-dir", type=Path, default=None,
                        help="esp-gsp-tools cache (default: $ESP_GSP_TOOLS_CACHE or "
                             "~/.espressif/esp-gsp-tools)")
    parser.add_argument("--host", default=None, help="host id, e.g. macos-aarch64")
    parser.add_argument("--locate", metavar="PRODUCT",
                        help="print the path of one pinned, hash-checked tool (gspc or sim); "
                             "never downloads")
    args = parser.parse_args(argv)
    lock = json.loads(args.lock.read_text(encoding="utf-8"))
    if args.locate:
        binary, problems = locate(lock, args.locate, args.cache_dir, args.host)
        for problem in problems:
            print(f"GSP TOOLS: {problem}", file=sys.stderr)
        if binary is None:
            return 1
        print(binary)
        return 0
    problems = check(lock, args.cache_dir or default_cache(), args.host or host_id())
    for problem in problems:
        print(f"GSP TOOLS: {problem}", file=sys.stderr)
    if problems:
        return 1
    print("GSP TOOLS OK: " + ", ".join(f"{name} {entry['version']}"
                                       for name, entry in sorted(lock["tools"].items())))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
