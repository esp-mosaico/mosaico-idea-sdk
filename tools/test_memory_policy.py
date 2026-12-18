#!/usr/bin/env python3
"""Execute the PSRAM allocator and reaper failure paths with host fakes."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from report_memory import bss_heap_start_failures, overlapping_ranges, summarize_layout
from verify_sdkconfig import REQUIRED, WIFI_REMOTE_REQUIRED, verification_failures

ROOT = Path(__file__).resolve().parents[1]
HEAP_HEADER = '''#pragma once
#include <stdbool.h>
#include <stddef.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
void *heap_caps_malloc(size_t, unsigned);
void *heap_caps_realloc(void *, size_t, unsigned);
void heap_caps_free(void *);
bool heap_caps_check_integrity(unsigned, bool);
'''


class MemoryPolicyTests(unittest.TestCase):
    def test_bss_cannot_skip_a_page_while_startup_excludes_only_its_size(self):
        flags = {'CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY': '1',
                 'CONFIG_SPIRAM_XIP_FROM_PSRAM': '1', 'CONFIG_MMU_PAGE_SIZE': '65536'}
        symbols = {'_rodata_reserved_end': 0x50408c00,
                   '_instruction_reserved_end': 0x5023f680,
                   '_ext_ram_bss_start': 0x50410000}
        self.assertEqual(bss_heap_start_failures(flags, symbols), [])
        symbols['_ext_ram_bss_start'] += 65536
        self.assertTrue(bss_heap_start_failures(flags, symbols))

    def compile_run(self, headers, source):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name, content in headers.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(content)
            (root / 'test.c').write_text(source)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(root), '-I', str(ROOT / 'components/mosaico_task/include'),
                            str(root / 'test.c'), '-o', str(root / 'test')], check=True)
            subprocess.run([str(root / 'test')], check=True, timeout=10)

    def test_reaper_startup_failure_cleanup_and_idempotency(self):
        freertos = '''#pragma once
#include <stdint.h>
#include <stddef.h>
typedef uint32_t StackType_t;
typedef int StaticTask_t;
typedef int StaticQueue_t;
typedef void *TaskHandle_t;
typedef void *QueueHandle_t;
#define tskIDLE_PRIORITY 0
#define tskNO_AFFINITY -1
#define portMAX_DELAY 0xffffffff
#define pdTRUE 1
#define eSuspended 1
QueueHandle_t xQueueCreateStatic(unsigned, unsigned, uint8_t *, StaticQueue_t *);
TaskHandle_t xTaskCreateStaticPinnedToCore(void (*)(void *), const char *, unsigned,
    void *, unsigned, StackType_t *, StaticTask_t *, int);
void vQueueDelete(QueueHandle_t);
int xQueueReceive(QueueHandle_t, void *, unsigned);
int xQueueSend(QueueHandle_t, const void *, unsigned);
int eTaskGetState(TaskHandle_t);
void vTaskDeleteWithCaps(TaskHandle_t);
void vTaskDelay(unsigned);
void vTaskSuspend(TaskHandle_t);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
'''
        headers = {'esp_heap_caps.h': HEAP_HEADER,
                   'esp_err.h': '#pragma once\ntypedef int esp_err_t;\n#define ESP_OK 0\n#define ESP_FAIL -1\n#define ESP_ERR_NO_MEM 257\n',
                   'freertos/FreeRTOS.h': freertos}
        for name in ['idf_additions.h', 'queue.h', 'task.h']:
            headers['freertos/' + name] = '#include "FreeRTOS.h"\n'
        self.compile_run(headers, '''
#include <assert.h>
#include <stdlib.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
static int failure, allocations, tasks, queues;
void *heap_caps_malloc(size_t n, unsigned caps) {
    assert(caps == 3 && n == 3072); if (failure == 1) return NULL;
    allocations++; return malloc(n);
}
void heap_caps_free(void *p) { if (p) allocations--; free(p); }
QueueHandle_t xQueueCreateStatic(unsigned n, unsigned size, uint8_t *buf, StaticQueue_t *q) {
    assert(n == 16 && size == sizeof(TaskHandle_t) && buf);
    if (failure == 2) return NULL;
    queues++;
    return q;
}
TaskHandle_t xTaskCreateStaticPinnedToCore(void (*fn)(void *), const char *name,
    unsigned n, void *arg, unsigned priority, StackType_t *stack, StaticTask_t *tcb, int core) {
    assert(fn && name && n == 3072 && arg && priority == 1 && stack && core == -1);
    if (failure == 3) return NULL;
    tasks++;
    return tcb;
}
void vQueueDelete(QueueHandle_t q) { assert(q); queues--; }
int xQueueReceive(QueueHandle_t q, void *p, unsigned wait) { (void)q; (void)p; (void)wait; return 0; }
int xQueueSend(QueueHandle_t q, const void *p, unsigned wait) { (void)q; (void)p; (void)wait; return 1; }
int eTaskGetState(TaskHandle_t t) { (void)t; return eSuspended; }
void vTaskDeleteWithCaps(TaskHandle_t t) { (void)t; }
void vTaskSuspend(TaskHandle_t t) { (void)t; abort(); }
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return NULL; }
''' + f'#include "{ROOT}/components/mosaico_task/src/mosaico_task_reaper.c"\n' + '''
void vTaskDelay(unsigned ticks) {
    assert(ticks == 1); atomic_store(&s_reaper_state, REAPER_READY);
}
int main(void) {
    for (failure = 1; failure <= 3; failure++) {
        atomic_store(&s_reaper_state, REAPER_UNINITIALIZED);
        assert(mosaico_task_reaper_init() != ESP_OK);
        assert(allocations == 0 && tasks == 0 && queues == 0);
        assert(mosaico_task_reaper_init() == ESP_FAIL);
    }
    /* A second caller waits for initialization rather than allocating twice. */
    atomic_store(&s_reaper_state, REAPER_INITIALIZING);
    assert(mosaico_task_reaper_init() == ESP_OK && allocations == 0);
    atomic_store(&s_reaper_state, REAPER_UNINITIALIZED); failure = 0;
    assert(mosaico_task_reaper_init() == ESP_OK);
    assert(mosaico_task_reaper_init() == ESP_OK);
    assert(allocations == 1 && tasks == 1 && queues == 1);
    heap_caps_free(s_reaper_task_stack);
}
''')

    def test_report_does_not_count_psram_as_internal(self):
        result = summarize_layout([
            {'name': 'DIRAM', 'used': 30, 'parts': {'.text': {'size': 10}, '.bss': {'size': 20}}},
            {'name': 'External RAM', 'used': 1000, 'parts': {'.text': {'size': 1000}}}])
        self.assertEqual(result['internal_static_bytes'], 30)
        self.assertEqual(result['internal_code_bytes'], 10)

    def test_layout_detects_nested_overlap_but_not_adjacent_ranges(self):
        self.assertEqual(overlapping_ranges([
            {'name': 'bss', 'start': 10, 'end': 20}, {'name': 'heap', 'start': 20, 'end': 30}]), [])
        self.assertEqual(len(overlapping_ranges([
            {'name': 'a', 'start': 10, 'end': 30}, {'name': 'b', 'start': 11, 'end': 12},
            {'name': 'c', 'start': 20, 'end': 21}])), 2)

    def test_generated_config_rejects_stale_ipv6_and_a_jpeg_decoder(self):
        defines = dict(REQUIRED, **WIFI_REMOTE_REQUIRED)
        defines["CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MS"] = "512"
        defines.update(CONFIG_LWIP_IPV6='1', CONFIG_ESP_GSP_ENABLE_JPEG='1')
        failures = verification_failures(defines)
        self.assertTrue(any('CONFIG_LWIP_IPV6' in f for f in failures))
        self.assertTrue(any('CONFIG_ESP_GSP_ENABLE_JPEG' in f for f in failures))


if __name__ == '__main__':
    unittest.main()
