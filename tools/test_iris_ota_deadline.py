#!/usr/bin/env python3
"""Compile the actual deadline and retained boot-intent paths against stateful fakes."""
from __future__ import annotations

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

from mosaico_utils_paths import RECOVERY_BOOT_COMPONENT_REL, RECOVERY_CONTRACT_HEADER
from source_text import definitions, definition_in


PREAMBLE = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int esp_err_t;
enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NOT_FOUND=-2,
       ESP_ERR_INVALID_STATE=-3, ESP_ERR_NO_MEM=-4, ESP_ERR_TIMEOUT=-5,
       ESP_ERR_NVS_NOT_FOUND=-6, ESP_ERR_INVALID_ARG=-7, ESP_ERR_INVALID_SIZE=-8 };
typedef enum { ESP_OTA_IMG_NEW=0, ESP_OTA_IMG_PENDING_VERIFY=1,
               ESP_OTA_IMG_VALID=2, ESP_OTA_IMG_INVALID=3,
               ESP_OTA_IMG_ABORTED=4, ESP_OTA_IMG_UNDEFINED=-1 } esp_ota_img_states_t;
enum { ESP_PARTITION_TYPE_APP=0, ESP_PARTITION_SUBTYPE_APP_OTA_0=0x10,
       ESP_PARTITION_SUBTYPE_APP_OTA_MAX=0x20, ESP_PARTITION_SUBTYPE_APP_TEST=0x20 };
