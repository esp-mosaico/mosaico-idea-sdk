/* Local bench test. Never sends a request on the live voice connection. */
#include "sdkconfig.h"
#if CONFIG_MOSAICO_BOARD_DEV_MCP_TEST
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "board_mcp_test.h"
#include "board_voice_internal.h"
#include "cJSON.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_timer.h"
#include "mosaico_board_mcp.h"
#include "mosaico_runtime.h"
#include "mosaico_task_reaper.h"

#define META "\"_meta\":{\"io.modelcontextprotocol/protocolVersion\":\"2026-07-28\"," \
             "\"io.modelcontextprotocol/clientCapabilities\":{}},"

static _Atomic(TaskHandle_t) runner;
static atomic_uint applied;
static int initial_volume, initial_brightness;

bool board_mcp_test_caller(void)
{
    return xTaskGetCurrentTaskHandle() == atomic_load(&runner);
}

/* The UI owns the state. Read it again immediately before each setter. */
bool board_mcp_test_unchanged(bool volume, int value)
{
    const mosaico_state_t *s = mosaico_rt_state();
    if ((s->speaker_muted ? 0 : s->vol) != initial_volume || s->bri != initial_brightness ||
        value != (volume ? initial_volume : initial_brightness)) return false;
    atomic_fetch_add(&applied, 1);
    return true;
}

static bool run_call(esp_mcp_t *engine, const char *body, unsigned id, bool replay, int expected)
{
    uint8_t *out = NULL;
    uint16_t length = 0;
    esp_err_t err = esp_mcp_handle_message(engine, (const uint8_t *)body, strlen(body), &out, &length);
    if (!out) return false;
    cJSON *root = cJSON_ParseWithLength((const char *)out, length);
    esp_mcp_free_response(engine, out);
    cJSON *error = cJSON_GetObjectItemCaseSensitive(root, "error");
    cJSON *result = cJSON_GetObjectItemCaseSensitive(root, "result");
    bool ok = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(root, "id")) == id;
    if (replay) {
        cJSON *data = cJSON_GetObjectItemCaseSensitive(error, "data");
        const char *why = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(data, "reason"));
        ok = ok && why && !strcmp(why, "duplicate request id in session");
    } else {
        cJSON *part = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(result, "content"), 0);
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(part, "text"));
        cJSON *value = text ? cJSON_Parse(text) : NULL;
        ok = ok && err == ESP_OK && !error && value && !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, "isError"));
        if (ok && id == 0) {
            const cJSON *speaker = cJSON_GetObjectItemCaseSensitive(value, "audio_speaker");
            const cJSON *screen = cJSON_GetObjectItemCaseSensitive(value, "screen");
            const cJSON *vol = cJSON_GetObjectItemCaseSensitive(speaker, "volume");
            const cJSON *bri = cJSON_GetObjectItemCaseSensitive(screen, "brightness");
            ok = cJSON_IsNumber(vol) && cJSON_IsNumber(bri);
            if (ok) {
                initial_volume = vol->valueint;
                initial_brightness = bri->valueint;
            }
        } else if (ok) {
            ok = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(value, id % 2 ? "volume" : "brightness")) == expected;
        }
        cJSON_Delete(value);
    }
    cJSON_Delete(root);
    return ok;
}

static void test_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(25000));
    atomic_store(&runner, xTaskGetCurrentTaskHandle());
    const int64_t start = esp_timer_get_time();
    unsigned passed = 0;
    esp_mcp_t *engine = NULL;
    bool ok = esp_mcp_create(&engine) == ESP_OK &&
              esp_mcp_set_xiaozhi_compatibility(engine, true) == ESP_OK &&
              board_device_mcp_register(engine) == ESP_OK &&
              esp_mcp_set_request_context(engine, "local-bench", NULL, true) == ESP_OK &&
              run_call(engine, "{\"jsonrpc\":\"2.0\",\"method\":\"tools/call\",\"id\":0,\"params\":{"
                       META "\"name\":\"self.get_device_status\",\"arguments\":{}}}", 0, false, 0);
    for (unsigned i = 1; ok && i <= 100; i++) {
        char body[512];
        const bool volume = i % 2;
        const int value = volume ? initial_volume : initial_brightness;
        int n = snprintf(body, sizeof body, "{\"jsonrpc\":\"2.0\",\"id\":%u,\"method\":\"tools/call\","
                         "\"params\":{%s\"name\":\"self.%s\",\"arguments\":{\"%s\":%d}}}",
                         i, i % 4 < 2 ? META : "", volume ? "audio_speaker.set_volume" : "screen.set_brightness",
                         volume ? "volume" : "brightness", value);
        ok = n > 0 && (size_t)n < sizeof body && run_call(engine, body, i, false, value) &&
             run_call(engine, body, i, true, value) && atomic_load(&applied) == i;
        if (ok) passed++;
    }
    if (engine && esp_mcp_destroy(engine) != ESP_OK) ok = false;
    atomic_store(&runner, NULL);
    ESP_LOGI("mcp_test", "Device replay %s pairs=%u applied=%u elapsed_ms=%u",
             ok ? "PASS" : "FAIL", passed, atomic_load(&applied), (unsigned)((esp_timer_get_time() - start) / 1000));
    mosaico_task_reap_current_with_caps();
}

void board_mcp_test_start(void)
{
    if (xTaskCreatePinnedToCoreWithCaps(test_task, "mcp_bench", 16384, NULL, 3, NULL,
                                       tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
        ESP_LOGE("mcp_test", "Cannot start device replay");
}
#endif
