#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Deterministic build-time compressor for embedded HTTP portal & binary assets."""

from __future__ import annotations

import argparse
import gzip
import struct
import zlib
from pathlib import Path


def compress_bytes(raw: bytes, *, mode: str) -> bytes:
    if mode == "gzip":
        out = gzip.compress(raw, compresslevel=9, mtime=0)
        if gzip.decompress(out) != raw:
            raise ValueError("gzip round-trip mismatch")
        return out
    if mode == "zlib-hdr":
        comp = zlib.compress(raw, 9)
        if zlib.decompress(comp) != raw:
            raise ValueError("zlib round-trip mismatch")
        adler = zlib.adler32(raw) & 0xFFFFFFFF
        return struct.pack("<II", len(raw), adler) + comp
    raise ValueError(f"unsupported mode: {mode}")


def compress_file(src: Path, dst: Path, *, mode: str) -> bytes:
    out = compress_bytes(src.read_bytes(), mode=mode)
    dst.parent.mkdir(parents=True, exist_ok=True)
    if not dst.exists() or dst.read_bytes() != out:
        dst.write_bytes(out)
    return out


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument(
        "--gzip",
        action="store_true",
        help="emit deterministic gzip (mtime=0, suitable for Content-Encoding: gzip)",
    )
    group.add_argument(
        "--zlib-hdr",
        action="store_true",
        help="emit <II (raw_size, adler32) + zlib-9",
    )
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args(argv)
    compress_file(args.input, args.output, mode="gzip" if args.gzip else "zlib-hdr")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
