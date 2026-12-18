#!/usr/bin/env python3
"""Run the framework's GSP UI in the pinned GSP simulator and capture a frame.

The PC skeleton of the GSP UI (docs/DEVELOPMENT.md, "The GSP UI"):

1. builds sim/gsp, the device's UI start-up as a native backend on the
   esp-gsp package's tools/sim_bridge, together with the system scene bundle
   (cmake/mosaico_gsp_bundle.cmake: the same scene, profile and flags as the
   firmware, so the simulator runs the bundle the firmware embeds);
2. starts the pinned simulator (tools/gsp_tools.lock.json) headless with that
   bundle, its API channel on stdio and a backend listener on a free loopback
   port, and attaches the backend;
3. once the backend reports that its start-up reached a rendered frame,
   captures the screen twice as raw RGB565 and requires the two to be equal
   (a settled frame);
4. stops everything it started, the simulator and the backend, and nothing
   else.

`--out FILE` keeps the frame (480x480 little-endian RGB565). `--check` is the
gate: the frame must equal, pixel for pixel, the expected frame computed with
the font gate's emulation (the store's layout and coverage, blended as GSP blends;
tools/gsp_font_grid.py and tools/gsp_icon_grid.py) for every label the linker
recorded, over the screen colour elsewhere. Surfaces that start hidden (the
chrome, which the start-up leaves hidden) are not drawn and not emulated; the
chrome gate, tools/gsp_chrome_gate.py, holds them to their pinned frames. It also refuses
a vacuous pass: an expected label without ink, or a capture that a one-pixel
shift of a label would still match.

Exit status 77 means skipped: the pinned GSP tools or the esp-gsp package are
not installed. The gate never downloads them.
"""

from __future__ import annotations

import argparse
import json
import os
import select
import signal
import socket
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "components" / "mosaico_fonts" / "tools"))

import check_gsp_tools  # noqa: E402

SKIP = 77
PROJECT = ROOT / "sim" / "gsp"
DEFAULT_BUILD_DIR = PROJECT / "build"
WIDTH = HEIGHT = 480
STARTUP_TIMEOUT = 60.0


class RunError(RuntimeError):
    """A failure of the run itself (not a frame difference)."""


class Skip(RunError):
    """The pinned tools or the package are not installed."""


# --- tools, package, build ---------------------------------------------------------

def pinned_tools() -> tuple[Path, Path]:
    lock = json.loads(check_gsp_tools.DEFAULT_LOCK.read_text(encoding="utf-8"))
    found = []
    for product in ("gspc", "sim"):
        binary, problems = check_gsp_tools.locate(lock, product)
        if binary is None:
            message = "; ".join(problems)
            if all("not installed" in problem for problem in problems):
                raise Skip(message)
            raise RunError(message)
        found.append(binary)
    return found[0], found[1]


def package_dir() -> Path:
    """The esp-gsp package whose sim_bridge the backend links; its version must be the
    pinned simulator's."""
    candidate = Path(os.environ.get("ESP_GSP_COMPONENT_DIR")
                     or ROOT / "managed_components" / "espressif__esp-gsp")
    if not (candidate / "tools" / "sim_bridge" / "CMakeLists.txt").is_file():
        raise Skip(f"no esp-gsp package at {candidate}: configure a firmware build once (the "
                   "component manager installs espressif/esp-gsp) or set ESP_GSP_COMPONENT_DIR")
    manifest = (candidate / "idf_component.yml").read_text(encoding="utf-8")
    version = next((line.split(":", 1)[1].strip().strip("'\"") for line in manifest.splitlines()
                    if line.startswith("version:")), None)
    lock = json.loads(check_gsp_tools.DEFAULT_LOCK.read_text(encoding="utf-8"))
    if version != lock["tools"]["sim"]["version"]:
        raise RunError(f"{candidate} is esp-gsp {version}; the pinned simulator is "
                       f"{lock['tools']['sim']['version']}")
    return candidate


