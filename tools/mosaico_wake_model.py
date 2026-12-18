"""Seal a packed ESP-SR model image and verify its application binding."""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import struct


SEAL_MAGIC = b"MOSAICO_WAKE_MODEL_SHA256\x01"
SEAL_FIELDS = struct.Struct("<I32s")


def model_seal(image: bytes, *, source_dir: Path | None = None) -> bytes:
    """Accept the ESP-SR packer's contiguous metadata and payload layout."""
    cursor = 0

    def read(fmt: str) -> tuple:
        nonlocal cursor
        record = struct.Struct(fmt)
        if cursor + record.size > len(image):
            raise ValueError("truncated ESP-SR model metadata")
        values = record.unpack_from(image, cursor)
        cursor += record.size
        return values

    (models,) = read("<I")
    if not 1 <= models <= 32:
        raise ValueError("invalid ESP-SR model count")
    payloads = []
    has_wakenet = False
    for _ in range(models):
        model_name, files = read("<32sI")
        if not model_name[0] or model_name[0] == 0xff or not 1 <= files <= 64:
            raise ValueError("invalid ESP-SR model record")
        model_name = model_name.split(b"\0", 1)[0]
        has_wakenet |= model_name.startswith(b"wn")
        for _ in range(files):
            name, offset, size = read("<32sII")
            if not name[0] or b"\0" not in name or not size:
                raise ValueError("invalid ESP-SR model file record")
            payloads.append(((model_name, name.split(b"\0", 1)[0]), offset, size))

    # ESP-SR stages its selected files beside srmodels.bin before packing.
    # Compare against those files before sealing a pre-existing build image.
    sources = None
    if source_dir is not None:
        sources = {(model.name.encode(), path.name.encode()): path
                   for model in source_dir.iterdir() if model.is_dir()
                   for path in model.rglob("*") if path.is_file()}
    for key, offset, size in payloads:
        if offset != cursor or size > len(image) - cursor:
            raise ValueError("invalid or truncated ESP-SR model payload")
        if sources is not None:
            source = sources.pop(key, None)
            if source is None or source.read_bytes() != image[cursor:cursor + size]:
                raise ValueError(f"packed ESP-SR model payload differs from its source: {key!r}")
        cursor += size
    if cursor != len(image) or not has_wakenet or sources:
        raise ValueError("ESP-SR image must contain a complete WakeNet model")
    return SEAL_MAGIC + SEAL_FIELDS.pack(len(image), hashlib.sha256(image).digest())


def application_model_seal(application: bytes) -> bytes | None:
    """Read the model seal compiled into the application image."""
    offset = application.find(SEAL_MAGIC)
    if offset == -1:
        return None
    end = offset + len(SEAL_MAGIC) + SEAL_FIELDS.size
    if end > len(application) or application.find(SEAL_MAGIC, end) != -1:
        raise ValueError("invalid application WakeNet model seal")
    return application[offset:end]


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--capacity", type=lambda value: int(value, 0), required=True)
    args = parser.parse_args()
    size = args.image.stat().st_size
    if size > args.capacity:
        parser.error(f"WakeNet model ({size} bytes) exceeds the model partition ({args.capacity} bytes)")
    try:
        seal = model_seal(args.image.read_bytes(), source_dir=args.image.parent)
    except ValueError as error:
        parser.error(str(error))
    rows = ["    " + ", ".join(f"0x{byte:02x}" for byte in seal[i:i + 12]) + ","
            for i in range(0, len(seal), 12)]
    # Keep the full seal in the application binary for System Update packaging.
    args.output.write_text(
        "/* Generated from the exact packed WakeNet model. */\n"
        f"#define MOSAICO_WAKE_MODEL_SEAL_OFFSET {len(SEAL_MAGIC)}\n"
        "static const uint8_t mosaico_wake_model_seal[] __attribute__((used, retain)) = {\n"
        + "\n".join(rows) + "\n};\n",
        encoding="utf-8",
    )


if __name__ == "__main__":
    main()
