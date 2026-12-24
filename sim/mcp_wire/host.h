#pragma once
/* Synchronous host execution. The SDK, JSON, registration and tool callbacks
 * are production code. Only platform services and physical I/O are faked. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int esp_err_t;
static inline const char *esp_err_to_name(esp_err_t e) {(void)e; return "error";}
static inline uint32_t esp_random(void) {return 1;}
enum {
    ESP_OK = 0, ESP_FAIL = -1, ESP_ERR_NO_MEM = 257, ESP_ERR_INVALID_ARG,
    ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_SIZE, ESP_ERR_NOT_FOUND,
    ESP_ERR_NOT_SUPPORTED, ESP_ERR_TIMEOUT, ESP_ERR_INVALID_RESPONSE
};
#define ESP_RETURN_ON_FALSE(cond, code, ...) do {if (!(cond)) return (code);} while (0)
#define ESP_RETURN_ON_ERROR(expr, ...) do {int e_=(expr); if (e_) return e_;} while (0)
#define ESP_GOTO_ON_FALSE(cond, code, label, ...) do {if (!(cond)) {ret=(code); goto label;}} while (0)
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGD(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define heap_caps_calloc(n, sz, ...) calloc((n), (sz))
#define CONFIG_MCP_RECENT_REQUEST_IDS_MAX 64
#define CONFIG_MCP_RESOURCE_SUBSCRIPTIONS_MAX 64
#define CONFIG_MCP_TASK_POLL_INTERVAL_MS 1000
#define CONFIG_MCP_TASKS_LIST_MAX_COUNT 100
#define CONFIG_MCP_TOOLCALL_STACK_SIZE 8192
/* Force the reference tool set across multiple response pages. */
#ifndef CONFIG_MCP_TOOLLIST_MAX_SIZE
#define CONFIG_MCP_TOOLLIST_MAX_SIZE 1800
#endif
#define CONFIG_MOSAICO_AUTOMATIONS 1
#define heap_caps_free free
typedef struct {const char *project_name, *version;} esp_app_desc_t;
static inline const esp_app_desc_t *esp_app_get_description(void)
{
    static const esp_app_desc_t desc = {"esp_mosaico", "0.9.3"};
    return &desc;
}
static inline void esp_fill_random(void *bytes, size_t size) { memset(bytes, 1, size); }
typedef int BaseType_t;
typedef unsigned TickType_t;
typedef bool *SemaphoreHandle_t;
#define portMAX_DELAY UINT32_MAX
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdMS_TO_TICKS(t) (t)
#define xTaskGetCurrentTaskHandle() ((void *)1)
#define xSemaphoreGetMutexHolder(m) (*(m) ? NULL : xTaskGetCurrentTaskHandle())
#define xTaskCreateWithCaps(...) (abort(), 0)
#define CONFIG_MOSAICO_BOARD_DEV_MCP_TEST 1
typedef void *TaskHandle_t;
#define xTaskCreatePinnedToCoreWithCaps(fn, name, size, arg, ...) ((fn)(arg), pdPASS)
#define mosaico_task_reap_current_with_caps() ((void)0)
static inline SemaphoreHandle_t xSemaphoreCreateBinary(void) {return calloc(1, sizeof(bool));}
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    bool *m = xSemaphoreCreateBinary();
    *m = true;
    return m;
}
static inline int xSemaphoreTake(bool *m, unsigned ticks)
{
    assert(*m || ticks != portMAX_DELAY);
    if (!*m) return 0;
    *m = false;
    return 1;
}
static inline int xSemaphoreGive(bool *m) {*m = true; return 1;}
static inline void vSemaphoreDelete(bool *m) {free(m);}
int64_t esp_timer_get_time(void);
void vTaskDelay(unsigned ticks);

typedef struct {uint8_t vol, bri; bool speaker_muted, haptic_feedback;} mosaico_state_t;
const mosaico_state_t *mosaico_rt_state(void);
bool mosaico_board_get_battery_percent(int *);
bool mosaico_rt_set_brightness(uint8_t);
bool mosaico_rt_set_volume(uint8_t);
void board_device_mcp_pump(void);
struct esp_mcp_s;
esp_err_t board_device_mcp_register(struct esp_mcp_s *);
esp_err_t board_schedule_mcp_register(struct esp_mcp_s *);

#include <time.h>
typedef struct {bool available, charging; int state_of_charge;} board_power_snapshot_t;
typedef struct {bool synchronized; struct tm local_time;} mosaico_board_clock_snapshot_t;
enum {MOSAICO_SENSE_SHAKE, MOSAICO_SENSE_TILT, MOSAICO_SENSE_KNOCK, MOSAICO_SENSE_CLAP,
      MOSAICO_SENSE_BLOW, MOSAICO_SENSE_PICKUP, MOSAICO_HAPTIC_CLICK};
bool board_power_get_snapshot(board_power_snapshot_t *);
bool mosaico_board_clock_snapshot(mosaico_board_clock_snapshot_t *);
bool board_network_is_online(void);
uint32_t mosaico_rt_now_ms(void);
uint32_t mosaico_rt_timer_completions(void);
bool mosaico_rt_set_speaker_muted(bool);
bool mosaico_rt_set_haptic_feedback(bool);
void mosaico_rt_set_ui_sounds(bool);
void mosaico_rt_haptic(int);
void mosaico_rt_toast(const char *);
esp_err_t board_camera_mcp_register(struct esp_mcp_s *);
esp_err_t board_search_mcp_register(struct esp_mcp_s *);