def build(build_dir: Path, component: Path, jobs: int, product: Path | None = None) -> dict:
    """Configure and build sim/gsp; the paths of the backend, the bundle and the label record."""
    configure = ["cmake", "-S", str(PROJECT), "-B", str(build_dir), "-DCMAKE_BUILD_TYPE=Release",
                 f"-DESP_GSP_COMPONENT_DIR={component}", f"-DMOSAICO_GSP_PYTHON={sys.executable}"]
    manifest_path = ((product / "product.json") if product and product.is_dir() else product)
    configure.append(f"-DMOSAICO_PRODUCT_MANIFEST={manifest_path.resolve() if manifest_path else ''}")
    for command in (configure, ["cmake", "--build", str(build_dir), "--config", "Release",
                                "--parallel", str(jobs)]):
        result = subprocess.run(command, capture_output=True, text=True)
        if result.returncode:
            raise RunError(f"{' '.join(command[:2])} failed:\n{(result.stdout + result.stderr)[-3000:]}")
    manifest = build_dir / "mosaico_gsp_backend-Release.json"
    if not manifest.is_file():
        raise RunError(f"{manifest} is missing after the build")
    return json.loads(manifest.read_text(encoding="utf-8"))


# --- the simulator and the backend ----------------------------------------------------

def start(command: list[str], log: Path, **kwargs) -> subprocess.Popen:
    # A session of its own, so stopping it reaches nothing outside it.
    with log.open("w") as stream:
        if kwargs.get("stdout") == "log":
            kwargs["stdout"] = stream
        return subprocess.Popen(command, stderr=stream, start_new_session=True, **kwargs)


def stop(process: subprocess.Popen | None, grace: float = 6.0) -> None:
    if process is None or process.poll() is not None:
        return
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        return
    try:
        process.wait(timeout=grace)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait()


def free_port() -> int:
    """A loopback port nothing listens on now. `--backend-enable` alone tries only the
    ten ports 8684-8693, which other sessions' simulators may all hold."""
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


