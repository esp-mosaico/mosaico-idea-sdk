#!/usr/bin/env python3
"""Pack Ogg Opus audio packets into Mosaico's small embedded prompt format."""

import argparse
import struct
import wave
from pathlib import Path


def read_ogg_packets(path: Path) -> list[bytes]:
    data = path.read_bytes()
    packets: list[bytes] = []
    packet = bytearray()
    offset = 0
    while offset < len(data):
        if offset + 27 > len(data) or data[offset : offset + 4] != b"OggS":
            raise ValueError(f"invalid Ogg page at byte {offset}")
        segment_count = data[offset + 26]
        table_end = offset + 27 + segment_count
        if table_end > len(data):
            raise ValueError("truncated Ogg segment table")
        lacing = data[offset + 27 : table_end]
        payload_end = table_end + sum(lacing)
        if payload_end > len(data):
            raise ValueError("truncated Ogg page payload")
        cursor = table_end
        for segment_size in lacing:
            packet.extend(data[cursor : cursor + segment_size])
            cursor += segment_size
            if segment_size < 255:
                packets.append(bytes(packet))
                packet.clear()
        offset = payload_end
    if packet:
        raise ValueError("unterminated Ogg packet")
    return packets


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("ogg_opus", type=Path)
    parser.add_argument("source_wav", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()

    packets = read_ogg_packets(args.ogg_opus)
    if len(packets) < 3 or not packets[0].startswith(b"OpusHead"):
        raise ValueError("missing OpusHead or audio packets")
    if not packets[1].startswith(b"OpusTags"):
        raise ValueError("missing OpusTags")
    opus_head = packets[0]
    channels = opus_head[9]
    pre_skip_48k = struct.unpack_from("<H", opus_head, 10)[0]
    audio_packets = packets[2:]

    with wave.open(str(args.source_wav), "rb") as wav:
        if wav.getframerate() != 16000 or wav.getnchannels() != 1 or wav.getsampwidth() != 2:
            raise ValueError("source WAV must be 16 kHz mono PCM16")
        total_samples = wav.getnframes()

    if channels != 1 or not audio_packets or len(audio_packets) > 0xFFFF:
        raise ValueError("expected mono Opus with at most 65535 packets")
    if any(not packet or len(packet) > 0xFFFF for packet in audio_packets):
        raise ValueError("invalid Opus packet length")

    # OpusHead expresses pre-skip in 48 kHz granule units. The device decoder
    # outputs 16 kHz PCM, so keep the equivalent number of output samples.
    pre_skip_samples = (pre_skip_48k * 16000 + 24000) // 48000
    header = struct.pack(
        "<4sHBBIHH",
        b"VOP1",
        16000,
        60,
        channels,
        total_samples,
        pre_skip_samples,
        len(audio_packets),
    )
    with args.output.open("wb") as output:
        output.write(header)
        for packet in audio_packets:
            output.write(struct.pack("<H", len(packet)))
            output.write(packet)


if __name__ == "__main__":
    main()
