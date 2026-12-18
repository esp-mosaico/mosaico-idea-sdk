#!/usr/bin/env python3
"""Serve the ESP-GSP PC review shell against the real framework runtime."""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import signal
from select import select
import socket
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

try:
    from .claw_preview import ClawPreview
    from .mirror import ProjectMirror, device_online
except ImportError:
    from claw_preview import ClawPreview
    from mirror import ProjectMirror, device_online
from urllib.error import HTTPError, URLError
from urllib.parse import urlparse, urlsplit
from urllib.request import Request, urlopen


PROJECT_ROOT = Path(__file__).resolve().parents[2]
WEB_ROOT = Path(__file__).resolve().parent / "web"
WIDTH = HEIGHT = 480
MAX_INPUT_BYTES = 64 * 1024
KEYS = {"top": 0, "action": 1}
SLOT_NAMES = {"left", "right"}
BOARD_TYPES = ("empty", "sensor", "camera")

# Only real framework surfaces belong in the shared review shell.
FRAMEWORK_ROUTES = {
    "home": ("主页", "Home", 2, ()),
    "control": ("控制中心", "Control center", 2, ()),
    "connection": ("连接", "Connection", 3, ((84, 426),)),
    "wifi": ("Wi-Fi", "Wi-Fi", 3, ((84, 426), (240, 145))),
    "ai": ("AI 服务", "AI service", 3, ((84, 426), (240, 211))),
    "claw": ("CLAW 配置", "CLAW setup", 3, ((84, 426), (240, 277))),
    "settings": ("设置", "Settings", 2, ((396, 426),)),
    "brightness": ("亮度", "Brightness", 2, ((396, 426), (240, 145))),
    "volume": ("音量", "Volume", 2, ((396, 426), (240, 211))),
    "setup": ("配网", "Set up Wi-Fi", 1, ()),
    "guide": ("操作引导", "Guide", 1, ()),
}


def default_slots() -> dict[str, dict]:
    """Return the physical review fixture shown when the simulator boots."""
    return {
        "left": {"type": "camera", "present": True},
        "right": {"type": "sensor", "present": True},
    }


class SimulatorError(RuntimeError):
    """A recoverable simulator startup or command failure."""


def _read_http_headers(sock: socket.socket) -> tuple[bytes, bytes]:
    data = bytearray()
    while b"\r\n\r\n" not in data:
        chunk = sock.recv(4096)
        if not chunk or len(data) > 64 * 1024:
            raise OSError("device mirror handshake failed")
        data.extend(chunk)
    marker = data.index(b"\r\n\r\n") + 4
    return bytes(data[:marker]), bytes(data[marker:])


def _upstream_websocket(gateway: str, path: str, token: str | None) -> tuple[socket.socket, bytes]:
    target = urlsplit(gateway)
    if target.scheme not in ("http", "https") or not target.hostname:
        raise OSError("device mirror Gateway must use http or https")
    port = target.port or (443 if target.scheme == "https" else 80)
    upstream = socket.create_connection((target.hostname, port), timeout=8)
    if target.scheme == "https":
        import ssl
        upstream = ssl.create_default_context().wrap_socket(upstream, server_hostname=target.hostname)
    key = base64.b64encode(os.urandom(16)).decode("ascii")
    host = target.hostname if target.port is None else f"{target.hostname}:{target.port}"
    auth = f"Authorization: Bearer {token}\r\n" if token else ""
    upstream.sendall((f"GET {path} HTTP/1.1\r\nHost: {host}\r\nUpgrade: websocket\r\n"
                      f"Connection: Upgrade\r\n{auth}Sec-WebSocket-Key: {key}\r\n"
                      "Sec-WebSocket-Version: 13\r\n\r\n").encode("ascii"))
    headers, leftover = _read_http_headers(upstream)
    if b" 101 " not in headers.split(b"\r\n", 1)[0]:
        upstream.close()
        raise OSError("device mirror Gateway rejected WebSocket")
    return upstream, leftover