class Simulator:
    """The pinned simulator: API channel on stdio, backend on a free loopback port."""

    def __init__(self, binary: Path, bundle: Path, work: Path):
        self.ready_file = work / "sim.ready.json"
        self.log = work / "simulator.log"
        self.ready_file.unlink(missing_ok=True)
        # No --backend-required: the capture waits for the backend's own report
        # instead, and a simulator that is not waiting for a backend answers
        # `quit` at once after the backend has gone.
        self.process = start([str(binary), "--bundle", str(bundle), "--headless", "--frames", "0",
                              "--fps", "1000", "--api-listen", "stdio",
                              "--backend-listen", f"tcp://127.0.0.1:{free_port()}",
                              "--fail-on-error", "--ready-file", str(self.ready_file)],
                             self.log, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.next_id = 0
        self.buffer = b""

    def backend_endpoint(self, timeout: float = STARTUP_TIMEOUT) -> str:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.process.poll() is not None:
                raise RunError(f"the simulator exited while starting ({self.process.returncode}): "
                               + self.log.read_text(errors="replace")[-800:])
            try:
                info = json.loads(self.ready_file.read_text(encoding="utf-8"))
            except (FileNotFoundError, ValueError):
                time.sleep(0.05)
                continue
            backend = info.get("backend") if isinstance(info, dict) else None
            if info.get("pid") != self.process.pid or not isinstance(backend, str) \
                    or not backend.startswith("tcp://127."):
                raise RunError(f"unexpected simulator readiness record: {info}")
            return backend
        raise RunError("the simulator did not become ready")

    def _read(self, timeout: float = 30.0) -> dict:
        deadline = time.monotonic() + timeout
        stream = self.process.stdout.fileno()
        while True:
            head, separator, rest = self.buffer.partition(b"\r\n\r\n")
            if separator:
                length = int(head.split(b":", 1)[1])
                if len(rest) >= length:
                    self.buffer = rest[length:]
                    return json.loads(rest[:length])
            ready, _, _ = select.select([stream], [], [], max(0.0, deadline - time.monotonic()))
            if not ready:
                raise RunError("the simulator did not answer")
            chunk = os.read(stream, 65536)
            if not chunk:
                raise RunError("the simulator exited")
            self.buffer += chunk

    def call(self, method: str, params: dict | None = None):
        self.next_id += 1
        body = json.dumps({"jsonrpc": "2.0", "id": self.next_id, "method": method,
                           "params": params or {}}).encode()
        self.process.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        self.process.stdin.flush()
        while True:
            message = self._read()
            if message.get("id") == self.next_id:
                if "error" in message:
                    raise RunError(f"simulator {method}: {message['error']}")
                return message.get("result")

    def screenshot(self, path: Path):
        import numpy as np

        self.call("screenshot", {"path": str(path), "format": "raw"})
        data = path.read_bytes()
        if len(data) != WIDTH * HEIGHT * 2:
            raise RunError(f"screenshot {path.name} has {len(data)} bytes")
        return np.frombuffer(data, "<u2").reshape(HEIGHT, WIDTH).copy()

    def close(self) -> None:
        if self.process.poll() is None:
            try:
                self.call("quit")
            except (RunError, OSError, ValueError):
                pass
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass
        stop(self.process)


def capture(built: dict, simulator_binary: Path, work: Path):
    """Run the bundle with the backend attached; the settled frame."""
    simulator = backend = None
    try:
        for attempt in range(3):
            simulator = Simulator(simulator_binary, Path(built["bundle"]), work)
            try:
                endpoint = simulator.backend_endpoint()
                break
            except RunError as exc:
                simulator.close()
                # Another process took the free port first: try another one.
                if "in use" not in str(exc) or attempt == 2:
                    raise
        ready = work / "backend.ready"
        ready.unlink(missing_ok=True)  # a kept work directory holds the last run's
        backend = start([built["executable"], "--endpoint", endpoint], work / "backend.log",
                        env={**os.environ, "MOSAICO_GSP_READY_FILE": str(ready)})
        deadline = time.monotonic() + STARTUP_TIMEOUT
        while not ready.exists():
            if backend.poll() is not None:
                raise RunError(f"the backend exited during start-up ({backend.returncode}): "
                               + (work / "backend.log").read_text(errors="replace")[-800:])
            if simulator.process.poll() is not None:
                raise RunError("the simulator exited during the backend's start-up: "
                               + (work / "simulator.log").read_text(errors="replace")[-800:])
            if time.monotonic() > deadline:
                raise RunError("the backend did not report its start-up")
            time.sleep(0.02)
        simulator.call("wait", {"frames": 3})
        first = simulator.screenshot(work / "frame.rgb565")
        simulator.call("wait", {"frames": 3})
        second = simulator.screenshot(work / "frame.again.rgb565")
        if not (first == second).all():
            raise RunError("two captures of the settled scene differ")
        if backend.poll() is not None:
            raise RunError(f"the backend exited ({backend.returncode})")
        return first
    finally:
        stop(backend)
        if simulator is not None:
            simulator.close()


# --- the expected frame ------------------------------------------------------------------

@dataclass
class Expected:
    image: object          # np.ndarray, RGB565
    boxes: list[tuple[str, tuple[int, int, int, int]]]


def expected_frame(record: dict, shift: tuple[str, int] | None = None) -> Expected:
    """The scene the linker recorded, as the font gate emulates it: every label in paint
    order, the store's layout and coverage blended as GSP blends, over the screen colour.
    `shift` moves one label right by that many pixels (a negative control)."""
    import numpy as np

    import gsp_font_grid as grid
    import gsp_icon_grid as icon_grid
    import icon_font
    import gsp_fonts

    if (record.get("w"), record.get("h")) != (WIDTH, HEIGHT):
        raise RunError(f"the scene is {record.get('w')}x{record.get('h')}; the gate emulates "
                       f"{WIDTH}x{HEIGHT}")
    entries = {entry.name: entry for entry in gsp_fonts.read_manifest().values()}
    fonts: dict[str, gsp_fonts.GlyphFont] = {}
    icons = None
    image = np.full((HEIGHT, WIDTH), int(record["screen_bg"], 16), np.uint16)
    cover = np.zeros((HEIGHT, WIDTH), np.uint8)
    boxes = []
    for index, label in enumerate(record["labels"]):
        if label.get("hidden"):
            continue
        name = label.get("name") or f"label {index}"
        x = label["x"] + (shift[1] if shift and shift[0] == name else 0)
        fg = int(label["fg"], 16)
        if label["kind"] == "text":
            if fonts.get(label["font"]) is None:
                fonts[label["font"]] = gsp_fonts.GlyphFont.from_file(entries[label["font"]].source)
            frame = grid.Frame(name, label["font"], "static", labels=[grid.Label(
                label["font"], x, label["y"], label["w"], label["h"], fg, label["text"])])
            image, cover = grid.emulate(frame, fonts, base=(image, cover))
        elif label["kind"] == "icon":
            if icons is None:
                icons, _ = icon_font.load_committed()
            frame = grid.Frame(name, icon_font.FONT_NAME, "static", labels=[icon_grid.IconLabel(
                icon_font.FONT_NAME, x, label["y"], label["w"], label["h"], fg, label["text"],
                None, label["icon"], x, label["y"])])
            image, cover = icon_grid.emulate(frame, icons, base=(image, cover))
        else:
            raise RunError(f"{name}: the gate does not emulate {label['kind']} labels")
        boxes.append((name, (x, label["y"], label["w"], label["h"])))
    return Expected(image, boxes)


def shown_at_start(scene: dict) -> list[dict]:
    """The objects drawn at start-up: neither they nor an ancestor start hidden, and they
    are not in a closed drawer or on a page shown later (mosaico_scene_link.starts_hidden)."""
    import mosaico_scene_link
    by_name = {obj["name"]: obj for obj in scene["objects"] if "name" in obj}
    return [obj for obj in scene["objects"] if not mosaico_scene_link.starts_hidden(obj, by_name)]


# Grouping objects that draw nothing of their own without a fill (the Home page flow and
# its pages, a closed drawer's frame).
GROUPS = ("container", "layer", "page_flow", "stackview", "drawer")


def unsupported_objects(scene: dict) -> list[str]:
    """Objects drawn at start-up that the expected frame does not model; the gate
    refuses to compare them. A drawer is closed at start (its content is off screen) and
    a group without a fill draws nothing."""
    return [f"{obj.get('name', obj['type'])} ({obj['type']})" for obj in shown_at_start(scene)
            if obj["type"] != "label" and not (
                obj["type"] in GROUPS and "bg_color" not in obj and "border_color" not in obj)
            and not (obj["type"] == "drawer" and not obj.get("open", False))]


def check(frame, record: dict, scene: dict) -> tuple[bool, list[str]]:
    import numpy as np

    lines = []
    unsupported = unsupported_objects(scene)
    if unsupported:
        raise RunError("the gate emulates labels on the screen colour only; extend it for "
                       + ", ".join(unsupported))
    expected = expected_frame(record)
    background = int(record["screen_bg"], 16)
    differing = frame != expected.image
    passed = not differing.any()
    lines.append(f"frame vs the store's layout + GSP blend: {int(differing.sum())} pixels differ")
    shown = [label for label in record["labels"] if not label.get("hidden")]
    for (name, (x, y, w, h)), label in zip(expected.boxes, shown):
        box = expected.image[y:y + h, x:x + w]
        ink = int((box != background).sum())
        captured = int((frame[y:y + h, x:x + w] != background).sum())
        shifted = expected_frame(record, (name, 1)).image
        control = not np.array_equal(shifted, frame)
        lines.append(f"{name}: {label['kind']} {label['font']} box {x},{y} {w}x{h}: "
                     f"{ink} ink pixels expected, {captured} captured; "
                     f"a 1 px shift {'is caught' if control else 'is NOT caught'}")
        if ink == 0 or not control:
            passed = False
    return passed, lines


# --- command line --------------------------------------------------------------------------

def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--build-dir", type=Path, default=DEFAULT_BUILD_DIR,
                        help="CMake build directory of sim/gsp (default: sim/gsp/build)")
    parser.add_argument("--out", type=Path, help="write the captured frame (raw RGB565, 480x480)")
    parser.add_argument("--check", action="store_true",
                        help="compare the frame with the emulated system scene; exit 1 on any difference")
    parser.add_argument("--work-dir", type=Path, help="keep the logs and captures here")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    args = parser.parse_args(argv)
    temporary = None
    work = args.work_dir
    if work is None:
        temporary = tempfile.TemporaryDirectory(prefix="gsp-sim-run-")
        work = Path(temporary.name)
    else:
        work.mkdir(parents=True, exist_ok=True)
    started = time.monotonic()
    try:
        _, simulator_binary = pinned_tools()
        component = package_dir()
        built = build(args.build_dir, component, args.jobs)
        frame = capture(built, simulator_binary, work)
        if args.out:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_bytes(frame.astype("<u2").tobytes())
        print(f"captured the system scene ({Path(built['bundle']).stat().st_size}-byte bundle) "
              f"in {time.monotonic() - started:.1f}s")
        if not args.check:
            return 0
        record = json.loads(Path(built["link_record"]).read_text(encoding="utf-8"))
        scene = json.loads(Path(built["link_record"]).with_name(
            record["scene"] + ".json").read_text(encoding="utf-8"))
        passed, lines = check(frame, record, scene)
        for line in lines:
            print(line)
        print("GSP system scene: " + ("PASS" if passed else "FAIL"))
        return 0 if passed else 1
    except Skip as exc:
        print(f"gsp_sim_run: skipped, {exc}", file=sys.stderr)
        return SKIP
    except RunError as exc:
        print(f"gsp_sim_run: FAIL: {exc}", file=sys.stderr)
        return 1
    finally:
        if temporary:
            temporary.cleanup()


if __name__ == "__main__":
    raise SystemExit(main())
