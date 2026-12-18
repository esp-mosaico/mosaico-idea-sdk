#!/usr/bin/env python3
"""Compile real public consumers, negative injection calls and namespaced core."""

from __future__ import annotations

import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

import check_core_symbols

ROOT = Path(__file__).resolve().parents[1]
CORE = ROOT / "components/mosaico_core"
PUBLIC = CORE / "include"
PRIVATE = CORE / "private"
BOARD = PRIVATE / "board"


class ProductRuntimeBoundary(unittest.TestCase):
    def setUp(self):
        self.cc = shutil.which("cc")
        self.cxx = shutil.which("c++")
        if not self.cc or not self.cxx:
            self.skipTest("native C and C++ compilers are required")

    def compile(self, text: str, *, private=False, cpp=False):
        command = [self.cxx if cpp else self.cc, "-x", "c++" if cpp else "c",
                   "-std=c++17" if cpp else "-std=c11", "-Werror", "-fsyntax-only",
                   "-I", str(PUBLIC), "-I", str(ROOT / "sim/gsp_entry_test")]
        if private:
            command += ["-I", str(BOARD)]
        return subprocess.run(command + ["-"], input=text, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def test_product_queries_settings_and_scene_accessor_compile_c_and_cpp(self):
        source = '''#include "mosaico_runtime.h"
#include "mosaico_product_scene.h"
int main(void) {
    const mosaico_state_t *state = mosaico_rt_state();
    mosaico_rt_toast("ready");
    (void)mosaico_rt_navigate(state->mode, 0);
    (void)mosaico_rt_set_brightness(50);
    (void)mosaico_rt_set_volume(20);
    (void)mosaico_rt_product_voice_toggle();
    (void)mosaico_gsp_product_ui();
    return 0;
}
'''
        for cpp in (False, True):
            with self.subTest(cpp=cpp):
                result = self.compile(source, cpp=cpp)
                self.assertEqual(0, result.returncode, result.stderr)

    def test_all_board_injections_and_hardware_hooks_are_absent_from_product_headers(self):
        board = (BOARD / "mosaico_runtime_board.h").read_text()
        hardware = (BOARD / "mosaico_runtime_hw.h").read_text()
        names = sorted(set(re.findall(r"\b(mosaico_(?:rt|hw)_\w+)\s*\(",
                                      re.sub(r"/\*.*?\*/", "", board + hardware, flags=re.S))))
        self.assertGreater(len(names), 40)
        for name in names:
            with self.subTest(symbol=name):
                result = self.compile('#include "mosaico_runtime.h"\nint main(void) { (void)&' + name + '; return 0; }')
                self.assertNotEqual(0, result.returncode, f"product unexpectedly sees {name}")
                self.assertIn(name, result.stderr)
        public = "\n".join(path.read_text() for path in PUBLIC.glob("*.h"))
        self.assertNotIn("mosaico_runtime_namespace.h", public)
        self.assertNotIn("mosaico_runtime_board.h", public)
        self.assertNotIn("mosaico_runtime_hw.h", public)

    def test_private_startup_header_is_not_on_product_include_path(self):
        result = self.compile('#include "mosaico_gsp_ui.h"\n')
        self.assertNotEqual(0, result.returncode)
        self.assertIn("mosaico_gsp_ui.h", result.stderr)
        private = self.compile('''#include "mosaico_runtime_board.h"
#include "mosaico_runtime_hw.h"
#include "mosaico_gsp_ui.h"
int main(void) {
    (void)&mosaico_rt_tick;
    (void)&mosaico_rt_touch;
    (void)&mosaico_rt_key;
    (void)&mosaico_rt_boot_begin;
    (void)&mosaico_hw_set_backlight;
    (void)&mosaico_gsp_runtime_start;
    return 0;
}
''', private=True)
        self.assertEqual(0, private.returncode, private.stderr)

    def test_actual_runtime_object_exports_only_prefixed_symbols(self):
        if not shutil.which("nm"):
            self.skipTest("nm is required")
        with tempfile.TemporaryDirectory() as directory:
            obj = Path(directory) / "mosaico_runtime.o"
            command = [self.cc, "-std=c11", "-Werror", "-c", str(CORE / "src/mosaico_runtime.c"),
                       "-I", str(PUBLIC), "-I", str(PRIVATE), "-I", str(BOARD),
                       "-I", str(ROOT / "components/mosaico_fonts/include"), "-o", str(obj)]
            result = subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self.assertEqual(0, result.returncode, result.stderr)
            symbols = subprocess.run(["nm", "-gU", str(obj)], text=True,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self.assertEqual(0, symbols.returncode, symbols.stderr)
            errors, count = check_core_symbols.inspect(symbols.stdout)
            self.assertGreater(count, 10)
            self.assertEqual([], errors)
            self.assertIn("mosaico_private_runtime_state", symbols.stdout)
            self.assertIn("mosaico_private_clock_guard", symbols.stdout)

    def test_nm_guard_rejects_unprefixed_and_ignores_upstream_adapter_objects(self):
        errors, count = check_core_symbols.inspect('''mosaico_runtime.c.obj:
00000000 B R
00000000 T runtime_now
00000000 T mosaico_rt_state
esp_gsp_project_config.c.obj:
00000000 T esp_gsp_project_config
''')
        self.assertEqual(3, count)
        self.assertEqual(2, len(errors))


if __name__ == "__main__":
    unittest.main()
