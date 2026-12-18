#!/usr/bin/env python3
"""Run the framework's real runtime on GSP in the pinned simulator (the PC backend).

sim/gsp's mosaico_gsp_runtime starts the runtime with the device's GSP entry point
(mosaico_gsp_runtime_start()) on the system scene, and a script drives it: pointer
samples through the simulator's API channel, which GSP routes first and the runtime sees
through its pointer observer, and key edges as the board posts them
(sim/gsp/runtime_driver.c lists the commands). The simulator runs headless and wall-clock
paced at 100 frames per second, the device's 10 ms active tick; the runtime's tick is a
GSP timer, as on the device.

The default script (sim/gsp/runtime_evidence.script) is the M4c evidence run: boot to
Home, a swipe between two placeholder mode pages, the control centre opened and closed
with a pull, the Settings page shown, its list scrolled to reach Factory reset, strokes
across it and from the top edge that must change nothing, Back to the main page, the
control centre closed from Settings with the lock key, a lock-key press and the Home
gesture. The
output directory gets the settled frames (PNG), contact sheets of every filmed motion,
events.log (what the runtime saw: pointer samples, key edges, the scene's calls, the
seam's navigation events, the board hooks it called and every change of its state) and
checks.txt, the run's own assertions on that log. Product runs also preserve the
exact manifest selected by the build. Exit status 77 means skipped: the
pinned GSP tools or the esp-gsp package are not installed.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import gsp_sim_run as simrun  # noqa: E402

DEFAULT_SCRIPT = ROOT / "sim" / "gsp" / "runtime_evidence.script"
W = H = 480


class RunError(RuntimeError):
    pass


def snapshot_product_manifest(manifest: Path, out: Path, built_sha256: str) -> Path:
    """Keep the build's manifest bytes under a stable, content-addressed name."""
    content = manifest.read_bytes()
    digest = hashlib.sha256(content).hexdigest()
    if digest != built_sha256:
        raise RunError("the product manifest no longer matches the simulator build")
    snapshot = out / f"product-{digest}.json"
    with tempfile.NamedTemporaryFile(dir=out) as pending:
        pending.write(content)
        pending.flush()
        try:
            os.link(pending.name, snapshot)
        except FileExistsError:
            if snapshot.read_bytes() != content:
                raise RunError(f"the existing product snapshot has changed: {snapshot}")
    return snapshot


def run(simulator: Path, built: dict, script: Path, out: Path, work: Path,
        test_product: bool = False, *, timeline: bool = False) -> None:
    """The simulator and the runtime driver; stops what it started."""
    ready = work / "ready.json"
    ready.unlink(missing_ok=True)
    sim = driver = None
    try:
        sim = simrun.start([str(simulator), "--bundle", built["bundle"], "--headless", "--frames", "0",
                            "--fps", "100", "--fail-on-error", "--api-listen", "unix://api.sock",
                            "--backend-listen", f"tcp://127.0.0.1:{simrun.free_port()}",
                            "--ready-file", str(ready)],
                           out / "simulator.log", cwd=work, stdin=subprocess.DEVNULL,
                           stdout=subprocess.DEVNULL)
        deadline = time.monotonic() + simrun.STARTUP_TIMEOUT
        while True:
            try:
                info = json.loads(ready.read_text(encoding="utf-8"))
                if info.get("pid") == sim.pid and (work / "api.sock").exists():
                    break
            except (OSError, ValueError):
                pass
            if sim.poll() is not None or time.monotonic() > deadline:
                raise RunError("the simulator did not start: "
                               + (out / "simulator.log").read_text(errors="replace")[-800:])
            time.sleep(0.05)
        driver = simrun.start([built["runtime"], *(["--test-product"] if test_product else []),
                               "--endpoint", info["backend"], "--api", "api.sock",
                               *(["--timeline"] if timeline else []),
                               str(script), str(out.resolve())],
                              out / "driver.log", cwd=work, stdout="log")
        try:
            code = driver.wait(timeout=600)
        except subprocess.TimeoutExpired:
            raise RunError("the runtime driver did not finish") from None
        log = (out / "driver.log").read_text(errors="replace")
        if code:
            raise RunError(f"the runtime driver failed ({code}):\n{log[-2000:]}")
        failed = [line for line in log.splitlines() if "mosaico_ui_gsp:" in line]
        if failed:
            raise RunError("the GSP seam reported failed calls:\n" + "\n".join(failed[:10]))
    finally:
        simrun.stop(driver)
        simrun.stop(sim)
        for name in ("api.sock", "ready.json"):
            (work / name).unlink(missing_ok=True)


def to_png(raw: Path, png: Path) -> None:
    import numpy as np
    from PIL import Image
    data = np.frombuffer(raw.read_bytes(), dtype="<u2").reshape(H, W)
    r = ((data >> 11) & 31).astype(np.uint32)
    g = ((data >> 5) & 63).astype(np.uint32)
    b = (data & 31).astype(np.uint32)
    rgb = np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], axis=-1)
    Image.fromarray(rgb.astype(np.uint8)).save(png)


