#!/usr/bin/env python3
"""Run the vendored SDK's JSON-RPC engine and real board tools without hardware."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
TEST = ROOT / "sim/mcp_wire"
SDK = ROOT / "vendor/espressif__mcp-c-sdk"
BOARD = ROOT / "components/mosaico_board"
CJSON = ROOT / "managed_components/espressif__cjson/cJSON"


class McpWireTests(unittest.TestCase):
    def test_rules(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            (work / "sdkconfig.h").write_text("#define CONFIG_MOSAICO_AUTOMATIONS 1\n")
            exe = work / "rules"
            extra = ["-fsanitize=address,undefined"] if os.environ.get("MOSAICO_TEST_SANITIZE") else []
            subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-UNDEBUG", *extra,
                            "-Wall", "-Wextra", "-Werror", f"-I{work}", f"-I{BOARD / 'include'}",
                            f"-I{BOARD / 'private'}", BOARD / "src/board_rules.c", TEST / "rules.c",
                            "-o", exe], check=True)
            subprocess.run([exe], check=True, timeout=10)

    def test_jsonrpc(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            (work / "freertos").mkdir()
            for name in ("esp_err esp_heap_caps esp_log esp_app_desc esp_check esp_random esp_timer "
                         "freertos/idf_additions freertos/FreeRTOS freertos/semphr freertos/task "
                         "freertos/event_groups mosaico_task_reaper mosaico_board mosaico_runtime "
                         "mosaico_board_product sdkconfig board_internal board_voice_internal").split():
                (work / f"{name}.h").write_text('#include "host.h"\n')
            exe = work / "mcp"
            # The 32-bit device SDK stores an opaque pointer in a uint32_t.
            # Widen just that host handle so the real engine works on 64-bit hosts.
            manager = (SDK / "include/esp_mcp_mgr.h").read_text()
            (work / "esp_mcp_mgr.h").write_text(manager.replace(
                "typedef uint32_t esp_mcp_mgr_handle_t;", "typedef uintptr_t esp_mcp_mgr_handle_t;"))
            # Exercise the exact optional descriptors without starting camera or HTTP hardware.
            camera = (BOARD / "src/board_camera_mcp.c").read_text()
            search = (BOARD / "src/board_search_mcp.c").read_text()
            (work / "optional.c").write_text("""
#include "host.h"
#include "mosaico_board_mcp.h"
#include <stdatomic.h>
static atomic_bool present = true;
static esp_err_t photo(const esp_mcp_property_list_t *p, const esp_mcp_request_context_t *q,
                       esp_mcp_tool_result_t *r, void *c) {abort();}
static esp_err_t flash(const esp_mcp_property_list_t *p, esp_mcp_tool_result_t *r) {abort();}
static esp_err_t search(const esp_mcp_property_list_t *p, esp_mcp_tool_result_t *r) {abort();}
#define KEY_CAP 4
#define load_key(k) true
#define clear_key(k) ((void)0)
""" + camera[camera.index("esp_err_t board_camera_mcp_register("):].rsplit("#endif", 1)[0] +
                next(line for line in search.splitlines() if line.startswith("#define TOOL_NAME") and
                     "firecrawl" in line) + "\n" +
                search[search.index("esp_err_t board_search_mcp_register("):].split("#else", 1)[0])
            sources = sorted((SDK / "src").glob("esp_mcp_*.c"))
            sources += [CJSON / "cJSON.c", BOARD / "src/board_device_mcp.c",
                        BOARD / "src/board_schedule_mcp.c", BOARD / "src/board_mcp_test.c",
                        BOARD / "src/board_automation.c", BOARD / "src/board_rules.c",
                        ROOT / "examples/product_mcp/product_automation.c", work / "optional.c", TEST / "wire.c"]
            includes = [TEST, work, ROOT / "examples/product_mcp", CJSON, SDK / "include", SDK / "src/priv_include",
                        BOARD / "include", BOARD / "private", ROOT / "components/mosaico_core/include"]
            extra = ["-fsanitize=address,undefined"] if os.environ.get("MOSAICO_TEST_SANITIZE") else []
            compiler = [os.environ.get("CC", "cc"), "-std=gnu11", "-UNDEBUG", *extra,
                        *(f"-I{d}" for d in includes)]
            for limit in (1800, 8192):
                subprocess.run([*compiler, f"-DCONFIG_MCP_TOOLLIST_MAX_SIZE={limit}",
                                *sources, "-lm", "-o", exe], check=True)
                subprocess.run([exe], check=True, timeout=15)


if __name__ == "__main__":
    unittest.main()
