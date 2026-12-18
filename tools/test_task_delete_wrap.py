#!/usr/bin/env python3
"""Host and source contracts for the process-wide WithCaps delete wrapper."""

from __future__ import annotations

import subprocess
import tempfile
import textwrap
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
WRAPPER = ROOT / "components/mosaico_task/src/mosaico_task_delete_wrap.c"


class TaskDeleteWrapContracts(unittest.TestCase):
    def test_linker_wrap_is_declared_by_the_owning_component(self) -> None:
        cmake = (ROOT / "components/mosaico_task/CMakeLists.txt").read_text(
            encoding="utf-8"
        )
        self.assertIn('"src/mosaico_task_delete_wrap.c"', cmake)
        self.assertIn('"-Wl,--wrap=vTaskDeleteWithCaps"', cmake)

    def test_host_routes_only_self_delete_to_the_static_reaper(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "freertos").mkdir()
            (root / "esp_err.h").write_text(
                "typedef int esp_err_t;\n#define ESP_OK 0\n",
                encoding="utf-8",
            )
            (root / "freertos/FreeRTOS.h").write_text(
                "typedef void *TaskHandle_t;\n", encoding="utf-8"
            )
            (root / "freertos/idf_additions.h").write_text(
                '#include "freertos/FreeRTOS.h"\n', encoding="utf-8"
            )
            (root / "freertos/task.h").write_text(
                textwrap.dedent(
                    """
                    #include "freertos/FreeRTOS.h"
                    TaskHandle_t xTaskGetCurrentTaskHandle(void);
                    """
                ),
                encoding="utf-8",
            )
            harness = root / "harness.c"
            harness.write_text(
                textwrap.dedent(
                    """
                    #include <setjmp.h>
                    #include <stddef.h>
                    #include "mosaico_task_reaper.h"
                    #include "freertos/task.h"

                    void __wrap_vTaskDeleteWithCaps(TaskHandle_t task);

                    static jmp_buf escape;
                    static TaskHandle_t current;
                    static TaskHandle_t deleted;
                    static int init_calls;
                    static int reap_calls;

                    TaskHandle_t xTaskGetCurrentTaskHandle(void) { return current; }
                    esp_err_t mosaico_task_reaper_init(void) {
                        init_calls++;
                        return ESP_OK;
                    }
                    _Noreturn void mosaico_task_reap_current_with_caps(void) {
                        reap_calls++;
                        longjmp(escape, 1);
                    }
                    void __real_vTaskDeleteWithCaps(TaskHandle_t task) {
                        deleted = task;
                    }

                    static int expect_reaped(TaskHandle_t target) {
                        init_calls = 0;
                        reap_calls = 0;
                        deleted = NULL;
                        if (setjmp(escape) == 0) {
                            __wrap_vTaskDeleteWithCaps(target);
                            return 1;
                        }
                        return init_calls == 1 && reap_calls == 1 && deleted == NULL
                                   ? 0 : 2;
                    }

                    int main(void) {
                        current = (TaskHandle_t)0x1234;
                        if (expect_reaped(NULL) != 0) return 10;
                        if (expect_reaped(current) != 0) return 11;

                        init_calls = 0;
                        reap_calls = 0;
                        deleted = NULL;
                        TaskHandle_t owner_target = (TaskHandle_t)0x5678;
                        __wrap_vTaskDeleteWithCaps(owner_target);
                        if (deleted != owner_target || init_calls != 0 || reap_calls != 0) {
                            return 12;
                        }
                        return 0;
                    }
                    """
                ),
                encoding="utf-8",
            )
            executable = root / "task-delete-wrap-test"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-I",
                    str(root),
                    "-I",
                    str(ROOT / "components/mosaico_task/include"),
                    str(WRAPPER),
                    str(harness),
                    "-o",
                    str(executable),
                ],
                check=True,
            )
            subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    unittest.main()
