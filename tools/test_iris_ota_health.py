#!/usr/bin/env python3
"""Compile the actual OTA health hook against stateful ESP-IDF API fakes."""
from __future__ import annotations

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

from source_text import definitions, definition_in


PREAMBLE = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int esp_err_t;
enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NOT_FOUND=-2,
       ESP_ERR_INVALID_STATE=-3, ESP_ERR_NOT_SUPPORTED=-4 };
typedef enum { ESP_OTA_IMG_NEW=0, ESP_OTA_IMG_PENDING_VERIFY=1,
               ESP_OTA_IMG_VALID=2, ESP_OTA_IMG_INVALID=3,
               ESP_OTA_IMG_ABORTED=4, ESP_OTA_IMG_UNDEFINED=-1 } esp_ota_img_states_t;
/* ESP-IDF's upper bound is exclusive; 0x20 is the test-app subtype. */
enum { ESP_PARTITION_SUBTYPE_APP_OTA_0=0x10, ESP_PARTITION_SUBTYPE_APP_OTA_MAX=0x20 };
typedef struct { uint8_t subtype; uint32_t address; } esp_partition_t;
static esp_partition_t partition = { ESP_PARTITION_SUBTYPE_APP_OTA_0, 0x210000 };
static const esp_partition_t *running = &partition;
static esp_ota_img_states_t before = ESP_OTA_IMG_VALID, after = ESP_OTA_IMG_VALID;
static esp_err_t query_error, requery_error, mark_error;
static unsigned queries, marks, writes;
static unsigned sets, commits, closes, health_events;
static int metadata_fail_step = -1;
static esp_err_t metadata_error = ESP_FAIL;
static bool metadata_committed;
typedef int nvs_handle_t;
#define CONFIG_ESP_IRIS_NVS_PARTITION_NAME "sysmeta"
#define OTA_NVS_NAMESPACE "mosaico_ota"
#define NVS_READWRITE 1
#define CONFIG_ESP_IRIS_DATA_LINK 1
#define ESP_IRIS_EVENT_HEALTHY 7
typedef struct { bool started, healthy, hello_acked; } iris_runtime_t;
static iris_runtime_t g_iris = { true, false, true }, g_iris_data = { true, false, true };
#define ESP_RETURN_ON_ERROR(expr, tag, message) do { const esp_err_t err_ = (expr); if (err_ != ESP_OK) return err_; } while (0)
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGW(tag, format, operation, error) ((void)(operation))
static void schedule_event(iris_runtime_t *runtime, int event) {
    assert((runtime == &g_iris || runtime == &g_iris_data) && event == ESP_IRIS_EVENT_HEALTHY);
    ++health_events;
}
static const esp_partition_t *esp_ota_get_running_partition(void) { return running; }
static esp_err_t esp_ota_get_state_partition(const esp_partition_t *p, esp_ota_img_states_t *state) {
    assert(p == running && p != NULL);
    ++queries;
    *state = queries == 1 ? before : after;
    return queries == 1 ? query_error : requery_error;
}
static esp_err_t esp_ota_mark_app_valid_cancel_rollback(void) { ++marks; return mark_error; }
static esp_err_t nvs_open_from_partition(const char *part, const char *ns, int mode, nvs_handle_t *handle) {
    assert(strcmp(part, "sysmeta") == 0 && strcmp(ns, "mosaico_ota") == 0 && mode == NVS_READWRITE);
    ++writes;
    if (metadata_fail_step == 0) return metadata_error;
    *handle = 42;
    return ESP_OK;
}
static esp_err_t nvs_set_u32(nvs_handle_t handle, const char *key, uint32_t value) {
    assert(handle == 42);
    assert((strcmp(key, "last_good") == 0 && value == partition.address) ||
           (strcmp(key, "target") == 0 && value == 0));
    ++sets;
    return metadata_fail_step == (int)sets ? metadata_error : ESP_OK;
}
static esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value) {
    assert(handle == 42 && strcmp(key, "planned") == 0 && value == 0);
    ++sets;
    return metadata_fail_step == (int)sets ? metadata_error : ESP_OK;
}
static esp_err_t nvs_commit(nvs_handle_t handle) {
    assert(handle == 42);
    ++commits;
    if (metadata_fail_step == 4) return metadata_error;
    metadata_committed = true;
    return ESP_OK;
}
static void nvs_close(nvs_handle_t handle) { assert(handle == 42); ++closes; }
static void recovery_write_best_effort(uint32_t, uint32_t, bool, const char *) __attribute__((unused));
'''

HARNESS = r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    const int scenario = atoi(argv[1]);
    esp_err_t expected = ESP_OK;
    unsigned expected_queries=1, expected_marks=0, expected_writes=1;
    bool retry = false;
    switch (scenario) {
    case 0: break; /* Already VALID: no acceptance mutation. */
    case 1: before=ESP_OTA_IMG_PENDING_VERIFY; expected_queries=2; expected_marks=1; break;
    case 2: before=ESP_OTA_IMG_NEW; expected=ESP_ERR_INVALID_STATE; expected_writes=0; break;
    case 3: before=ESP_OTA_IMG_INVALID; expected=ESP_ERR_INVALID_STATE; expected_writes=0; break;
    case 4: before=ESP_OTA_IMG_ABORTED; expected=ESP_ERR_INVALID_STATE; expected_writes=0; break;
    case 5: before=ESP_OTA_IMG_UNDEFINED; expected=ESP_ERR_INVALID_STATE; expected_writes=0; break;
    case 6: before=(esp_ota_img_states_t)99; expected=ESP_ERR_INVALID_STATE; expected_writes=0; break;
    case 7: query_error=ESP_ERR_NOT_SUPPORTED; expected=ESP_ERR_INVALID_STATE; expected_writes=0; break;
    case 8: query_error=ESP_FAIL; expected=query_error; expected_writes=0; break;
    case 9: before=ESP_OTA_IMG_PENDING_VERIFY; mark_error=ESP_FAIL; expected=mark_error; expected_marks=1; expected_writes=0; break;
    case 10: before=ESP_OTA_IMG_PENDING_VERIFY; after=ESP_OTA_IMG_ABORTED; expected=ESP_ERR_INVALID_STATE; expected_queries=2; expected_marks=1; expected_writes=0; break;
    case 11: before=ESP_OTA_IMG_PENDING_VERIFY; requery_error=ESP_FAIL; expected=requery_error; expected_queries=2; expected_marks=1; expected_writes=0; break;
    case 12: running=NULL; expected=ESP_ERR_NOT_FOUND; expected_queries=0; expected_writes=0; break;
    case 13: partition.subtype=0; expected=ESP_ERR_INVALID_STATE; expected_queries=0; expected_writes=0; break;
    case 14: partition.subtype=0x20; expected=ESP_ERR_INVALID_STATE; expected_queries=0; expected_writes=0; break;
    case 15: before=ESP_OTA_IMG_PENDING_VERIFY; mark_error=ESP_ERR_NOT_SUPPORTED; expected=ESP_ERR_INVALID_STATE; expected_marks=1; expected_writes=0; break;
    case 16: before=ESP_OTA_IMG_PENDING_VERIFY; requery_error=ESP_ERR_NOT_SUPPORTED; expected=ESP_ERR_INVALID_STATE; expected_queries=2; expected_marks=1; expected_writes=0; break;
    case 17: partition.subtype=0x1f; break; /* Last valid OTA slot. */
    case 18: metadata_fail_step=0; expected=ESP_FAIL; break;
    case 19: metadata_fail_step=1; expected=ESP_FAIL; break;
    case 20: metadata_fail_step=2; expected=ESP_FAIL; break;
    case 21: metadata_fail_step=3; expected=ESP_FAIL; break;
    case 22: metadata_fail_step=4; expected=ESP_FAIL; break;
    case 23: before=ESP_OTA_IMG_PENDING_VERIFY; expected_queries=2; expected_marks=1;
             metadata_fail_step=4; expected=ESP_FAIL; retry=true; break;
    case 24: metadata_fail_step=0; metadata_error=ESP_ERR_NOT_SUPPORTED; expected=ESP_ERR_INVALID_STATE; break;
    default: abort();
    }
    const esp_err_t result = esp_iris_mark_healthy();
    assert(result == expected);
    /* Match the SDK wrapper's optional-hook rule: no rejected state may
     * return NOT_SUPPORTED, because that would still publish HEALTHY. */
    if (expected != ESP_OK) assert(result != ESP_ERR_NOT_SUPPORTED);
    assert(queries == expected_queries);
    assert(marks == expected_marks);
    assert(writes == expected_writes);
    assert(g_iris.healthy == (expected == ESP_OK));
    assert(health_events == (expected == ESP_OK ? 2U : 0U));
    assert(metadata_committed == (expected == ESP_OK));
    if (metadata_fail_step >= 0) {
        assert(sets == (metadata_fail_step > 3 ? 3U : (unsigned)metadata_fail_step));
        assert(commits == (metadata_fail_step == 4 ? 1U : 0U));
        assert(closes == (metadata_fail_step == 0 ? 0U : 1U));
    }
    if (retry) {
        /* Acceptance already made the image VALID. Metadata can retry
         * without re-accepting the image or reporting premature health. */
        metadata_fail_step = -1;
        before = ESP_OTA_IMG_VALID;
        assert(esp_iris_mark_healthy() == ESP_OK);
        assert(queries == 3 && marks == 1 && writes == 2);
        assert(commits == 2 && closes == 2 && metadata_committed);
        assert(g_iris.healthy && health_events == 2);
    }
    return 0;
}
'''


class IrisOtaHealthTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory(prefix="iris-health-host-")
        root = Path(cls.directory.name)
        source, cls.binary = root / "health.c", root / "health"
        # These definitions are read from production at test time, not copied.
        production = definitions(("is_ota_partition", "recovery_write", "recovery_write_best_effort", "required_ota_health_result", "esp_iris_platform_mark_healthy"), "mosaico_iris")
        sdk = Path(__file__).resolve().parents[1] / "third_party/esp-mosaico-utils/ESP-Iris/components/esp_iris/src/esp_iris.c"
        wrapper = definition_in(sdk.read_text(), "esp_iris_mark_healthy")
        source.write_text(PREAMBLE + production + wrapper + HARNESS, encoding="utf-8")
        result = subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Wextra", "-Werror", str(source), "-o", str(cls.binary)], capture_output=True, text=True)
        if result.returncode:
            raise AssertionError("actual OTA health function failed host compilation:\n" + result.stdout + result.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def run_scenarios(self, scenarios):
        for scenario in scenarios:
            with self.subTest(scenario=scenario):
                result = subprocess.run([str(self.binary), str(scenario)], capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_valid_and_pending_to_valid_are_the_only_healthy_paths(self):
        self.run_scenarios((0, 1, 17))

    def test_new_invalid_aborted_undefined_and_unknown_never_write_last_good(self):
        self.run_scenarios(range(2, 7))

    def test_query_mark_and_post_acceptance_failures_never_write_last_good(self):
        self.run_scenarios((*range(7, 12), 15, 16))

    def test_missing_and_non_ota_partitions_never_query_or_write(self):
        self.run_scenarios(range(12, 15))

    def test_nvs_open_set_commit_errors_suppress_health_and_valid_image_can_retry(self):
        self.run_scenarios(range(18, 25))


if __name__ == "__main__":
    unittest.main()
