#!/usr/bin/env python3
"""Metadata-only tests for the scoped macOS ESP-Iris dual-CDC adapter."""

from __future__ import annotations

import os
from pathlib import Path
import runpy
import sys
import types
import unittest
from unittest import mock

import iris_host_compat as compat


def port(device="/dev/cu.any", **changes):
    values = dict(device=device, vid=0x303A, pid=0x4002, product="ESP-Iris Mosaico Vibe Mode",
                  serial_number="same-device", location="1-1.2", interface=None)
    values.update(changes)
    return types.SimpleNamespace(**values)


def serial_modules(comports):
    serial = types.ModuleType("serial")
    tools = types.ModuleType("serial.tools")
    ports = types.ModuleType("serial.tools.list_ports")
    ports.comports = comports
    serial.tools, tools.list_ports = tools, ports
    return {"serial": serial, "serial.tools": tools, "serial.tools.list_ports": ports}, ports


class IrisHostCompatTests(unittest.TestCase):
    def test_framework_application_product_uses_the_same_iris_interface_mapping(self):
        control, data = port("/dev/cu.app1", product="ESP-Mosaico"), port("/dev/cu.app3", product="ESP-Mosaico")
        result = compat.adapt_ports([control, data], lambda _: {control.device: 1, data.device: 3})
        self.assertEqual([p.interface for p in result], [compat.INTERFACES[1], compat.INTERFACES[3]])
        self.assertFalse(compat.is_iris_port(port(product="ESP-Mosaico other")))
        self.assertFalse(compat.is_iris_port(port(product="ESP-Mosaico", pid=0x0020)))

    def test_iokit_walk_reads_host_interface_and_releases_handles(self):
        modules, _ = serial_modules(lambda: [])
        osx = types.ModuleType("serial.tools.list_ports_osx")
        osx.KERN_SUCCESS, osx.kCFNumberSInt16Type = 0, 2
        osx.GetIOServicesByType = mock.Mock(return_value=[10, 20])
        osx.get_string_property = lambda service, key: "/dev/cu.target" if service == 10 else "/dev/cu.unrelated"
        osx.IOObjectGetClass = lambda node: b"IOUSBHostInterface" if getattr(node, "value", node) == 11 else b"IOSerialBSDClient"
        osx.get_int_property = mock.Mock(return_value=3)
        def parent(node, plane, output):
            output._obj.value = 11
            return 0
        release = mock.Mock()
        osx.iokit = types.SimpleNamespace(IORegistryEntryGetParentEntry=parent, IOObjectRelease=release)
        modules["serial.tools"].list_ports_osx = osx
        modules["serial.tools.list_ports_osx"] = osx
        with mock.patch.dict(sys.modules, modules):
            self.assertEqual(compat.iokit_interface_numbers({"/dev/cu.target"}), {"/dev/cu.target": 3})
        self.assertEqual([getattr(call.args[0], "value", call.args[0]) for call in release.call_args_list], [11, 10, 20])
        self.assertEqual(osx.get_int_property.call_args.args[1:], ("bInterfaceNumber", 2))

    def test_roles_use_actual_interface_numbers_not_device_suffix(self):
        # Deliberately reversed suffixes: only IOKit metadata decides the role.
        control, data = port("/dev/cu.ends03"), port("/dev/cu.ends01")
        lookup = mock.Mock(return_value={control.device: 1, data.device: 3})
        result = compat.adapt_ports([control, data], lookup)
        self.assertEqual([p.interface for p in result], [compat.INTERFACES[1], compat.INTERFACES[3]])
        self.assertEqual([p.location for p in result], ["1-1.2:1.1", "1-1.2:1.3"])
        self.assertIsNone(control.interface)
        lookup.assert_called_once_with({control.device, data.device})

    def test_unrelated_ports_keep_the_same_objects(self):
        ports = [port(vid=0x1234), port(pid=0x0020), port(product="USB Serial"), port(product=None)]
        lookup = mock.Mock(side_effect=AssertionError("must not read IOKit"))
        self.assertIs(compat.adapt_ports(ports, lookup), ports)
        lookup.assert_not_called()

    def test_unknown_interface_missing_location_and_lookup_error_fail_closed(self):
        original = port()
        unrelated = port("other", pid=0x1001)
        for mapping in ({}, {original.device: 2}, {original.device: True}):
            with self.subTest(mapping=mapping), self.assertWarns(RuntimeWarning):
                self.assertEqual(compat.adapt_ports([original, unrelated], lambda _: mapping), [unrelated])
        with self.assertWarns(RuntimeWarning):
            self.assertEqual(compat.adapt_ports([port(location=None)], lambda _: {original.device: 1}), [])
        with self.assertWarns(RuntimeWarning):
            self.assertEqual(compat.adapt_ports([original], mock.Mock(side_effect=OSError("unavailable"))), [])

    def test_install_is_opt_in_platform_scoped_and_idempotent(self):
        original = mock.Mock(return_value=[])
        modules, ports = serial_modules(original)
        with mock.patch.dict(sys.modules, modules), mock.patch.dict(os.environ, {}, clear=True):
            with mock.patch.object(sys, "platform", "darwin"):
                self.assertFalse(compat.install())
                os.environ[compat.OPT_IN] = str(compat.PACKAGE)
                self.assertTrue(compat.install())
                wrapper = ports.comports
                self.assertTrue(compat.install())
                self.assertIs(wrapper, ports.comports)
                with mock.patch.object(compat, "adapt_ports", return_value=["adapted"]) as adapt:
                    self.assertEqual(ports.comports(include_links=True), ["adapted"])
                    original.assert_called_once_with(include_links=True)
                    adapt.assert_called_once_with([])
            ports.comports = original
            with mock.patch.object(sys, "platform", "linux"):
                self.assertFalse(compat.install())
                self.assertIs(ports.comports, original)

    def test_launcher_propagates_only_scoped_bootstrap_and_preserves_pythonpath(self):
        with mock.patch.object(sys, "platform", "darwin"), mock.patch.dict(os.environ, {"PYTHONPATH": "/existing"}, clear=True), mock.patch.object(compat, "install"):
            compat.enable_launcher()
            compat.enable_launcher()
            self.assertEqual(os.environ[compat.OPT_IN], str(compat.PACKAGE))
            self.assertEqual(os.environ["PYTHONPATH"].split(os.pathsep), [str(compat.PACKAGE / "bootstrap"), "/existing"])
        with mock.patch.object(sys, "platform", "linux"), mock.patch.dict(os.environ, {}, clear=True):
            compat.enable_launcher()
            self.assertNotIn(compat.OPT_IN, os.environ)
            self.assertNotIn("PYTHONPATH", os.environ)

    def test_child_bootstrap_requires_exact_opt_in(self):
        modules, ports = serial_modules(lambda: [])
        bootstrap = compat.PACKAGE / "bootstrap/sitecustomize.py"
        with mock.patch.object(sys, "platform", "darwin"), mock.patch.dict(sys.modules, modules):
            original = ports.comports
            with mock.patch.dict(os.environ, {compat.OPT_IN: "/another/project"}, clear=True):
                runpy.run_path(str(bootstrap))
            self.assertIs(ports.comports, original)
            with mock.patch.dict(os.environ, {compat.OPT_IN: str(compat.PACKAGE)}, clear=True):
                runpy.run_path(str(bootstrap))
            self.assertTrue(ports.comports._mosaico_iris_host_compat)

    def test_upstream_resolution_separates_control_and_data_endpoints(self):
        root = Path(__file__).resolve().parents[1]
        tools_dir = root / "third_party/esp-mosaico-utils/ESP-Iris/components/esp_iris/tools"
        values = compat.adapt_ports([port("/dev/cu.control"), port("/dev/cu.data")],
                                   lambda _: {"/dev/cu.control": 1, "/dev/cu.data": 3})
        modules, _ = serial_modules(lambda: values)
        with mock.patch.object(sys, "path", [str(tools_dir), *sys.path]), \
             mock.patch.dict(sys.modules, modules):
            from iris_gateway import discovery, usb_descriptors
            with mock.patch.object(usb_descriptors, "list_ports", modules["serial.tools.list_ports"]), \
                 mock.patch.object(usb_descriptors, "_mac_interfaces", lambda: {
                     p.device: {"interface": p.interface, "number": int(p.location.rsplit(".", 1)[1])}
                     for p in values}):
                console = discovery.resolve_usb_port("usb:location=1-1.2:1.1")
                data = discovery.resolve_usb_port("usb:location=1-1.2:1.3")
                self.assertEqual(console["link_role"], "control")
                self.assertEqual(data["link_role"], "data")
                self.assertEqual(discovery.resolve_usb_port("/dev/cu.control"), console)
                with self.assertRaisesRegex(OSError, "ambiguous"):
                    discovery.resolve_usb_port("usb:serial=same-device")


if __name__ == "__main__":
    unittest.main()