def png_chunk(kind: bytes, payload: bytes) -> bytes:
    size = len(payload).to_bytes(4, "big")
    crc = zlib.crc32(kind + payload).to_bytes(4, "big")
    return size + kind + payload + crc


def rgb565_png(raw: bytes) -> bytes:
    """Convert the simulator's little-endian RGB565 surface to an RGB PNG."""
    expected = WIDTH * HEIGHT * 2
    if len(raw) != expected:
        raise SimulatorError(f"capture has {len(raw)} bytes; expected {expected}")
    rows = bytearray()
    for y in range(HEIGHT):
        rows.append(0)
        row = raw[y * WIDTH * 2 : (y + 1) * WIDTH * 2]
        for x in range(0, len(row), 2):
            pixel = row[x] | (row[x + 1] << 8)
            red = ((pixel >> 11) & 0x1F) * 255 // 31
            green = ((pixel >> 5) & 0x3F) * 255 // 63
            blue = (pixel & 0x1F) * 255 // 31
            rows.extend((red, green, blue))
    header = b"\x89PNG\r\n\x1a\n"
    ihdr = (WIDTH.to_bytes(4, "big") + HEIGHT.to_bytes(4, "big") +
            b"\x08\x02\x00\x00\x00")
    return header + png_chunk(b"IHDR", ihdr) + png_chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + png_chunk(b"IEND", b"")


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        probe.bind(("127.0.0.1", 0))
        return int(probe.getsockname()[1])


def terminate(process: subprocess.Popen[bytes] | None) -> None:
    if process is None or process.poll() is not None:
        return
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        return
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait(timeout=5)


