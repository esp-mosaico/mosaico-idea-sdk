#!/usr/bin/env python3
"""Generate the checked-in Flash PCM table for Mosaico Framework UI cues."""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import struct
import subprocess
import tempfile
import wave
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_MANIFEST = ROOT / "components/mosaico_core/assets/ui_cues/manifest.json"
DEFAULT_OUTPUT = ROOT / "components/mosaico_core/src/ui/mosaico_ui_cue_assets.inc"
EXPECTED_EVENTS = (
    "TAP",
    "KEY",
    "MODE_NEXT",
    "MODE_PREV",
    "STYLE",
    "PANEL_OPEN",
    "PANEL_CLOSE",
    "VOL",
    "CONFIRM",
    "ERROR",
    "VOICE_BEGIN",
    "VOICE_END",
    "WAKE",
    "BOOT",
)
DELIVERY_GAIN_PERCENT = 80


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def rounded_pcm(value: float) -> int:
    rounded = math.floor(value + 0.5) if value >= 0 else math.ceil(value - 0.5)
    return max(-32768, min(32767, rounded))


def apply_boundary_fades(
    samples: list[int], fade_in_samples: int, fade_out_samples: int
) -> list[int]:
    if len(samples) < fade_in_samples + fade_out_samples:
        raise ValueError("UI cue is too short for configured boundary fades")
    output = list(samples)
    for index in range(fade_in_samples):
        gain = 0.5 - 0.5 * math.cos(math.pi * index / (fade_in_samples - 1))
        output[index] = rounded_pcm(output[index] * gain)
    for index in range(fade_out_samples):
        gain = 0.5 - 0.5 * math.cos(math.pi * index / (fade_out_samples - 1))
        sample_index = len(output) - 1 - index
        output[sample_index] = rounded_pcm(output[sample_index] * gain)
    return output


def author_assets(manifest_path: Path, ffmpeg: str) -> None:
    """Author final 16 kHz WAVs for cues that carry a checked-in audition WAV.

    Only cues that declare an ``audition_wav`` (the UI SFX semantic set) are
    (re)built here: each is resampled with its matched gain, trimmed to the
    per-cue ``target_ms`` window and given a per-cue raised-cosine tail fade so
    the shorter earcon still decays naturally. The pre-authored Kenney
    interaction cues have no ``audition_wav`` and are left byte-for-byte intact.
    This mode requires FFmpeg; normal generate/check mode is standard-library
    only and consumes the checked-in final WAVs.
    """
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    boundary = manifest["boundary_fade"]
    fade_in_samples = boundary["fade_in_samples"]
    default_fade_out = boundary["fade_out_samples"]
    asset_root = manifest_path.parent
    resample = manifest["authoring"]["resample_filter"]
    sample_rate = manifest["sample_rate_hz"]

    with tempfile.TemporaryDirectory(prefix="mosaico-ui-cue-author-") as temp:
        temp_root = Path(temp)
        for entry in manifest["cues"]:
            audition = entry.get("audition_wav")
            if not audition:
                continue
            source_path = asset_root / audition
            source_bytes = source_path.read_bytes()
            if sha256(source_bytes) != entry["audition_wav_sha256"]:
                raise ValueError(f"audition WAV SHA-256 mismatch: {source_path}")

            resampled_path = temp_root / f'{entry["index"]}.wav'
            command = [
                ffmpeg,
                "-hide_banner",
                "-loglevel",
                "error",
                "-y",
                "-i",
                str(source_path),
                "-af",
                f'volume={entry["matched_gain"]},{resample}',
                "-ar",
                str(sample_rate),
                "-ac",
                "1",
                "-c:a",
                "pcm_s16le",
                str(resampled_path),
            ]
            subprocess.run(command, check=True)
            with wave.open(str(resampled_path), "rb") as source:
                sample_count = source.getnframes()
                pcm = source.readframes(sample_count)
            samples = list(struct.unpack(f"<{sample_count}h", pcm))

            target_count = round(entry["target_ms"] * sample_rate / 1000)
            if len(samples) > target_count:
                samples = samples[:target_count]
            elif len(samples) < target_count:
                samples.extend([0] * (target_count - len(samples)))
            fade_out_samples = entry.get("fade_out_samples", default_fade_out)
            samples = apply_boundary_fades(
                samples, fade_in_samples, fade_out_samples
            )
            pcm = struct.pack(f"<{len(samples)}h", *samples)
            destination_path = asset_root / entry["file"]
            destination_path.parent.mkdir(parents=True, exist_ok=True)
            with wave.open(str(destination_path), "wb") as destination:
                destination.setnchannels(1)
                destination.setsampwidth(2)
                destination.setframerate(sample_rate)
                destination.writeframes(pcm)
            entry["sample_count"] = len(samples)
            entry["pcm_sha256"] = sha256(pcm)
            entry["wav_sha256"] = sha256(destination_path.read_bytes())

    manifest_path.write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )


