#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compress an embedded GSPB bundle into a verified GSPZ zlib stream.

Format (little-endian):
  0..3   magic      b"GSPZ"
  4..7   raw_size   uint32 uncompressed GSPB byte length
  8..11  adler32    uint32 Adler-32 of uncompressed GSPB bytes
  12..   payload    RFC 1950 zlib stream (level 9, includes Adler-32 trailer)
"""

from __future__ import annotations

import argparse
import hashlib
import struct
import sys
import zlib
from pathlib import Path

GSPB_MAGIC = b"GSPB"
GSPZ_MAGIC = b"GSPZ"
MIN_RAW_BYTES = 32
MAX_RAW_BYTES = 8 * 1024 * 1024


def compress_bundle(raw: bytes, level: int = 9) -> bytes:
    if len(raw) < MIN_RAW_BYTES or raw[:4] != GSPB_MAGIC:
        raise ValueError(f"input is not a GSPB bundle ({len(raw)} bytes)")
    if len(raw) > MAX_RAW_BYTES:
        raise ValueError(
            f"GSPB bundle is {len(raw)} bytes, exceeding limit {MAX_RAW_BYTES}"
        )
    adler = zlib.adler32(raw) & 0xFFFFFFFF
    payload = zlib.compress(raw, level)
    restored = zlib.decompress(payload)
    if (
        len(restored) != len(raw)
        or (zlib.adler32(restored) & 0xFFFFFFFF) != adler
        or hashlib.sha256(restored).digest() != hashlib.sha256(raw).digest()
    ):
        raise RuntimeError("round-trip zlib verification failed")
    return struct.pack("<4sII", GSPZ_MAGIC, len(raw), adler) + payload


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="Input .gspb file")
    parser.add_argument("output", type=Path, help="Output .gspz file")
    parser.add_argument("--level", type=int, default=9, choices=range(1, 10))
    args = parser.parse_args(argv)

    raw = args.input.read_bytes()
    wrapped = compress_bundle(raw, level=args.level)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    tmp = args.output.with_suffix(args.output.suffix + ".tmp")
    tmp.write_bytes(wrapped)
    tmp.replace(args.output)
    saved = len(raw) - len(wrapped)
    pct = 100.0 * len(wrapped) / len(raw)
    print(
        f"GSPZ: {args.input.name} {len(raw)} -> {len(wrapped)} bytes "
        f"({pct:.1f}%, saved {saved} bytes)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