def framework_manifest(framework_root: Path, explicit: Path | None) -> dict:
    env_manifest = os.environ.get("MOSAICO_GSP_MANIFEST")
    manifest = explicit or (Path(env_manifest) if env_manifest else None)
    if manifest is None:
        manifest = framework_root / "sim" / "gsp" / "build" / "mosaico_gsp_backend-Release.json"
    if not manifest.is_absolute():
        manifest = Path.cwd() / manifest
    manifest = manifest.resolve()
    if not manifest.is_file():
        raise SimulatorError(
            f"GSP manifest is missing: {manifest}. Build framework/sim/gsp first.")
    data = json.loads(manifest.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise SimulatorError(f"GSP manifest must contain a JSON object: {manifest}")
    manifest_dir = manifest.parent
    for key in ("runtime", "bundle"):
        value = Path(str(data.get(key, "")))
        if not value.is_absolute():
            value = (manifest_dir / value).resolve()
        if not value.is_file():
            raise SimulatorError(f"manifest {key} does not exist: {value}")
        data[key] = str(value)
    return data


class GspSession:
    """Own one pinned ESP-GSP simulator, runtime driver, and command FIFO."""

    def __init__(self, framework_root: Path, manifest: Path | None = None):
        self.framework_root = framework_root.resolve()
        self.manifest_path = manifest.resolve() if manifest else None
        self.lock = threading.RLock()
        self.simulator: subprocess.Popen[bytes] | None = None
        self.driver: subprocess.Popen[bytes] | None = None
        self.command_pipe = None
        self._fifo_reader_fd: int | None = None
        self.work: Path | None = None
        self.output: Path | None = None
        self.raw_capture: Path | None = None
        self.screen_stream: str | None = None
        self.started_at = 0.0
        self.slots: dict[str, dict | None] = default_slots()
        self.host_events: list[str] = []
        # Keep the review controls and the runtime fixture on one state model.
        # The browser can therefore recover the exact state after a refresh.
        self.status: dict[str, object] = {
            "cloud": "on", "cell": "on", "wifi": "on", "bt": "off",
            "battery": 100, "charging": False,
        }
        self.last_external_event: dict[str, object] | None = None
        self._external_event_sequence = 0
        self.review_route = "home"
        self._start()

    def _load_tools(self):
        tools_root = self.framework_root / "tools"
        sys.path.insert(0, str(tools_root))
        try:
            import gsp_sim_run  # type: ignore
        except ImportError as exc:
            raise SimulatorError(f"cannot load framework GSP tools: {exc}") from exc
        try:
            _, simulator = gsp_sim_run.pinned_tools()
        except Exception as exc:  # the helper has useful prerequisite diagnostics
            raise SimulatorError(str(exc)) from exc
        return simulator

    def _start(self) -> None:
        simulator_binary = self._load_tools()
        manifest = framework_manifest(self.framework_root, self.manifest_path)
        self.work = Path(tempfile.mkdtemp(prefix="esp-gsp-pc-"))
        self.output = self.work / "captures"
        self.output.mkdir()
        ready_file = self.work / "sim.ready.json"
        fifo = self.work / "commands.fifo"
        os.mkfifo(fifo)
        sim_log = (self.work / "simulator.log").open("wb")
        # The simulator's own preview port streams every repaint (dirty
        # rectangles) to the browser; input still goes through the runtime.
        self.simulator = subprocess.Popen(
            [str(simulator_binary), "--bundle", manifest["bundle"],
             "--visual-listen", "127.0.0.1:0", "--frames", "0",
             "--fps", "100", "--api-listen", "unix://api.sock",
             "--backend-listen", f"tcp://127.0.0.1:{free_port()}", "--fail-on-error",
             "--ready-file", str(ready_file)],
            cwd=self.work, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
            stderr=sim_log, start_new_session=True)
        try:
            backend, browser = self._wait_ready(ready_file, self.simulator)
            self.screen_stream = (browser.rstrip("/").replace("http://", "ws://", 1) + "/ws"
                                  if browser.startswith("http://127.") else None)
            # Keep a reader and writer open while the runtime driver opens the
            # command FIFO. Opening one O_RDWR descriptor is not portable across
            # all host kernels: a dedicated nonblocking reader makes startup
            # deterministic.
            self._fifo_reader_fd = os.open(fifo, os.O_RDONLY | os.O_NONBLOCK)
            fifo_fd = os.open(fifo, os.O_WRONLY)
            self.command_pipe = os.fdopen(fifo_fd, "w", buffering=1, encoding="utf-8")
            driver_log = (self.work / "runtime.log").open("wb")
            self.driver = subprocess.Popen(
                [manifest["runtime"], "--endpoint", backend, "--api", "api.sock",
                 str(fifo), str(self.output)],
                cwd=self.work, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                stderr=driver_log, start_new_session=True)
            # The runtime driver keeps its event log buffered until shutdown.
            # Its connected bridge and live process are the startup signal; the
            # first capture below is the stronger readiness check.
            time.sleep(0.5)
            if self.driver.poll() is not None:
                raise SimulatorError(self._runtime_error())
            self.send("boot 1")
            # The framework's boot overlay holds the brand for roughly 3.1 s.
            # Start the browser on the settled Home surface so the first visual
            # check exercises the usable device state.
            self.send("wait 4000")
            self.capture("initial")
            self.started_at = time.time()
        except Exception:
            self.stop()
            raise

    @staticmethod
    def _wait_ready(path: Path, process: subprocess.Popen[bytes]) -> tuple[str, str]:
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            if process.poll() is not None:
                raise SimulatorError(f"pinned GSP simulator exited with {process.returncode}")
            try:
                data = json.loads(path.read_text(encoding="utf-8"))
            except (FileNotFoundError, json.JSONDecodeError):
                time.sleep(0.05)
                continue
            endpoint = data.get("backend")
            if isinstance(endpoint, str) and endpoint.startswith("tcp://127."):
                browser = data.get("browser")
                return endpoint, browser if isinstance(browser, str) else ""
        raise SimulatorError("pinned GSP simulator did not become ready")

    def _runtime_error(self) -> str:
        path = self.work / "runtime.log" if self.work else None
        detail = path.read_text(encoding="utf-8", errors="replace")[-1200:] if path and path.exists() else ""
        return f"GSP runtime exited ({self.driver.returncode if self.driver else 'unknown'}): {detail}"

    def send(self, command: str) -> None:
        with self.lock:
            if not self.command_pipe or not self.driver or self.driver.poll() is not None:
                raise SimulatorError(self._runtime_error())
            self.command_pipe.write(command + "\n")
            self.command_pipe.flush()
            self._record_host_event(command)

    def navigate(self, route: str) -> None:
        if route not in FRAMEWORK_ROUTES:
            raise SimulatorError(f"unsupported framework route: {route}")
        with self.lock:
            if route == "setup":
                # Unprovisioned boot: brand, then the on-device network list.
                # A Claw pairing card sits above that list, so drop it.
                self.send("pairing_hide")
                self.send("boot 0")
                self.send("wait 4000")
                self.send("pairing_hide")
            else:
                if self.review_route == "setup":
                    # The setup overlay stays up until a provisioned boot with
                    # the station online leaves it. Restore the review fixture
                    # first so the brand timeout does not open setup again.
                    self.send("status 2 2")
                    self.send("boot 1")
                    self.send("wait 4000")
                self.send("home")
                if route == "guide":
                    self.send("guide")
                    self.send("wait 500")
                elif route != "home":
                    self.send("swipe 240 4 240 340 10 15")
                    self.send("wait 500")
                    for x, y in FRAMEWORK_ROUTES[route][3]:
                        self.send(f"down {x} {y}")
                        self.send("wait 70")
                        self.send(f"up {x} {y}")
                        self.send("wait 600")
            self.review_route = route
            # Fence the command stream before acknowledging navigation.
            self.capture("navigation")

    def _record_host_event(self, event: str) -> None:
        self.host_events.append(event)
        del self.host_events[:-200]

    def capture(self, name: str = "current") -> bytes:
        with self.lock:
            if not self.output:
                raise SimulatorError("GSP runtime output is unavailable")
            raw = self.output / f"{name}.rgb565"
            if raw.exists():
                raw.unlink()
            self.send(f"capture {name}")
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                if raw.exists() and raw.stat().st_size == WIDTH * HEIGHT * 2:
                    self.raw_capture = raw
                    return raw.read_bytes()
                if self.driver and self.driver.poll() is not None:
                    raise SimulatorError(self._runtime_error())
                time.sleep(0.01)
            raise SimulatorError(f"capture {name!r} did not arrive")

    def event_tail(self) -> str:
        if not self.work:
            return ""
        path = self.work / "events.log"
        try:
            return path.read_text(encoding="utf-8", errors="replace")[-5000:]
        except FileNotFoundError:
            return ""

    def restart(self) -> None:
        with self.lock:
            self.stop()
            self.slots = default_slots()
            self.host_events.clear()
            self.status = {
                "cloud": "on", "cell": "on", "wifi": "on", "bt": "off",
                "battery": 100, "charging": False,
            }
            self.last_external_event = None
            self._external_event_sequence = 0
            self.review_route = "home"
            self._start()

    def record_external_event(self, event_type: str, label: str) -> None:
        """Persist a host-side event so the review UI can acknowledge it visibly."""
        with self.lock:
            self._external_event_sequence += 1
            self.last_external_event = {
                "type": event_type,
                "label": label,
                "sequence": self._external_event_sequence,
                "at": time.time(),
            }
            self._record_host_event(f"external {event_type}")

    def set_slot(self, slot: str, board: str | None) -> dict:
        with self.lock:
            if slot not in SLOT_NAMES:
                raise SimulatorError("slot must be left or right")
            if board not in BOARD_TYPES:
                raise SimulatorError(f"board must be one of {BOARD_TYPES}")
            value = None if board == "empty" else {"type": board, "present": True}
            self.slots[slot] = value
            self._record_host_event(f"slot {slot} {board}")
            return self.slots.copy()

    def is_running(self) -> bool:
        with self.lock:
            return bool(self.driver and self.driver.poll() is None)

    def simulator_is_running(self) -> bool:
        with self.lock:
            return bool(self.simulator and self.simulator.poll() is None)

    def state(self) -> dict:
        with self.lock:
            slots = {
                side: (dict(board) if board is not None else None)
                for side, board in self.slots.items()
            }
            return {
                "renderer": "esp-gsp",
                "routes": [{"id": key, "zh": value[0], "en": value[1], "group": value[2]}
                           for key, value in FRAMEWORK_ROUTES.items()] + [
                               {"id": "claw-web", "zh": "Claw 管理网页", "en": "Claw web console",
                                "group": 3, "href": "/claw"}],
                "display": {"width": WIDTH, "height": HEIGHT},
                "screen_stream": self.screen_stream,
                "running": bool(self.driver and self.driver.poll() is None),
                "simulator_running": bool(self.simulator and self.simulator.poll() is None),
                "uptime_s": round(max(0.0, time.time() - self.started_at), 2),
                "slots": slots,
                "status": dict(self.status),
                "last_external_event": dict(self.last_external_event) if self.last_external_event else None,
                "host_events": self.host_events[-20:],
                "runtime_events": self.event_tail(),
            }

    def stop(self) -> None:
        with self.lock:
            if self.command_pipe:
                try:
                    self.command_pipe.close()
                except OSError:
                    pass
                self.command_pipe = None
            if self._fifo_reader_fd is not None:
                try:
                    os.close(self._fifo_reader_fd)
                except OSError:
                    pass
                self._fifo_reader_fd = None
            terminate(self.driver)
            terminate(self.simulator)
            self.driver = None
            self.simulator = None
            if self.work:
                # The files remain under /tmp while the server is running and are
                # intentionally not copied into the source tree.
                for path in (self.work / "api.sock", self.work / "commands.fifo"):
                    try:
                        path.unlink()
                    except FileNotFoundError:
                        pass


class Handler(BaseHTTPRequestHandler):
    session: GspSession

    def _mirror_headers(self) -> dict[str, str]:
        headers = {"Content-Type": "application/json", "Accept": "application/json"}
        if self.server.agent_token:
            headers["Authorization"] = f"Bearer {self.server.agent_token}"
        return headers

    def _send(self, status: int, content_type: str, body: bytes) -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        self.wfile.write(body)

    def _json(self, status: int, value: dict) -> None:
        self._send(status, "application/json; charset=utf-8", json.dumps(value).encode())

    def do_OPTIONS(self) -> None:  # noqa: N802
        self.send_response(HTTPStatus.NO_CONTENT)
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.end_headers()

    def do_DELETE(self) -> None:  # noqa: N802
        if not self.server.claw_preview.handle(self):
            self._json(404, {"error": "not found"})

    def do_GET(self) -> None:  # noqa: N802
        if self.server.claw_preview.handle(self):
            return
        parsed = urlparse(self.path)
        try:
            if parsed.path == "/api/health":
                running = self.session.is_running()
                simulator_running = self.session.simulator_is_running()
                self._json(200 if running and simulator_running else 503, {
                    "ok": running and simulator_running,
                    "renderer": "esp-gsp",
                    "protocol": 1,
                    "running": running,
                    "simulator_running": simulator_running,
                })
                return
            if parsed.path == "/api/state":
                self._json(200, self.session.state())
                return
            if parsed.path == "/api/frame":
                raw = self.session.capture("current")
                self._send(200, "image/png", rgb565_png(raw))
                return
            if parsed.path.startswith("/api/device-mirror/"):
                self._resolve_mirror()
            if parsed.path == "/api/device-mirror/config":
                self._json(200, {"available": bool(self.server.mirror_gateway and self.server.mirror_device),
                                 "device": self.server.mirror_device or "", "fps": self.server.mirror_fps})
                return
            if parsed.path == "/api/device-mirror/health":
                if not self.server.mirror_gateway or not self.server.mirror_device:
                    self._json(200, {"available": False, "online": False})
                    return
                request = Request(
                    f"{self.server.mirror_gateway}/v2/devices/{self.server.mirror_device}",
                    headers=self._mirror_headers())
                try:
                    with urlopen(request, timeout=2) as response:
                        value = json.loads(response.read() or b"{}")
                    self._json(200, {"available": True, "online": device_online(value),
                                     "device": self.server.mirror_device})
                except HTTPError as exc:
                    self._json(200, {"available": True, "online": False,
                                     "device": self.server.mirror_device, "status": exc.code})
                except (OSError, URLError, ValueError):
                    self._json(200, {"available": True, "online": False,
                                     "device": self.server.mirror_device})
                return
            if parsed.path == "/api/device-mirror/ws":
                self._mirror_websocket()
                return
            relative = "index.html" if parsed.path in ("", "/") else parsed.path.lstrip("/")
            path = (WEB_ROOT / relative).resolve()
            if WEB_ROOT not in path.parents and path != WEB_ROOT:
                raise SimulatorError("invalid static path")
            if not path.is_file():
                self._send(404, "text/plain; charset=utf-8", b"not found")
                return
            content_type = {
                ".html": "text/html; charset=utf-8",
                ".css": "text/css; charset=utf-8",
                ".js": "application/javascript; charset=utf-8",
                ".png": "image/png",
            }.get(path.suffix, "application/octet-stream")
            self._send(200, content_type, path.read_bytes())
        except SimulatorError as exc:
            self._json(503, {"ok": False, "error": str(exc)})

    def _resolve_mirror(self):
        binding = getattr(self.server, "mirror_binding", None)
        if binding is not None:
            value = binding.resolve()
            self.server.mirror_gateway, self.server.mirror_device = value or (None, None)

    def _mirror_websocket(self) -> None:
        key = self.headers.get("Sec-WebSocket-Key")
        if not key or self.headers.get("Upgrade", "").lower() != "websocket":
            self._json(400, {"ok": False, "error": "WebSocket upgrade required"})
            return
        if not self.server.mirror_gateway or not self.server.mirror_device:
            self._json(503, {"ok": False, "error": "device mirror is not configured"})
            return
        upstream = None
        try:
            upstream, initial = _upstream_websocket(
                self.server.mirror_gateway,
                f"/v2/devices/{self.server.mirror_device}/streams/screen",
                self.server.agent_token,
            )
            accept = base64.b64encode(hashlib.sha1(
                (key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")
            ).digest()).decode("ascii")
            self.send_response(101, "Switching Protocols")
            self.send_header("Upgrade", "websocket")
            self.send_header("Connection", "Upgrade")
            self.send_header("Sec-WebSocket-Accept", accept)
            self.end_headers()
            client = self.connection
            client.settimeout(None); upstream.settimeout(None)
            if initial: client.sendall(initial)
            while True:
                readable, _, _ = select((client, upstream), (), (), 20)
                if not readable: continue
                for source in readable:
                    data = source.recv(64 * 1024)
                    if not data: return
                    (upstream if source is client else client).sendall(data)
        except (OSError, ValueError):
            return
        finally:
            if upstream is not None:
                try: upstream.close()
                except OSError: pass

    def do_POST(self) -> None:  # noqa: N802
        if self.server.claw_preview.handle(self):
            return
        path = urlparse(self.path).path
        if path in ("/api/device-mirror/start", "/api/device-mirror/stop"):
            self._resolve_mirror()
            if not self.server.mirror_gateway or not self.server.mirror_device:
                self._json(503, {"ok": False, "error": "device mirror is not configured"})
                return
            try:
                size = int(self.headers.get("Content-Length", "0")); body = self.rfile.read(size) if size else b"{}"
                payload = json.loads(body or b"{}")
                payload.setdefault("channel", "screen")
                if path.endswith("/start"):
                    payload.setdefault("fps", self.server.mirror_fps)
                    payload.setdefault("description", {})
                request = Request(
                    f"{self.server.mirror_gateway}/v2/devices/{self.server.mirror_device}/mirror/{path.rsplit('/', 1)[-1]}",
                    data=json.dumps(payload).encode(), method="POST", headers=self._mirror_headers())
                with urlopen(request, timeout=8) as response:
                    self._send(response.status, response.headers.get_content_type(), response.read())
            except (ValueError, json.JSONDecodeError) as exc:
                self._json(400, {"ok": False, "error": str(exc)})
            except HTTPError as exc:
                # A stale Gateway session reports 404 when the selected USB
                # device has gone offline. Surface the real cause in the
                # simulator instead of showing a generic HTTP error.
                if exc.code == 404:
                    self._json(503, {"ok": False, "error": "device is offline or mirror route is unavailable; reconnect the USB device and retry"})
                else:
                    self._json(502, {"ok": False, "error": f"Gateway HTTP {exc.code}: {exc.reason}"})
            except (OSError, URLError) as exc:
                self._json(502, {"ok": False, "error": str(exc)})
            return
        if path != "/api/input":
            self._json(404, {"ok": False, "error": "not found"})
            return
        try:
            try:
                size = int(self.headers.get("Content-Length", "0"))
            except ValueError as exc:
                raise SimulatorError("Content-Length must be an integer") from exc
            if size < 0 or size > MAX_INPUT_BYTES:
                raise SimulatorError(f"input body must be between 0 and {MAX_INPUT_BYTES} bytes")
            body = self.rfile.read(size)
            if len(body) != size:
                raise SimulatorError("input body ended before Content-Length")
            payload = json.loads(body or b"{}")
            result = self._input(payload)
            self._json(200, {"ok": True, "state": result})
        except (KeyError, ValueError, TypeError, SimulatorError, json.JSONDecodeError) as exc:
            self._json(400, {"ok": False, "error": str(exc)})

    def _input(self, payload: dict) -> dict:
        if not isinstance(payload, dict):
            raise SimulatorError("input payload must be a JSON object")
        action = payload.get("action")
        if action in {"down", "move", "up"}:
            x, y = int(payload["x"]), int(payload["y"])
            if not (0 <= x < WIDTH and 0 <= y < HEIGHT):
                raise SimulatorError("pointer coordinates must be inside 480x480")
            self.session.send(f"{action} {x} {y}")
        elif action == "swipe":
            values = [int(payload[key]) for key in ("x0", "y0", "x1", "y1")]
            if any(not (0 <= value < WIDTH) for value in (values[0], values[2])):
                raise SimulatorError("swipe x coordinates must be inside 480x480")
            if any(not (0 <= value < HEIGHT) for value in (values[1], values[3])):
                raise SimulatorError("swipe y coordinates must be inside 480x480")
            steps = max(1, min(60, int(payload.get("steps", 12))))
            interval = max(1, min(100, int(payload.get("interval_ms", 10))))
            self.session.send("swipe %d %d %d %d %d %d" % (*values, steps, interval))
        elif action == "key":
            name = str(payload.get("name"))
            if name not in KEYS:
                raise SimulatorError("runtime keys are top and action")
            if payload.get("click", False):
                self.session.send(f"click {KEYS[name]}")
            else:
                self.session.send(f"key {KEYS[name]} {1 if payload.get('pressed') else 0}")
        elif action == "navigate":
            self.session.navigate(str(payload.get("route", "")))
        elif action == "restart":
            self.session.restart()
        elif action == "slot":
            self.session.set_slot(str(payload.get("slot")), str(payload.get("board", "empty")))
        elif action == "power":
            connected = bool(payload.get("connected"))
            self.session.send(f"power {1 if connected else 0}")
            with self.session.lock:
                self.session.status["charging"] = connected
            self.session.record_external_event(
                "power_in" if connected else "power_out",
                "power connected" if connected else "power disconnected",
            )
        elif action == "status":
            # Apply all status fields as one fixture transaction.  The GSP
            # runtime consumes Wi-Fi/AI and battery/power; the remaining
            # badges are retained by the host until their device services are
            # available in the PC fixture.
            status = payload.get("status")
            if not isinstance(status, dict):
                raise SimulatorError("status payload must be an object")
            wifi = str(status.get("wifi", "off"))
            cloud = str(status.get("cloud", "off"))
            cell = str(status.get("cell", "off"))
            bt = str(status.get("bt", "off"))
            if any(value not in {"on", "off"} for value in (wifi, cloud, cell, bt)):
                raise SimulatorError("status connectivity values must be on or off")
            battery = int(status.get("battery", 80))
            if battery not in {100, 55, 30, 8}:
                raise SimulatorError("status battery must be one of 100, 55, 30, 8")
            charging = bool(status.get("charging", False))
            self.session.send(f"status {2 if wifi == 'on' else 0} {2 if cloud == 'on' else -1}")
            self.session.send(f"battery {battery} {1 if charging else 0}")
            with self.session.lock:
                self.session.status = {
                    "cloud": cloud, "cell": cell, "wifi": wifi, "bt": bt,
                    "battery": battery, "charging": charging,
                }
        elif action == "review":
            event = str(payload.get("event", "")).strip()
            if not event or len(event) > 160 or "\n" in event or "\r" in event:
                raise SimulatorError("review event must be a short single-line string")
            # Review-console state is deliberately kept at the host boundary. It records
            # panel actions without pretending that a firmware-only GSP scene supports a
            # second renderer or an HTML route implementation.
            with self.session.lock:
                self.session._record_host_event(f"review {event}")
            if event == "notification received":
                self.session.record_external_event("notification", event)
        else:
            raise SimulatorError(f"unsupported input action: {action}")
        return self.session.state()

    def log_message(self, format: str, *args) -> None:
        return


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--framework-root", type=Path, default=PROJECT_ROOT)
    parser.add_argument("--manifest", type=Path)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=49332)
    parser.add_argument("--project-root", type=Path, help="Product whose Gateway owns the live device")
    parser.add_argument("--mirror-gateway", help="ESP-Iris Gateway URL for optional device mirroring")
    parser.add_argument("--mirror-device", help="device ID for optional device mirroring")
    parser.add_argument("--mirror-fps", type=int, default=5)
    parser.add_argument("--check", action="store_true",
                        help="validate the framework manifest and pinned tools, then exit")
    args = parser.parse_args()
    try:
        manifest = framework_manifest(args.framework_root.resolve(), args.manifest)
        # Loading the session validates the pinned simulator and the runtime. A
        # check must not launch child processes, so only validate paths here.
        if args.check:
            tools_root = args.framework_root.resolve() / "tools"
            sys.path.insert(0, str(tools_root))
            import gsp_sim_run  # type: ignore
            _, simulator = gsp_sim_run.pinned_tools()
            print(json.dumps({"ok": True, "renderer": "esp-gsp", "simulator": str(simulator),
                              "runtime": manifest["runtime"], "bundle": manifest["bundle"]}, indent=2))
            return 0
        session = GspSession(args.framework_root, args.manifest)
    except (SimulatorError, OSError, json.JSONDecodeError) as exc:
        print(f"esp-gsp-pc-simulator: {exc}", file=sys.stderr)
        return 2

    Handler.session = session
    if not 1 <= args.mirror_fps <= 60:
        print("esp-gsp-pc-simulator: --mirror-fps must be between 1 and 60", file=sys.stderr)
        session.stop()
        return 2
    server = ThreadingHTTPServer((args.host, args.port), Handler)
    server.claw_preview = ClawPreview(args.framework_root.resolve(), session)
    server.mirror_binding = ProjectMirror(args.framework_root.resolve(),
        (args.project_root or args.framework_root).resolve(), args.mirror_gateway, args.mirror_device)
    server.mirror_gateway = args.mirror_gateway.rstrip("/") if args.mirror_gateway else None
    server.mirror_device = args.mirror_device
    server.mirror_fps = args.mirror_fps
    server.agent_token = os.environ.get("ESP_IRIS_AGENT_TOKEN")
    if not server.agent_token and os.environ.get("ESP_IRIS_AGENT_TOKEN_FILE"):
        try:
            server.agent_token = Path(os.environ["ESP_IRIS_AGENT_TOKEN_FILE"]).read_text(encoding="utf-8").strip()
        except OSError:
            server.agent_token = None
    print(f"ESP-GSP PC simulator: http://{args.host}:{args.port}", flush=True)

    # The simulator and the runtime run in sessions of their own, out of reach
    # of a signal to this process group: a termination stops them here.
    def _terminate(_signum, _frame):
        raise KeyboardInterrupt

    for signum in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(signum, _terminate)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
        session.stop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
