#!/usr/bin/env python3
"""The XiaoZhi activation page's QR code as a precompiled image of the GSP system scene.

The page shows the XiaoZhi console URL (CONSOLE_URL) as a QR code. The URL
never changes, so the code is a static `image` of the scene
(components/mosaico_core/ui/fragments/activation.json), compiled with the rest
of the scene: GSP's data path for a fixed picture (docs/GSP-UI-ARCHITECTURE.md).

The pixels come from mosaico_qr, whose outputs the fast test qr_parity holds
to the pixels of the reference's QR code (LVGL's lv_qrcode, while the LVGL UI
was part of the framework), through the host tool sim/activation_qr.c: a
145 px code with its quiet zone inside a 5 px white border, 155 x 155, dark
0x0A0C10 on white. Colours are written as their exact RGB565 values,
bit-replicated to 8 bits (decision O4), so gspc's conversion gives the RGB565
values back.

    python3 tools/gsp_activation_qr.py --tool sim/build/mosaico_activation_qr --write
    python3 tools/gsp_activation_qr.py --tool sim/build/mosaico_activation_qr   # check

The check (the fast test gsp_activation_qr) fails when the committed image is
not what the tool makes for CONSOLE_URL. The PNG encoder is
the standard library's (deterministic), so the check compares bytes.
"""

from __future__ import annotations

import argparse
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ASSET = ROOT / "components" / "mosaico_core" / "ui" / "assets" / "activation_qr.png"
SIZE = 155
# Where a XiaoZhi device is bound to an agent.
CONSOLE_URL = "https://xiaozhi.me/console/agents"


def bit_replicated(pixel: int) -> tuple[int, int, int]:
    r5, g6, b5 = pixel >> 11, (pixel >> 5) & 63, pixel & 31
    return (r5 << 3) | (r5 >> 2), (g6 << 2) | (g6 >> 4), (b5 << 3) | (b5 >> 2)


def png(width: int, height: int, rows: list[bytes]) -> bytes:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return (struct.pack(">I", len(data)) + kind + data
                + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))
    raw = b"".join(b"\x00" + row for row in rows)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def render(tool: Path, url: str) -> bytes:
    with tempfile.TemporaryDirectory() as directory:
        out = Path(directory) / "qr.rgb565"
        result = subprocess.run([str(tool), url, str(out)], capture_output=True, text=True)
        if result.returncode:
            raise SystemExit(f"gsp_activation_qr: {tool.name} failed: {result.stderr.strip()}")
        data = out.read_bytes()
    if len(data) != SIZE * SIZE * 2:
        raise SystemExit(f"gsp_activation_qr: {tool.name} wrote {len(data)} bytes")
    pixels = struct.unpack(f"<{SIZE * SIZE}H", data)
    rows = [bytes(channel for pixel in pixels[y * SIZE:(y + 1) * SIZE] for channel in bit_replicated(pixel))
            for y in range(SIZE)]
    return png(SIZE, SIZE, rows)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--tool", type=Path, required=True, help="sim/build/mosaico_activation_qr")
    parser.add_argument("--write", action="store_true", help=f"write {ASSET.relative_to(ROOT)}")
    args = parser.parse_args(argv)
    image = render(args.tool, CONSOLE_URL)
    if args.write:
        ASSET.parent.mkdir(parents=True, exist_ok=True)
        ASSET.write_bytes(image)
        print(f"written: {ASSET.relative_to(ROOT)} ({len(image)} bytes)")
        return 0
    if not ASSET.is_file() or ASSET.read_bytes() != image:
        print(f"gsp_activation_qr: {ASSET.relative_to(ROOT)} is not the QR code of {CONSOLE_URL!r}; "
              "run with --write", file=sys.stderr)
        return 1
    print(f"activation QR: {ASSET.relative_to(ROOT)} is the code of {CONSOLE_URL}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
