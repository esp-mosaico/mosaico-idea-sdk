"""Load this project's ESP-Iris metadata adapter only with its explicit opt-in."""

import importlib.util
import os
from pathlib import Path
import sys


package = Path(__file__).resolve().parents[1]
if sys.platform == "darwin" and os.environ.get("MOSAICO_IRIS_HOST_COMPAT_ROOT") == str(package):
    spec = importlib.util.spec_from_file_location("mosaico_iris_host_compat", package / "__init__.py")
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    module.install()
