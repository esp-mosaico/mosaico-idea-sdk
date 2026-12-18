#!/usr/bin/env python3
"""Launch the framework's real ESP-GSP runtime in the interactive browser preview.

The default entry point serves the reviewed ESP-GSP PC control console from
``tools/gsp_pc_simulator``. It builds the same system scene and runtime used by
``gsp_runtime_run.py`` and keeps the simulator and runtime alive so the
console's 480×480 input reaches the same GSP event path as the device; the
console draws the simulator's live repaint stream.
Pass ``--native-preview`` (or one of the legacy mirror flags) to retain the
older visual-listen preview used for device mirroring.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import signal
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from select import select
from urllib.error import HTTPError, URLError
from urllib.parse import urlsplit
from urllib.request import Request, urlopen

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import gsp_sim_run as simrun  # noqa: E402


STARTUP_TIMEOUT = 60.0
DEFAULT_OUTPUT = Path(tempfile.gettempdir()) / "esp-mosaico-gsp-preview"
DEFAULT_MIRROR_FPS = 5


def discover_project_mirror(project=None) -> tuple[str, str] | None:
    from gsp_pc_simulator.mirror import discover_project_mirror as discover
    return discover(ROOT, (project or ROOT).resolve())


def _json_bytes(value: object) -> bytes:
    return json.dumps(value, separators=(",", ":")).encode("utf-8")


def _read_http_headers(sock: socket.socket) -> tuple[bytes, bytes]:
    data = bytearray()
    while b"\r\n\r\n" not in data:
        chunk = sock.recv(4096)
        if not chunk:
            raise OSError("upstream closed the WebSocket handshake")
        data.extend(chunk)
        if len(data) > 64 * 1024:
            raise OSError("WebSocket handshake headers are too large")
    marker = data.index(b"\r\n\r\n") + 4
    return bytes(data[:marker]), bytes(data[marker:])


def _upstream_websocket(gateway: str, path: str, agent_token: str | None = None) -> tuple[socket.socket, bytes]:
    target = urlsplit(gateway)
    if target.scheme not in ("http", "https") or not target.hostname:
        raise OSError("mirror Gateway must use an http or https URL")
    port = target.port or (443 if target.scheme == "https" else 80)
    upstream = socket.create_connection((target.hostname, port), timeout=8)
    if target.scheme == "https":
        import ssl

        upstream = ssl.create_default_context().wrap_socket(
            upstream, server_hostname=target.hostname
        )
    key = base64.b64encode(os.urandom(16)).decode("ascii")
    host = target.hostname if target.port is None else f"{target.hostname}:{target.port}"
    authorization = f"Authorization: Bearer {agent_token}\r\n" if agent_token else ""
    request = (
        f"GET {path} HTTP/1.1\r\n"
        f"Host: {host}\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        f"{authorization}"
        f"Sec-WebSocket-Key: {key}\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n"
    ).encode("ascii")
    upstream.sendall(request)
    headers, leftover = _read_http_headers(upstream)
    status_line = headers.split(b"\r\n", 1)[0]
    if not status_line.startswith(b"HTTP/1.1 101") and not status_line.startswith(b"HTTP/1.0 101"):
        upstream.close()
        raise OSError(f"mirror Gateway WebSocket rejected the connection: {status_line.decode(errors='replace')}")
    return upstream, leftover


class _MirrorPreviewServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, address: tuple[str, int], native_url: str,
                 gateway: str, device_id: str, fps: int):
        self.native_url = native_url
        self.gateway = gateway.rstrip("/")
        self.device_id = device_id
        self.fps = fps
        self.agent_token = os.environ.get("ESP_IRIS_AGENT_TOKEN")
        if not self.agent_token:
            token_file = os.environ.get("ESP_IRIS_AGENT_TOKEN_FILE")
            if token_file:
                try:
                    self.agent_token = Path(token_file).read_text(encoding="utf-8").strip()
                except OSError:
                    self.agent_token = None
        super().__init__(address, _MirrorPreviewHandler)

    def stop_device_stream(self) -> None:
        """Release the Gateway mirror if the preview exits before unload."""
        headers = {"Content-Type": "application/json", "Accept": "application/json"}
        if self.agent_token:
            headers["Authorization"] = f"Bearer {self.agent_token}"
        request = Request(
            f"{self.gateway}/v1/devices/{self.device_id}/mirror/stop",
            data=_json_bytes({"channel": "screen"}),
            method="POST",
            headers=headers,
        )
        try:
            with urlopen(request, timeout=3):
                pass
        except (OSError, URLError, HTTPError):
            pass


class _MirrorPreviewHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server: _MirrorPreviewServer

    def log_message(self, format: str, *args: object) -> None:
        # The runtime preview already owns stdout/stderr; request noise hides
        # simulator failures and is not useful during manual review.
        return

    def _write(self, status: int, content_type: str, body: bytes) -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        if self.path.split("?", 1)[0] == "/":
            self._write(HTTPStatus.OK, "text/html; charset=utf-8", mirror_html(
                self.server.native_url, self.server.device_id, self.server.fps
            ).encode("utf-8"))
            return
        if self.path.split("?", 1)[0] == "/mirror/ws":
            self._websocket_bridge()
            return
        self._write(HTTPStatus.NOT_FOUND, "text/plain; charset=utf-8", b"not found\n")

    def do_POST(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        path = self.path.split("?", 1)[0]
        if path not in ("/mirror/start", "/mirror/stop"):
            self._write(HTTPStatus.NOT_FOUND, "text/plain; charset=utf-8", b"not found\n")
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
            body = self.rfile.read(length) if length else b"{}"
            json.loads(body)
            upstream_path = f"/v1/devices/{self.server.device_id}/mirror/{path.rsplit('/', 1)[-1]}"
            headers = {"Content-Type": "application/json", "Accept": "application/json"}
            if self.server.agent_token:
                headers["Authorization"] = f"Bearer {self.server.agent_token}"
            request = Request(
                self.server.gateway + upstream_path,
                data=body,
                method="POST",
                headers=headers,
            )
            with urlopen(request, timeout=8) as response:
                payload = response.read()
                self._write(response.status, response.headers.get_content_type(), payload)
        except (ValueError, json.JSONDecodeError):
            self._write(HTTPStatus.BAD_REQUEST, "application/json", _json_bytes({"error": "invalid JSON"}))
        except HTTPError as exc:
            self._write(exc.code, "application/json", exc.read())
        except (OSError, URLError) as exc:
            self._write(HTTPStatus.BAD_GATEWAY, "application/json", _json_bytes({"error": str(exc)}))

    def _websocket_bridge(self) -> None:
        key = self.headers.get("Sec-WebSocket-Key")
        if not key or self.headers.get("Upgrade", "").lower() != "websocket":
            self._write(HTTPStatus.BAD_REQUEST, "text/plain; charset=utf-8", b"WebSocket upgrade required\n")
            return
        device = self.server.device_id
        path = f"/v1/devices/{device}/streams/screen"
        upstream = None
        try:
            upstream, initial = _upstream_websocket(
                self.server.gateway, path, self.server.agent_token
            )
            accept = base64.b64encode(hashlib.sha1(
                (key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")
            ).digest()).decode("ascii")
            self.connection.sendall((
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
            ).encode("ascii"))
            if initial:
                self.connection.sendall(initial)
            client = self.connection
            client.settimeout(None)
            upstream.settimeout(None)
            while True:
                readable, _, _ = select((client, upstream), (), (), 20)
                if not readable:
                    continue
                for source in readable:
                    data = source.recv(64 * 1024)
                    if not data:
                        return
                    target = upstream if source is client else client
                    target.sendall(data)
        except (OSError, ValueError):
            return
        finally:
            if upstream is not None:
                try:
                    upstream.close()
                except OSError:
                    pass


def mirror_html(native_url: str, device_id: str, fps: int) -> str:
    """Render a small same-origin shell for the native preview and device image."""
    config = json.dumps({"native": native_url, "device": device_id, "fps": fps})
    return r"""<!doctype html>