def load_cues(manifest_path: Path) -> list[tuple[str, list[int]]]:
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest.get("schema_version") != 1:
        raise ValueError("unsupported UI cue manifest schema")
    if manifest.get("sample_rate_hz") != 16000 or manifest.get("channels") != 1:
        raise ValueError("UI cue assets must be 16 kHz mono")

    boundary = manifest.get("boundary_fade", {})
    endpoint_max = boundary.get("endpoint_max_abs_pcm")
    probe_samples = boundary.get("probe_samples")
    probe_peak_max = boundary.get("probe_peak_max_abs_pcm")
    if (
        not isinstance(endpoint_max, int)
        or endpoint_max < 0
        or not isinstance(probe_samples, int)
        or probe_samples <= 0
        or not isinstance(probe_peak_max, int)
        or probe_peak_max < endpoint_max
    ):
        raise ValueError("invalid UI cue boundary-fade policy")

    asset_root = manifest_path.parent
    licenses = manifest.get("licenses")
    if not isinstance(licenses, list) or not licenses:
        raise ValueError("manifest must list at least one license")
    for license_entry in licenses:
        license_path = asset_root / license_entry.get("file", "")
        if not license_path.is_file():
            raise ValueError(f"missing license file: {license_path}")
        if sha256(license_path.read_bytes()) != license_entry.get("sha256"):
            raise ValueError(f"license SHA-256 mismatch: {license_path}")

    entries = manifest.get("cues")
    if not isinstance(entries, list) or len(entries) != len(EXPECTED_EVENTS):
        raise ValueError("manifest must define exactly fourteen UI cues")

    cues: list[tuple[str, list[int]]] = []
    for index, (entry, expected_event) in enumerate(zip(entries, EXPECTED_EVENTS)):
        if entry.get("index") != index or entry.get("event") != expected_event:
            raise ValueError(f"cue {index} must map to {expected_event}")
        wav_path = asset_root / entry["file"]
        wav_bytes = wav_path.read_bytes()
        if sha256(wav_bytes) != entry.get("wav_sha256"):
            raise ValueError(f"WAV SHA-256 mismatch: {wav_path}")
        with wave.open(str(wav_path), "rb") as source:
            if (
                source.getnchannels() != 1
                or source.getsampwidth() != 2
                or source.getframerate() != 16000
                or source.getcomptype() != "NONE"
            ):
                raise ValueError(f"not 16 kHz mono PCM16: {wav_path}")
            sample_count = source.getnframes()
            pcm = source.readframes(sample_count)
        if sample_count != entry.get("sample_count"):
            raise ValueError(f"sample count mismatch: {wav_path}")
        if len(pcm) != sample_count * 2 or sha256(pcm) != entry.get("pcm_sha256"):
            raise ValueError(f"PCM SHA-256 mismatch: {wav_path}")
        samples = list(struct.unpack(f"<{sample_count}h", pcm))
        if sample_count < probe_samples * 2:
            raise ValueError(f"UI cue is too short for boundary probes: {wav_path}")
        if abs(samples[0]) > endpoint_max or abs(samples[-1]) > endpoint_max:
            raise ValueError(f"non-silent UI cue endpoint: {wav_path}")
        edge_peak = max(
            max(abs(value) for value in samples[:probe_samples]),
            max(abs(value) for value in samples[-probe_samples:]),
        )
        if edge_peak > probe_peak_max:
            raise ValueError(
                f"UI cue boundary probe exceeds {probe_peak_max}: {wav_path}"
            )
        cues.append((expected_event, samples))
    return cues


def format_samples(samples: list[int]) -> str:
    rows = []
    for offset in range(0, len(samples), 12):
        row = ", ".join(str(value) for value in samples[offset : offset + 12])
        rows.append(f"    {row},")
    return "\n".join(rows)


def generated_text(manifest_path: Path) -> str:
    cues = load_cues(manifest_path)
    packed: list[int] = []
    descriptors: list[str] = []
    for event, samples in cues:
        offset = len(packed)
        packed.extend(rounded_pcm(sample * DELIVERY_GAIN_PERCENT / 100) for sample in samples)
        descriptors.append(
            f"    [MOSAICO_UI_CUE_{event}] = {{ {offset}u, {len(samples)}u }},"
        )
    return (
        "/* Generated by tools/generate_ui_cue_assets.py; do not edit.\n"
        " * Interaction cues: Kenney UI Audio, CC0-1.0.\n"
        " * Semantic cues: UI SFX (Soft), CC0-1.0.\n"
        " * See assets/ui_cues/manifest.json. */\n\n"
        "static const int16_t k_ui_cue_precompiled_pcm[] = {\n"
        + format_samples(packed)
        + "\n};\n\n"
        "static const ui_cue_asset_t\n"
        "k_ui_cue_precompiled_assets[MOSAICO_UI_CUE_COUNT] = {\n"
        + "\n".join(descriptors)
        + "\n};\n"
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument(
        "--author",
        action="store_true",
        help="offline-only: rebuild UI SFX final WAVs from checked-in audition"
        " WAVs (requires FFmpeg)",
    )
    parser.add_argument("--ffmpeg", default="ffmpeg")
    args = parser.parse_args()
    if args.check and args.author:
        parser.error("--check and --author are mutually exclusive")
    try:
        if args.author:
            author_assets(args.manifest, args.ffmpeg)
        expected = generated_text(args.manifest)
    except (
        FileNotFoundError,
        KeyError,
        ValueError,
        json.JSONDecodeError,
        subprocess.CalledProcessError,
        wave.Error,
    ) as error:
        print(f"UI cue asset error: {error}")
        return 1
    if args.check:
        if not args.output.exists() or args.output.read_text(encoding="utf-8") != expected:
            print(f"stale UI cue asset: {args.output}")
            return 1
        print(f"UI cue asset is current: {args.output}")
        return 0
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(expected, encoding="utf-8")
    print(f"generated {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