typedef struct { uint8_t type, subtype; uint32_t address, size; } esp_partition_t;
typedef struct { uint32_t offset, size; } esp_partition_pos_t;
typedef struct { uint32_t unused; } esp_image_metadata_t;
typedef struct { size_t payload_size; } esp_iris_rpc_request_t;
typedef int nvs_handle_t;
typedef void *SemaphoreHandle_t;
#define ESP_IMAGE_VERIFY 1
#define NVS_READWRITE 1
#define pdTRUE 1
#define pdPASS 1
#define portMAX_DELAY 0xffffffffU
#define ENTER_RECOVERY_TASK_STACK 6144
#define CONFIG_MOSAICO_IRIS_ACCEPT_DEADLINE_S 90
#define CONFIG_ESP_IRIS_NVS_PARTITION_NAME "sysmeta"
#define OTA_NVS_NAMESPACE "iris_ota_demo"
#define ESP_RETURN_ON_ERROR(expr, tag, message) do { esp_err_t err_=(expr); if (err_ != ESP_OK) return err_; } while (0)
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
static esp_partition_t app={0,0x10,0x210000,0x700000};
static esp_partition_t recovery={0,0x20,0x20000,0x1c0000};
static const esp_partition_t *running=&app;
static esp_ota_img_states_t state=ESP_OTA_IMG_PENDING_VERIFY;
static unsigned queries, init_calls, opens, closes, commits, creates, deleted;
static unsigned image_verifies, restarts, healthy_marks;
static uint32_t last_good=0x210000, target=0x210000;
static uint32_t boot_intent;
static bool planned, planned_committed, intent_committed, locked;
static bool mutex_missing, take_fails, create_fails, query_fails;
static int fail_stage;
static void (*queued_task)(void *);
static const esp_partition_t *esp_ota_get_running_partition(void) { return running; }
static esp_err_t esp_ota_get_state_partition(const esp_partition_t *p, esp_ota_img_states_t *out) {
    assert(p == &app && p == running); ++queries; *out=state;
    return query_fails ? ESP_FAIL : ESP_OK;
}
static SemaphoreHandle_t operation_mutex(void) { return mutex_missing ? NULL : (void *)1; }
static int xSemaphoreTake(SemaphoreHandle_t mutex, uint32_t wait) {
    assert(mutex == (void *)1 && wait == portMAX_DELAY && !locked);
    if (take_fails) return 0;
    locked=true; return pdTRUE;
}
static int xSemaphoreGive(SemaphoreHandle_t mutex) {
    assert(mutex == (void *)1 && locked); locked=false; return pdTRUE;
}
static int xTaskCreate(void (*task)(void *), const char *name, unsigned stack,
                       void *arg, unsigned priority, void *handle) {
    assert(!locked && !strcmp(name,"iris_deadline") && stack >= 6144);
    assert(arg == NULL && priority == 5 && handle == NULL);
    ++creates; if (create_fails) return 0;
    queued_task=task; return pdPASS;
}
static void vTaskDelete(void *handle) { assert(handle == NULL && !locked); ++deleted; }
static void esp_restart(void) {
    assert(locked && planned_committed && intent_committed);
    assert(state == ESP_OTA_IMG_PENDING_VERIFY && healthy_marks == 0);
    ++restarts;
}
static esp_err_t esp_iris_mark_healthy(void) {
    assert(locked); ++healthy_marks; state=ESP_OTA_IMG_VALID; return ESP_OK;
}
static const char *esp_err_to_name(esp_err_t err) __attribute__((unused));
static const char *esp_err_to_name(esp_err_t err) { (void)err; return "fake"; }
static esp_err_t nvs_flash_init_partition(const char *part) {
    assert(locked && !strcmp(part,"sysmeta")); ++init_calls;
    return (init_calls == 1 && fail_stage == 1) ||
           (init_calls == 2 && fail_stage == 10) ? ESP_FAIL : ESP_OK;
}
static esp_err_t nvs_open_from_partition(const char *part, const char *ns,
                                        int mode, nvs_handle_t *handle) {
    assert(locked && !strcmp(part,"sysmeta") && mode == NVS_READWRITE); ++opens;
    const bool boot=!strcmp(ns,"mosaico_boot_v2");
    assert(boot || !strcmp(ns,"iris_ota_demo"));
    if (boot) assert(planned_committed && image_verifies == 1);
    if ((!boot && fail_stage == 2) || (boot && fail_stage == 11)) return ESP_FAIL;
    *handle=boot ? 2 : 1; return ESP_OK;
}
static esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value) {
    assert(handle == 1 && !strcmp(key,"planned") && value == 1);
    if (fail_stage == 3) return ESP_FAIL;
    planned=true; return ESP_OK;
}
static esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t *value) {
    assert(handle == 2 && !strcmp(key,"intent"));
    if (fail_stage == 12) return ESP_FAIL;
    *value=0; return ESP_ERR_NVS_NOT_FOUND;
}
static esp_err_t nvs_set_u32(nvs_handle_t handle, const char *key, uint32_t value) {
    /* No deadline write may replace last_good or target. */
    assert(handle == 2 && !strcmp(key,"intent") && value == 0x02000001);
    if (fail_stage == 13) return ESP_FAIL;
    boot_intent=value; return ESP_OK;
}
static esp_err_t nvs_commit(nvs_handle_t handle) {
    ++commits;
    if ((handle == 1 && fail_stage == 4) || (handle == 2 && fail_stage == 14)) return ESP_FAIL;
    if (handle == 1) { assert(planned); planned_committed=true; }
    else { assert(handle == 2 && boot_intent == 0x02000001); intent_committed=true; }
    return ESP_OK;
}
static void nvs_close(nvs_handle_t handle) { assert(handle == 1 || handle == 2); ++closes; }
static const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label) {
    assert(type == ESP_PARTITION_TYPE_APP && subtype == ESP_PARTITION_SUBTYPE_APP_TEST);
    assert(!strcmp(label,"vibe_mode"));
    if (fail_stage == 5 || fail_stage == 8) return NULL;
    return &recovery;
}
static esp_err_t esp_image_verify(int mode, const esp_partition_pos_t *position,
                                  esp_image_metadata_t *metadata) {
    assert(locked && mode == ESP_IMAGE_VERIFY && metadata != NULL);
    assert(position->offset == 0x20000 && position->size == 0x1c0000);
    assert(planned_committed && !intent_committed); ++image_verifies;
    return fail_stage == 9 ? ESP_FAIL : ESP_OK;
}
'''

HARNESS = r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    const int scenario=atoi(argv[1]);
    if (scenario >= 1 && scenario <= 14) fail_stage=scenario;
    if (scenario == 6) recovery.address++;
    if (scenario == 7) recovery.size--;
    if (scenario == 15) state=ESP_OTA_IMG_VALID;
    if (scenario == 16) query_fails=true;
    if (scenario == 17) running=NULL;
    if (scenario == 18) app.subtype=ESP_PARTITION_SUBTYPE_APP_TEST;
    if (scenario == 19) create_fails=true;
    if (scenario == 20) mutex_missing=true;
    if (scenario == 21) take_fails=true;
    if (scenario == 23) state=ESP_OTA_IMG_ABORTED;
    if (scenario == 24) state=ESP_OTA_IMG_NEW;
    if (scenario == 25) state=ESP_OTA_IMG_UNDEFINED;
    accept_deadline_expired(NULL);
    /* Timer context only queues the worker; it performs no Flash/NVS/restart. */
    assert(init_calls == 0 && opens == 0 && image_verifies == 0 && restarts == 0);
    if (scenario == 22) {
        /* RPC acceptance wins after timer expiry but before the worker lock. */
        esp_iris_rpc_request_t request={0}; size_t response_size=99;
        assert(accept_rpc(&request,NULL,0,&response_size,NULL) == ESP_OK);
        assert(response_size == 0 && state == ESP_OTA_IMG_VALID && !locked);
    }
    if (queued_task) queued_task(NULL);
    assert(!locked && last_good == 0x210000 && target == 0x210000);
    if (scenario == 0) {
        assert(creates == 1 && deleted == 1 && queries == 2);
        assert(init_calls == 2 && opens == 2 && commits == 2 && closes == 2);
        assert(image_verifies == 1 && restarts == 1 && intent_committed);
        assert(healthy_marks == 0 && state == ESP_OTA_IMG_PENDING_VERIFY);
    } else {
        assert(restarts == 0 && !intent_committed);
        assert(healthy_marks == (scenario == 22 ? 1U : 0U));
        if (scenario >= 1 && scenario <= 4) assert(image_verifies == 0 && init_calls == 1);
        if (scenario >= 5 && scenario <= 9) assert(init_calls == 1 && planned_committed);
        if (scenario == 19) assert(creates == 1 && queued_task == NULL);
        if (scenario == 20 || scenario == 21 || scenario == 22) assert(init_calls == 0);
        if (scenario == 15 || scenario == 16 || scenario == 17 || scenario == 18 || scenario >= 23)
            assert(creates == 0);
    }
    return 0;
}
'''


class IrisOtaDeadlineTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory(prefix="iris-deadline-host-")
        directory = Path(cls.directory.name)
        cls.binary = directory / "deadline"
        root = Path(__file__).resolve().parents[1]
        boot = root / RECOVERY_BOOT_COMPONENT_REL / "mosaico_boot.c"
        contract = RECOVERY_CONTRACT_HEADER
        # Compile production definitions and the actual consumed native boot
        # implementation, including its image validation and NVS intent write.
        boot_source = boot.read_text()
        boot_functions = "\n".join(definition_in(boot_source, name) for name in (
            "recovery_partition", "write_intent", "mosaico_boot_request_recovery"))
        production = definitions(("is_ota_partition", "recovery_plan_deadline_restart",
                                  "accept_deadline_recover", "accept_deadline_task",
                                  "accept_deadline_expired", "accept_rpc"), "mosaico_iris")
        source = directory / "deadline.c"
        source.write_text(PREAMBLE + contract.read_text().replace('#pragma once', '')
                          + boot_functions + production + HARNESS)
        result = subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=c11",
                                 "-Wall", "-Wextra", "-Werror", str(source), "-o", str(cls.binary)],
                                capture_output=True, text=True)
        if result.returncode:
            raise AssertionError("actual deadline path failed host compilation:\n" + result.stdout + result.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def run_scenarios(self, scenarios):
        for scenario in scenarios:
            with self.subTest(scenario=scenario):
                result = subprocess.run([str(self.binary), str(scenario)], capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_pending_image_returns_to_verified_retained_recovery_before_iris_start(self):
        self.run_scenarios((0,))

    def test_planned_metadata_init_open_set_and_commit_fail_closed(self):
        self.run_scenarios(range(1, 5))

    def test_missing_wrong_geometry_or_invalid_recovery_never_restarts(self):
        self.run_scenarios(range(5, 10))

    def test_native_boot_intent_init_open_read_set_and_commit_fail_closed(self):
        self.run_scenarios(range(10, 15))

    def test_nonpending_unreadable_missing_and_test_partition_do_nothing(self):
        self.run_scenarios((*range(15, 19), 23, 24, 25))

    def test_worker_allocation_mutex_and_rpc_acceptance_race(self):
        self.run_scenarios(range(19, 23))


if __name__ == "__main__":
    unittest.main()
