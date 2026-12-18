"""Process-local metadata compatibility for ESP-Iris 0.2 CDC on macOS."""

from __future__ import annotations

import copy
import ctypes
import os
from pathlib import Path
import sys
import warnings


OPT_IN = "MOSAICO_IRIS_HOST_COMPAT_ROOT"
PACKAGE = Path(__file__).resolve().parent
INTERFACES = {1: "ESP-Iris 0.2 console", 3: "ESP-Iris 0.2 data"}


def is_iris_port(port) -> bool:
    product = getattr(port, "product", None) or ""
    return (getattr(port, "vid", None) == 0x303A and getattr(port, "pid", None) == 0x4002
            and ("ESP-Iris" in product or product == "ESP-Mosaico"))


def iokit_interface_numbers(devices: set[str]) -> dict[str, int | None]:
    """Read bInterfaceNumber from each serial client's actual IOKit ancestors.

    Apple Silicon exposes IOUSBHostInterface, which pyserial 3.5's interface
    scanner omits. Walk retained IOKit parents and release every acquired handle.
    This function only reads descriptors; it never opens a serial device.
    """
    from serial.tools import list_ports_osx as osx

    result = {}
    for service in osx.GetIOServicesByType("IOSerialBSDClient"):
        parents = []
        try:
            device = osx.get_string_property(service, "IOCalloutDevice")
            if device not in devices:
                continue
            node = service
            for _ in range(32):
                if osx.IOObjectGetClass(node) in (b"IOUSBHostInterface", b"IOUSBInterface"):
                    result[device] = osx.get_int_property(node, "bInterfaceNumber", osx.kCFNumberSInt16Type)
                    break
                parent = ctypes.c_void_p()
                status = osx.iokit.IORegistryEntryGetParentEntry(node, b"IOService", ctypes.byref(parent))
                if status != osx.KERN_SUCCESS or not parent.value:
                    break
                parents.append(parent)
                node = parent
        finally:
            for parent in reversed(parents):
                osx.iokit.IOObjectRelease(parent)
            osx.iokit.IOObjectRelease(service)
    return result


def adapt_ports(ports: list, lookup=iokit_interface_numbers) -> list:
    """Keep unrelated devices unchanged and omit ambiguous Iris metadata."""
    targets = {port.device for port in ports if is_iris_port(port)}
    if not targets:
        return ports
    try:
        numbers = lookup(targets)
    except Exception as error:
        warnings.warn(f"ESP-Iris descriptor lookup failed; ambiguous Iris ports hidden: {error}", RuntimeWarning)
        numbers = {}
    adapted = []
    for port in ports:
        if not is_iris_port(port):
            adapted.append(port)
            continue
        number = numbers.get(port.device)
        location = (getattr(port, "location", None) or "").split(":", 1)[0]
        if type(number) is not int or number not in INTERFACES or not location:
            warnings.warn(f"ESP-Iris port {port.device} has no verified CDC interface; hidden", RuntimeWarning)
            continue
        port = copy.copy(port)
        port.interface = INTERFACES[number]
        port.location = f"{location}:1.{number}"
        if hasattr(port, "apply_usb_info"):
            port.apply_usb_info()
        adapted.append(port)
    return adapted


def install() -> bool:
    """Install only inside an explicitly opted-in macOS launcher/child process."""
    if sys.platform != "darwin" or os.environ.get(OPT_IN) != str(PACKAGE):
        return False
    try:
        from serial.tools import list_ports
    except ImportError:
        return False  # The Gateway's selected Python may provide pyserial later.
    original = list_ports.comports
    if getattr(original, "_mosaico_iris_host_compat", False) is True:
        return True

    def comports(*args, **kwargs):
        return adapt_ports(list(original(*args, **kwargs)))

    comports._mosaico_iris_host_compat = True
    list_ports.comports = comports
    return True


def enable_launcher() -> None:
    """Opt this launcher and its inherited Gateway Python into the adapter."""
    if sys.platform != "darwin":
        return
    os.environ[OPT_IN] = str(PACKAGE)
    bootstrap = str(PACKAGE / "bootstrap")
    paths = [item for item in os.environ.get("PYTHONPATH", "").split(os.pathsep) if item]
    os.environ["PYTHONPATH"] = os.pathsep.join([bootstrap, *[item for item in paths if item != bootstrap]])
    install()
