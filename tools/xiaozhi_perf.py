#!/usr/bin/env python3
"""Summarize voiceperf console or ESP-Iris NDJSON logs without exporting user text."""
from argparse import ArgumentParser
from math import ceil
from pathlib import Path
import json
import re

FIRST_PCM = re.compile(r"\bwake_first_pcm_ms=(\d+) min_internal=(\d+) largest_internal=(\d+)")
HEAP = re.compile(r"\bMEM heap at (\d+)s: internal free=\d+ min=(\d+) largest=(\d+)")
SESSION = re.compile(r"\brealtime session ended .*? dropped=(\d+) guarded=(\d+) barges=(\d+)")
TOOL = re.compile(r"\bRegistered MCP tool ([A-Za-z0-9_.-]+)")
MIN_INTERNAL = 32 * 1024
MIN_BLOCK = 24 * 1024


def records(path):
    seen = set()
    with Path(path).open(encoding="utf-8", errors="replace") as source:
        for line in source:
            if not line.lstrip().startswith("{"):
                yield None, line
                continue
            try:
                row = json.loads(line)
            except json.JSONDecodeError:
                continue
            if not isinstance(row, dict) or not isinstance(row.get("text"), str):
                continue
            # Multiple exports may overlap. Identical latency values alone are
            # never grounds for dropping a sample.
            boot = row.get("boot_id")
            event = row.get("event_id")
            if event is not None:
                identity = (row.get("device_id"), boot, row.get("capture_id"), event)
                if identity in seen:
                    continue
                seen.add(identity)
            yield boot, row["text"]


def metrics(path: Path, *, allow_empty=False):
    samples, free, blocks = [], [], []
    boots, names = set(), set()
    replays, probes, rtts = [], [], []
    starts = drops = guarded = admitted = sessions = deadlines = 0
    successful_photos = photo_errors = cancellations = 0
    local_checks, synthetic_checks = [], []
    for boot, line in records(path):
        if boot:
            boots.add(boot)
        for match in FIRST_PCM.finditer(line):
            latency, minimum, largest = map(int, match.groups())
            samples.append(latency)
            free.append(minimum)
            blocks.append(largest)
        for match in HEAP.finditer(line):
            _, minimum, largest = map(int, match.groups())
            free.append(minimum)
            blocks.append(largest)
        for match in SESSION.finditer(line):
            d, g, a = map(int, match.groups())
            sessions += 1
            drops += d
            guarded += g
            admitted += a
        names.update(TOOL.findall(line))
        rtts.extend(map(float, re.findall(r"UDP RTT: (\d+\.\d+) ms", line)))
        for result, pairs, applied, elapsed in re.findall(
                r"Device replay (PASS|FAIL) pairs=(\d+) applied=(\d+) elapsed_ms=(\d+)", line):
            replays.append({"result": result, "pairs": int(pairs), "applied": int(applied),
                            "elapsed_ms": int(elapsed)})
        for elapsed, attempts, suppressed in re.findall(
                r"UDP probe close_ms=(\d+) attempts=(\d+) suppressed=(\d+)", line):
            probes.append({"close_ms": int(elapsed), "attempts": int(attempts),
                           "suppressed": int(suppressed)})
        starts += line.count("wake uplink started mode=")
        deadlines += line.count("MCP tool activity exceeded bounded deadline")
        cancellations += line.count("Photo cancelled before capture")
        for result, valid, size, elapsed in re.findall(
                r"Local camera test n=\d+ result=(\w+) jpeg_valid=([01]) bytes=(\d+) ms=(\d+)", line):
            local_checks.append({"ok": result == "ESP_OK" and valid == "1",
                                 "jpeg_bytes": int(size), "ms": int(elapsed)})
        for result, elapsed in re.findall(r"Synthetic vision result=(\w+) total_ms=(\d+)", line):
            synthetic_checks.append({"ok": result == "ESP_OK", "ms": int(elapsed)})
        for result in re.findall(r"Photo result=(\w+) total_ms=", line):
            if result == "ESP_OK":
                successful_photos += 1
            else:
                photo_errors += 1
    if not samples and not allow_empty:
        raise ValueError(f"No completed wake samples in {path}")
    samples.sort()
    return {
        "count": len(samples),
        "p50_ms": samples[ceil(.5 * len(samples)) - 1] if samples else None,
        "p95_ms": samples[ceil(.95 * len(samples)) - 1] if samples else None,
        "min_internal": min(free, default=None), "min_largest_internal": min(blocks, default=None),
        "boot_ids_observed": len(boots), "wake_uplinks": starts, "closed_realtime_sessions": sessions,
        "dropped_frames": drops, "guarded_frames": guarded, "admitted_speech": admitted,
        "tools_observed": len(names), "tool_timeouts": deadlines,
        "photo_successes": successful_photos, "photo_errors": photo_errors,
        "photo_cancellations": cancellations,
        "local_camera_checks": local_checks, "synthetic_vision_checks": synthetic_checks,
        "replay_tests": replays, "udp_loss_tests": probes,
        "udp_rtt_samples": len(rtts), "udp_rtt_max_ms": max(rtts, default=None),
    }


def compare(baseline, candidate):
    if any(not baseline[key] or candidate[key] is None for key in ("p50_ms", "p95_ms")):
        raise ValueError("Both logs need wake samples and nonzero baseline percentiles")
    reductions = {key: 100 * (baseline[key] - candidate[key]) / baseline[key]
                  for key in ("p50_ms", "p95_ms")}
    checks = {key: change >= 15 for key, change in reductions.items()}
    checks["minimum_internal"] = candidate["min_internal"] >= MIN_INTERNAL
    checks["largest_block"] = candidate["min_largest_internal"] >= MIN_BLOCK
    return {"reduction_percent": reductions, "checks": checks}


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path, nargs="?")
    parser.add_argument("--summary", action="store_true", help="Allow a single log without completed wakes")
    parser.add_argument("--check", action="store_true", help="Check the two latency and two internal RAM targets")
    args = parser.parse_args()
    if args.summary and args.candidate:
        parser.error("--summary accepts one log")
    if args.check and not args.candidate:
        parser.error("--check needs baseline and candidate logs")
    try:
        baseline = metrics(args.baseline, allow_empty=args.summary)
        report = {"baseline": baseline}
        if args.candidate:
            report["candidate"] = metrics(args.candidate)
            report.update(compare(baseline, report["candidate"]))
        print(json.dumps(report, indent=2))
        return int(args.check and not all(report["checks"].values()))
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    raise SystemExit(main())