def sheets(out: Path) -> list[Path]:
    """PNGs of every capture, and one contact sheet per filmed motion (name_NNN)."""
    from PIL import Image, ImageDraw
    frames = json.loads((out / "frames.json").read_text(encoding="utf-8"))
    for frame in frames:
        raw = out / f"{frame['name']}.rgb565"
        to_png(raw, out / f"{frame['name']}.png")
        raw.unlink()
    films: dict[str, list[dict]] = {}
    for frame in frames:
        match = re.fullmatch(r"(.+)_(\d{3})", frame["name"])
        if match:
            films.setdefault(match.group(1), []).append(frame)
    made = []
    for name, shots in films.items():
        columns, scale = 6, 0.4
        cell = int(W * scale)
        rows = (len(shots) + columns - 1) // columns
        sheet = Image.new("RGB", (columns * (cell + 4) + 4, rows * (cell + 18) + 24), (24, 24, 24))
        draw = ImageDraw.Draw(sheet)
        draw.text((4, 4), f"{name}: {len(shots)} frames, times from the first", fill=(230, 230, 230))
        t0 = shots[0]["t_ms"]
        for index, shot in enumerate(shots):
            image = Image.open(out / f"{shot['name']}.png").resize((cell, cell), Image.BILINEAR)
            x, y = 4 + (index % columns) * (cell + 4), 24 + (index // columns) * (cell + 18)
            sheet.paste(image, (x, y + 14))
            draw.text((x, y), f"+{shot['t_ms'] - t0} ms", fill=(230, 230, 230))
        path = out / f"sheet_{name}.png"
        sheet.save(path)
        made.append(path)
    return made


# What the default evidence run must show, in this order in its event log.
EVIDENCE_SEQUENCE = [
    ("the runtime started", r"runtime started on the system scene"),
    ("the boot flow reached Home", r"state: mode 0 style 0, panel closed, boot stage 0"),
    ("the swipe's samples reached the runtime", r"pointer 1[0-9]{2},240 down"),
    ("GSP settled the swipe on the next page", r"home page flow settled on page 1: NAV_MODE_COMMITTED -1"),
    ("the state committed it", r"state: mode 1 style 0, panel closed"),
    ("GSP settled the pull with the drawer open", r"panel drawer settled open: NAV_PANEL_RELEASED 1"),
    ("the state opened the control centre", r"state: mode 1 style 0, panel open"),
    ("the Settings row routed (panel_route 2)", r"panel call \d+ arg 2"),
    ("its page shows in the detail layer", r"panel view: detail 1"),
    ("the drawer hides under it", r"panel view: drawer 0"),
    ("the covering detail page blocks native Home input before strokes can navigate",
     r"home page flow input blocked: covers 0x01"),
    ("the Factory reset row, reached by scrolling, routed (panel_route 10)", r"panel call \d+ arg 10"),
    ("Back returned to the main page: the drawer opens under the detail layer",
     r"panel view: drawer open"),
    ("the detail layer hides", r"panel view: detail 0"),
    ("GSP settled the pull up with the drawer closed", r"panel drawer settled closed: NAV_PANEL_RELEASED 0"),
    ("the state closed the control centre", r"state: mode 1 style 0, panel closed"),
    ("the control centre opened again", r"state: mode 1 style 0, panel open"),
    ("the Settings row routed again", r"panel call \d+ arg 2"),
    ("the lock key reached the runtime", r"key 0 down"),
    ("the key closed the control centre from Settings: the drawer shows open under the page",
     r"panel view: drawer open"),
    ("the detail layer hides", r"panel view: detail 0"),
    ("then the drawer closes as from the main page", r"panel drawer: close \(animated\)"),
    ("the state closed the control centre", r"state: mode 1 style 0, panel closed"),
    ("the lock key again", r"key 0 down"),
    ("the click went back: the page flow slides to Home", r"home page flow: set page 0 \(animated\)"),
    ("the state is Home", r"state: mode 0 style 0, panel closed"),
    ("GSP settled the second swipe", r"home page flow settled on page 1: NAV_MODE_COMMITTED -1"),
    ("the Home gesture's samples reached the runtime", r"pointer 240,3[0-9]{2} down"),
    # Pointer delivery commits the state; the next GSP tick applies its page.
    # Polling can observe those reports separately or together, in either
    # order. Both must follow the gesture; neither report can be omitted.
    ("the Home gesture committed Home and started its native slide",
     (r"home page flow: set page 0 \(animated\)",
      r"state: mode 0 style 0, panel closed")),
]


# Between these two steps a detail page shows: the strokes on it scroll its list or do
# nothing, so the log may hold no drawer outcome, no page swipe and no closed panel.
DETAIL_WINDOW = ("its page shows in the detail layer",
                 "Back returned to the main page: the drawer opens under the detail layer")
QUIET_ON_DETAIL = [r"NAV_PANEL_RELEASED", r"NAV_MODE_COMMITTED", r"panel closed"]


def ordered_evidence(log: str, sequence: list) -> tuple[list[str], int, dict]:
    """Match ordered steps; tuple-valued patterns are outcomes of one step."""
    problems, at, found = [], 0, {}
    for what, patterns in sequence:
        patterns = (patterns,) if isinstance(patterns, str) else patterns
        matches = [re.compile(pattern).search(log, at) for pattern in patterns]
        missing = [pattern for pattern, match in zip(patterns, matches) if match is None]
        if missing:
            problems.append(f"missing, after the steps before it: {what} ({'; '.join(missing)})")
            continue
        match = max(matches, key=lambda item: item.end())
        found.setdefault(what, match)
        at = match.end()
    return problems, at, found


def check(out: Path) -> list[str]:
    """The run's assertions on the event log: each step of EVIDENCE_SEQUENCE after the
    previous one, and nothing but the page's own scrolling while a detail page shows."""
    log = (out / "events.log").read_text(encoding="utf-8")
    problems, at, found = ordered_evidence(log, EVIDENCE_SEQUENCE)
    if all(step in found for step in DETAIL_WINDOW):
        window = log[found[DETAIL_WINDOW[0]].end():found[DETAIL_WINDOW[1]].start()]
        for pattern in QUIET_ON_DETAIL:
            if re.search(pattern, window):
                problems.append(f"while a detail page showed, the log has {pattern!r}: a stroke on "
                                "the page reached the drawer, the Home page flow or the state")
    # The page change C started must not read back as a swipe of the user's.
    if not problems and re.search(r"NAV_MODE_COMMITTED", log[at:]):
        problems.append("after the Home gesture a page change was reported that no swipe made")
    return problems


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--product", type=Path, help="product directory or product.json to build and run")
    parser.add_argument("--script", type=Path, default=DEFAULT_SCRIPT, help="the driver script")
    parser.add_argument("--out", type=Path, required=True, help="the output directory")
    parser.add_argument("--build-dir", type=Path, default=simrun.DEFAULT_BUILD_DIR,
                        help="CMake build directory of sim/gsp")
    parser.add_argument("--no-check", action="store_true", help="skip the evidence assertions")
    parser.add_argument("--test-product", action="store_true",
                        help="exercise a product descriptor's start, event, frame and tap callbacks")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    args = parser.parse_args(argv)
    if args.product and args.test_product:
        parser.error("--product and --test-product are mutually exclusive")
    if args.product and args.script == DEFAULT_SCRIPT:
        parser.error("--product requires an explicit --script for its mode layout")
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    checks = out / "checks.txt"
    started = time.monotonic()
    work = Path(tempfile.mkdtemp(prefix="rt", dir=os.environ.get("TMPDIR", "/tmp")))
    try:
        _, simulator = simrun.pinned_tools()
        component = simrun.package_dir()
        built = simrun.build(args.build_dir, component, args.jobs, args.product)
        if "runtime" not in built:
            raise RunError("sim/gsp has no runtime target; reconfigure it")
        snapshot = None
        if args.product:
            manifest = args.product / "product.json" if args.product.is_dir() else args.product
            snapshot = snapshot_product_manifest(manifest, out,
                                                 built.get("product_manifest_sha256", ""))
        script = (ROOT / "sim/gsp/runtime_product.script"
                  if args.test_product and args.script == DEFAULT_SCRIPT else args.script)
        checks.unlink(missing_ok=True)
        run(simulator, built, script.resolve(), out, work, args.test_product)
        made = sheets(out)
        if args.no_check:
            problems = []
        elif args.test_product:
            events = (out / "events.log").read_text(encoding="utf-8")
            problems = [f"missing product callback: {name}"
                        for name in ("on_start", "on_event", "on_frame", "on_tap")
                        if f"test product: {name}" not in events]
            if events.count("test product: on_start") != 1:
                problems.append("product must start exactly once")
            for name in ("product_toast", "product_after_toast"):
                if not (out / f"{name}.png").is_file():
                    problems.append(f"missing product capture: {name}")
        elif args.product:
            events = (out / "events.log").read_text(encoding="utf-8")
            problems = [] if "runtime started on the system scene (manifest product)" in events else ["manifest product did not start"]
            if not json.loads((out / "frames.json").read_text(encoding="utf-8")):
                problems.append("product script captured no frames")
        else:
            problems = check(out)
        report = "".join(f"{p}\n" for p in problems) or (
            "checks skipped\n" if args.no_check else "all checks passed\n"
        )
        if snapshot is not None:
            report += f"product manifest: {snapshot.name}\n"
        checks.write_text(report, encoding="utf-8")
        for problem in problems:
            print(f"RUNTIME RUN: {problem}")
        print(f"RUNTIME RUN {'FAIL' if problems else 'OK'}: {len(made)} contact sheets, events in "
              f"{out / 'events.log'}, in {time.monotonic() - started:.1f}s")
        return 1 if problems else 0
    except simrun.Skip as exc:
        print(f"gsp_runtime_run: skipped, {exc}", file=sys.stderr)
        return simrun.SKIP
    except (OSError, RunError, simrun.RunError) as exc:
        print(f"gsp_runtime_run: FAIL: {exc}", file=sys.stderr)
        return 1
    finally:
        try:
            work.rmdir()
        except OSError:
            pass


if __name__ == "__main__":
    raise SystemExit(main())
