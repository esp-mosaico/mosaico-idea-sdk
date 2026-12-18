#!/usr/bin/env python3
"""Reject unnamespaced symbols defined by Mosaico core's own object files."""

from __future__ import annotations

import argparse
import re
import subprocess
from pathlib import Path


def inspect(output: str) -> tuple[list[str], int]:
    owner = None
    errors = []
    count = 0
    for line in output.splitlines():
        if line.endswith(":"):
            owner = line[:-1].split("(")[-1].rstrip(")")
            continue
        match = re.fullmatch(r"\s*(?:[0-9a-fA-F]+\s+)?([A-Za-z?])\s+(\S+)\s*", line)
        if not match or match[1].upper() == "U":
            continue
        # ESP-IDF compiles its GSP adapter sources into the core archive too.
        # Their upstream namespace is outside the framework-owned C sources.
        if owner and not Path(owner).name.startswith("mosaico_"):
            continue
        symbol = match[2]
        if symbol.startswith("_mosaico_"):
            symbol = symbol[1:]  # Mach-O's C name decoration.
        count += 1
        if not symbol.startswith("mosaico_"):
            errors.append(f"{owner or 'object'}: unexpected exported core symbol {symbol}")
    return errors, count


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("objects", nargs="+", type=Path)
    parser.add_argument("--nm", default="nm")
    args = parser.parse_args(argv)
    seen = 0
    errors = []
    for path in args.objects:
        result = subprocess.run([args.nm, "-gU", str(path)], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if result.returncode:
            print(result.stderr.rstrip())
            return result.returncode
        found, count = inspect(result.stdout)
        errors.extend(found)
        seen += count
    if not seen:
        errors.append("no framework-defined core symbols were inspected")
    if errors:
        print("\n".join(errors))
        return 1
    print(f"core symbol namespace: {seen} defined symbols passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
