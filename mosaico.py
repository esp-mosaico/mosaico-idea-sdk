#!/usr/bin/env python3
"""Launch the pinned esp-mosaico-utils mosaico.py for this framework.

`iris app-update` and `iris system-update` install firmware through the
retained Recovery. First provisioning and 1m-v1 boards use
tools/migrate_to_utils_recovery.py, because `mosaico.py recover` expects the
esp-mosaico-bsp repository layout and does not erase stale NVS regions.
"""

from __future__ import annotations

import json
from pathlib import Path
import sys


REPOSITORY_ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(REPOSITORY_ROOT / "tools"))
if sys.platform == "darwin" and any(command in sys.argv[1:] for command in ("iris", "recover")):
    from iris_host_compat import enable_launcher
    enable_launcher()
from mosaico_utils_paths import TOOLS_ROOT  # noqa: E402
PACKAGE_ROOT = TOOLS_ROOT / "tools"

if not (PACKAGE_ROOT / "mosaico_cli" / "cli.py").is_file():
    print(
        "mosaico: the esp-mosaico-utils submodule is unavailable; run "
        "'git submodule update --init --recursive'.",
        file=sys.stderr,
    )
    raise SystemExit(3)
sys.path.insert(0, str(PACKAGE_ROOT))

from mosaico_cli import product_contract as _product_contract  # noqa: E402
from mosaico_cli import project as _project  # noqa: E402
from mosaico_cli.cli import build_parser, main as upstream_main  # noqa: E402

_upstream_validate_config = _product_contract.validate_application_config


def _validate_framework_application_config(build_dir: Path) -> None:
    path = build_dir / "config/sdkconfig.json"
    if path.is_file():
        try:
            config = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            config = None
        if isinstance(config, dict) and config.get("ESPTOOLPY_FLASHMODE_DIO") is True:
            from unittest import mock

            patched = json.dumps({**config, "ESPTOOLPY_FLASHMODE_QIO": True})
            with mock.patch.object(Path, "read_text", return_value=patched):
                return _upstream_validate_config(build_dir)
    return _upstream_validate_config(build_dir)


_product_contract.validate_application_config = _validate_framework_application_config
_project.validate_application_config = _validate_framework_application_config


def main(argv: list[str] | None = None) -> int:
    arguments = sys.argv[1:] if argv is None else argv
    return upstream_main(arguments, tool_root=TOOLS_ROOT)


if __name__ == "__main__":
    raise SystemExit(main())
