"""Resolve only the selected project's Gateway; refresh after USB/session changes."""
import json
from pathlib import Path
import subprocess
import sys
import threading
import time


def discover_project_mirror(framework: Path, project: Path):
    try:
        result = subprocess.run(
            [sys.executable, str(framework / 'mosaico.py'), '--workspace', str(framework),
             '--json', 'iris', 'status', '--project', str(project)],
            cwd=framework, capture_output=True, text=True, timeout=3)
        if result.returncode:
            return None
        status = json.loads(result.stdout)
    except (OSError, subprocess.SubprocessError, ValueError):
        return None
    if not status.get('reachable'):
        return None
    session = status.get('session') or {}
    if Path(session.get('project_path', '')).resolve() != project.resolve():
        return None
    devices = set(status.get('device_ids') or [])
    if not devices:
        devices = {claim['device_id'] for claim in status.get('claims', [])
                   if claim.get('device_id') and claim.get('resource', '').startswith('device:')}
    gateway = session.get('url')
    if not isinstance(gateway, str) or not gateway or len(devices) != 1:
        return None
    return gateway.rstrip('/'), devices.pop()


class ProjectMirror:
    def __init__(self, framework, project, gateway=None, device=None):
        self.framework, self.project = Path(framework), Path(project)
        self.explicit = (gateway.rstrip('/'), device) if gateway and device else None
        self.value, self.checked = None, float('-inf')
        self.lock = threading.Lock()

    def resolve(self):
        if self.explicit:
            return self.explicit
        with self.lock:
            now = time.monotonic()
            if now - self.checked >= 2:
                self.value = discover_project_mirror(self.framework, self.project)
                self.checked = now
            return self.value


def device_online(status):
    # Gateway v2 can leave present=False for an active, busy mirror session.
    # stale/connected are transport liveness; USB discovery is only one signal.
    return (not status.get('stale', False)
            and status.get('connected') is not False
            and (status.get('connected') is True or status.get('present') is True
                 or status.get('state') in ('idle', 'busy')))