<html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP-Mosaico GSP preview</title>
<style>
  :root{color-scheme:dark;font:14px system-ui,sans-serif;background:#101216;color:#e8ebf0}
  body{margin:0;padding:18px;display:flex;gap:18px;flex-wrap:wrap;background:#101216}
  section{display:flex;flex-direction:column;gap:8px} h1{font-size:16px;margin:0 0 4px}
  .frame{width:min(480px,calc(100vw - 36px));aspect-ratio:1;background:#050609;border:1px solid #353a45;border-radius:12px;overflow:hidden}
  iframe{width:100%;height:100%;border:0} canvas{width:100%;height:100%;display:block;image-rendering:auto}
  #status{color:#9aa4b2;min-height:1.2em}.hint{color:#8c96a5;font-size:12px;max-width:480px}
</style>
<body><section><h1>ESP-GSP 模拟器</h1><div class="frame"><iframe id="sim" title="ESP-GSP simulator"></iframe></div><div class="hint">模拟器使用与设备相同的 GSP 场景和运行时。</div></section>
<section><h1>设备实时镜像</h1><div class="frame"><canvas id="screen" width="480" height="480"></canvas></div><div id="status">正在连接设备镜像…</div><div class="hint">镜像默认 5 FPS，仅在当前项目 Gateway 可达时启用；关闭此页会停止镜像。</div></section>
<script>
const cfg=__CONFIG__;
document.getElementById('sim').src=cfg.native;
const canvas=document.getElementById('screen'),ctx=canvas.getContext('2d'),status=document.getElementById('status');
let socket=null,description=null,currentUrl='';
function rawTile(d,data){const w=d.width||0,h=d.height||0,stride=d.stride||w*(d.format===1?2:3),bpp=d.format===1?2:d.format===2?3:0;if(!w||!h||!bpp||data.length!==stride*h)return;if(description&&(canvas.width!==description.width||canvas.height!==description.height)){canvas.width=description.width;canvas.height=description.height;}const p=ctx.createImageData(w,h),out=p.data;for(let y=0;y<h;y++)for(let x=0;x<w;x++){const s=y*stride+x*bpp,o=(y*w+x)*4;if(d.format===1){const v=data[s]|data[s+1]<<8,r=(v>>11)&31,g=(v>>5)&63,b=v&31;out[o]=(r<<3)|(r>>2);out[o+1]=(g<<2)|(g>>4);out[o+2]=(b<<3)|(b>>2);}else{out[o]=data[s];out[o+1]=data[s+1];out[o+2]=data[s+2];}out[o+3]=255;}ctx.putImageData(p,d.x||0,d.y||0);}
function encoded(d,data){const blob=URL.createObjectURL(new Blob([data],{type:d.format===3?'image/jpeg':'image/png'})),img=new Image();img.onload=()=>{canvas.width=d.width||img.width;canvas.height=d.height||img.height;ctx.drawImage(img,0,0);URL.revokeObjectURL(blob)};img.src=blob;}
function connect(){socket=new WebSocket('/mirror/ws');socket.binaryType='arraybuffer';socket.onopen=()=>status.textContent='设备镜像已连接 · '+cfg.device;socket.onclose=()=>status.textContent='设备镜像已断开';socket.onerror=()=>status.textContent='设备镜像连接失败';socket.onmessage=e=>{const b=new Uint8Array(e.data);if(b.length<4)return;const n=new DataView(b.buffer).getUint32(0,true);if(n>b.length-4)return;let m;try{m=JSON.parse(new TextDecoder().decode(b.slice(4,4+n)))}catch{return}const d=m.description;if(!d)return;const data=b.slice(4+n);if(d.format===1||d.format===2)rawTile(d,data);else if(d.format===3||d.format===4)encoded(d,data)};}
async function start(){try{const r=await fetch('/mirror/start',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({channel:'screen',fps:cfg.fps,description:{}})});const x=await r.json();if(!r.ok)throw new Error(x.error||'Gateway rejected mirror');description=x.mirror&&x.mirror.description; if(description){canvas.width=description.width||480;canvas.height=description.height||480}connect()}catch(e){status.textContent='设备镜像不可用 · '+e.message}}
window.addEventListener('beforeunload',()=>{if(socket)socket.close();navigator.sendBeacon('/mirror/stop',new Blob([JSON.stringify({channel:'screen'})],{type:'application/json'}));});start();
</script></body></html>""".replace("__CONFIG__", config)


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        probe.bind(("127.0.0.1", 0))
        return int(probe.getsockname()[1])


def stop(process: subprocess.Popen | None) -> None:
    if process is None or process.poll() is not None:
        return
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        return
    try:
        process.wait(timeout=6)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait()


def wait_ready(process: subprocess.Popen, ready: Path) -> dict:
    deadline = time.monotonic() + STARTUP_TIMEOUT
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"ESP-GSP simulator exited before ready ({process.returncode})")
        try:
            info = json.loads(ready.read_text(encoding="utf-8"))
        except (FileNotFoundError, json.JSONDecodeError):
            time.sleep(0.05)
            continue
        if (info.get("version") != 1 or info.get("bridge_version") != 1
                or info.get("pid") != process.pid
                or not isinstance(info.get("browser"), str)
                or not info["browser"].startswith("http://127.0.0.1:")
                or not isinstance(info.get("backend"), str)):
            raise RuntimeError(f"unexpected ESP-GSP simulator readiness record: {info}")
        return info
    raise RuntimeError("timed out waiting for the ESP-GSP browser preview")


def wait_backend(process: subprocess.Popen, events: Path) -> None:
    """Wait until the runtime driver has initialized the same scene as the device.

    The driver writes its startup marker to ``events.log``.  Its stdout/stderr is
    reserved for failures, so an empty runtime log is normal for a healthy run.
    """
    deadline = time.monotonic() + STARTUP_TIMEOUT
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"ESP-GSP runtime backend exited ({process.returncode})")
        try:
            text = events.read_text(encoding="utf-8", errors="replace")
        except FileNotFoundError:
            text = ""
        if "runtime started on the system scene" in text:
            return
        time.sleep(0.05)
    raise RuntimeError("timed out waiting for the ESP-GSP runtime backend")


def native_main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n", 1)[0])
    parser.add_argument("--product", type=Path, help="product directory or product.json for the composed scene")
    parser.add_argument("--build-dir", type=Path, default=simrun.DEFAULT_BUILD_DIR,
                        help="CMake build directory of sim/gsp")
    parser.add_argument("--out", type=Path, default=DEFAULT_OUTPUT,
                        help="runtime logs and captures directory")
    parser.add_argument("--fps", type=int, default=100,
                        help="simulation rate; 100 matches the device's 10 ms tick")
    parser.add_argument("--unprovisioned", action="store_true",
                        help="start the boot flow as an unprovisioned device")
    parser.add_argument("--mirror-device",
                        help="device ID to mirror in the browser shell; defaults to the first device owned by this project")
    parser.add_argument("--mirror-gateway",
                        help="ESP-Iris Gateway URL; defaults to this project's reachable Gateway")
    parser.add_argument("--mirror-fps", type=int, default=DEFAULT_MIRROR_FPS,
                        help="device mirror rate (1-60 FPS, default: 1)")
    parser.add_argument("--no-device-mirror", action="store_true",
                        help="always open the native simulator URL without device mirroring")
    args = parser.parse_args()
    if args.fps <= 0:
        parser.error("--fps must be positive")
    if not 1 <= args.mirror_fps <= 60:
        parser.error("--mirror-fps must be between 1 and 60")

    args.out = args.out.expanduser().resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="esp-mosaico-gsp-preview-"))
    ready = work / "ready.json"
    api = work / "api.sock"
    script = work / "preview.script"
    script.write_text(
        f"boot {0 if args.unprovisioned else 1}\n"
        "wait 86400000\n",
        encoding="utf-8",
    )
    sim = backend = None
    mirror_server = None
    mirror_thread = None
    try:
        _, simulator_binary = simrun.pinned_tools()
        component = simrun.package_dir()
        built = simrun.build(args.build_dir, component, os.cpu_count() or 4, args.product)
        sim_log = args.out / "simulator.log"
        backend_log = args.out / "runtime.log"
        # Match tools/gsp_runtime_run.py's launch order and options.  The
        # simulator must keep advancing while the native runtime connects; the
        # runtime itself reports readiness in events.log after that handshake.
        sim_command = [
            str(simulator_binary), "--bundle", built["bundle"], "--frames", "0",
            "--fps", str(args.fps), "--fail-on-error",
            "--api-listen", "unix://api.sock",
            "--backend-listen", f"tcp://127.0.0.1:{free_port()}",
            "--visual-listen", f"127.0.0.1:{free_port()}",
            "--ready-file", "ready.json",
        ]
        with sim_log.open("w", encoding="utf-8") as stream:
            sim = subprocess.Popen(sim_command, cwd=work, stdin=subprocess.DEVNULL,
                                   stdout=subprocess.DEVNULL, stderr=stream,
                                   start_new_session=True)
        info = wait_ready(sim, ready)
        backend_command = [built["runtime"], "--endpoint", info["backend"],
                           "--api", "api.sock", str(script), str(args.out)]
        with backend_log.open("w", encoding="utf-8") as stream:
            backend = subprocess.Popen(backend_command, cwd=work,
                                       stdout=stream, stderr=subprocess.STDOUT,
                                       start_new_session=True)
        wait_backend(backend, args.out / "events.log")
        mirror_target = None
        if not args.no_device_mirror:
            discovered = discover_project_mirror(args.product)
            gateway = args.mirror_gateway or (discovered[0] if discovered else None)
            device_id = args.mirror_device or (discovered[1] if discovered else None)
            if gateway and device_id:
                mirror_target = (gateway.rstrip("/"), str(device_id))
        if mirror_target:
            mirror_server = _MirrorPreviewServer(
                ("127.0.0.1", 0), info["browser"], mirror_target[0],
                mirror_target[1], args.mirror_fps
            )
            mirror_thread = threading.Thread(
                target=mirror_server.serve_forever,
                name="esp-mosaico-device-mirror",
                daemon=True,
            )
            mirror_thread.start()
            browser_url = f"http://127.0.0.1:{mirror_server.server_port}/"
        else:
            browser_url = info["browser"]
        preview = {
            "url": browser_url,
            "native_url": info["browser"],
            "simulator": str(simulator_binary),
            "runtime": built["runtime"],
            "bundle": built["bundle"],
            "pid": {"simulator": sim.pid, "runtime": backend.pid},
        }
        if mirror_target:
            preview["mirror"] = {
                "gateway": mirror_target[0],
                "device_id": mirror_target[1],
                "fps": args.mirror_fps,
            }
        (args.out / "preview.json").write_text(json.dumps(preview, indent=2) + "\n",
                                                encoding="utf-8")
        if mirror_target:
            print(f"ESP-GSP preview + device mirror: {browser_url}", flush=True)
            print(f"Device mirror: {mirror_target[1]} at {args.mirror_fps} FPS", flush=True)
        else:
            print(f"ESP-GSP preview: {browser_url}", flush=True)
            if not args.no_device_mirror:
                print("No reachable device owned by this project; native preview remains active.", flush=True)
        print("The browser preview is the native system scene; stop with Ctrl-C.", flush=True)
        while backend.poll() is None and sim.poll() is None:
            time.sleep(0.25)
        if sim.poll() is not None:
            raise RuntimeError(f"ESP-GSP simulator exited ({sim.returncode}); see {sim_log}")
        return backend.returncode or 0
    except KeyboardInterrupt:
        return 130
    except (OSError, RuntimeError, simrun.Skip, simrun.RunError) as exc:
        print(f"gsp_runtime_preview: {exc}", file=sys.stderr)
        return simrun.SKIP if isinstance(exc, simrun.Skip) else 1
    finally:
        if mirror_server is not None:
            mirror_server.stop_device_stream()
            mirror_server.shutdown()
            mirror_server.server_close()
        if mirror_thread is not None:
            mirror_thread.join(timeout=2)
        stop(backend)
        stop(sim)
        try:
            api.unlink(missing_ok=True)
        except OSError:
            pass
        shutil.rmtree(work, ignore_errors=True)


def optimized_main() -> int:
    """Build the framework scene and serve the reviewed PC control console."""
    parser = argparse.ArgumentParser(
        description="Launch the optimized ESP-GSP PC review console."
    )
    parser.add_argument("--product", type=Path, help="product directory or product.json for the composed scene")
    parser.add_argument("--build-dir", type=Path, default=simrun.DEFAULT_BUILD_DIR,
                        help="CMake build directory of sim/gsp")
    parser.add_argument("--port", type=int, default=49332,
                        help="localhost port for the review console")
    parser.add_argument("--mirror-device", help="device ID for the optional live device display")
    parser.add_argument("--mirror-gateway", help="ESP-Iris Gateway URL for the optional live device display")
    parser.add_argument("--mirror-fps", type=int, default=5, help="device mirror rate (1-60 FPS)")
    parser.add_argument("--jobs", type=int, default=min(os.cpu_count() or 1, 8),
                        help="parallel build jobs")
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error("--port must be between 1 and 65535")
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if not 1 <= args.mirror_fps <= 60:
        parser.error("--mirror-fps must be between 1 and 60")

    try:
        _, simulator_binary = simrun.pinned_tools()
        component = simrun.package_dir()
        built = simrun.build(args.build_dir, component, args.jobs, args.product)
        manifest = args.build_dir.resolve() / "mosaico_gsp_backend-Release.json"
        if not manifest.is_file():
            raise RuntimeError(f"missing GSP backend manifest: {manifest}")
        host = ROOT / "tools" / "gsp_pc_simulator" / "serve.py"
        command = [sys.executable, str(host), "--framework-root", str(ROOT),
                   "--manifest", str(manifest), "--port", str(args.port),
                   "--project-root", str((args.product or ROOT).resolve()),
                   "--mirror-fps", str(args.mirror_fps)]
        if args.mirror_gateway and args.mirror_device:
            command += ["--mirror-gateway", args.mirror_gateway,
                        "--mirror-device", args.mirror_device]
        print(f"ESP-GSP optimized simulator: http://127.0.0.1:{args.port}", flush=True)
        print(f"GSP simulator: {simulator_binary}", flush=True)
        print(f"GSP runtime: {built['runtime']}", flush=True)
        process = None
        try:
            process = subprocess.Popen(command, cwd=ROOT, start_new_session=True)
            return process.wait()
        except KeyboardInterrupt:
            return 130
        finally:
            # The child owns the simulator/runtime process group. Always reap
            # that group when the launcher is interrupted or fails.
            stop(process)
    except (OSError, RuntimeError, simrun.Skip, simrun.RunError) as exc:
        print(f"gsp_runtime_preview: {exc}", file=sys.stderr)
        return simrun.SKIP if isinstance(exc, simrun.Skip) else 1


def main() -> int:
    # Keep the old native visual-listen preview available for device mirroring
    # and explicit legacy workflows while making the optimized console the
    # default entry point.
    legacy_flags = {"--unprovisioned", "--no-device-mirror", "--out", "--fps"}
    if "--native-preview" in sys.argv[1:] or any(flag in sys.argv[1:] for flag in legacy_flags):
        if "--native-preview" in sys.argv[1:]:
            sys.argv[1:] = [arg for arg in sys.argv[1:] if arg != "--native-preview"]
        return native_main()
    return optimized_main()


if __name__ == "__main__":
    raise SystemExit(main())
