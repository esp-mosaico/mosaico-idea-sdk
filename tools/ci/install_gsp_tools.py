#!/usr/bin/env python3
"""Install exactly the signed GSP tools in the committed lock and verify hashes."""

from __future__ import annotations

import importlib.metadata
import json
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import check_gsp_tools  # noqa: E402


def main() -> int:
    lock = json.loads(check_gsp_tools.DEFAULT_LOCK.read_text(encoding="utf-8"))
    manager = lock["manager"]
    installed = importlib.metadata.version(manager["package"])
    if installed != manager["version"]:
        raise RuntimeError(f"GSP manager {installed}; expected {manager['version']}")
    for product, entry in sorted(lock["tools"].items()):
        if check_gsp_tools.host_id() not in entry["hosts"]:
            raise RuntimeError(f"no {product} pin for {check_gsp_tools.host_id()}")
        subprocess.run([sys.executable, "-m", "gsp.manager", "install", entry["version"],
                        product], check=True)
    return check_gsp_tools.main([])


if __name__ == "__main__":
    raise SystemExit(main())
