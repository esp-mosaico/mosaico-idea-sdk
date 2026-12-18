#include "mosaico_board_mcp.h"
#include "mosaico_board.h"
#include "mosaico_runtime.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#if CONFIG_MOSAICO_BOARD_DEV_MCP_TEST
#include "board_mcp_test.h"
#endif
#include <stdio.h>
#include <string.h>

/* Single-slot mailbox. Only the current owner can release a claimed slot.
 * Cancellation cannot recycle it under a handler already executing on GSP. */
enum { FREE, FILLING, PENDING, APPLYING, ABANDONED, DONE };
static struct {
    atomic_int state;
    mosaico_board_mcp_ui_fn apply;
    size_t size;
    int64_t deadline;
    _Alignas(max_align_t) unsigned char data[128];
    char reply[256];
    bool ok;
#if CONFIG_MOSAICO_BOARD_DEV_MCP_TEST
    bool diagnostic;
#endif
} command;

static bool transition(int from, int to)
{
    return atomic_compare_exchange_strong(&command.state, &from, to);
}

void board_device_mcp_pump(void)
{
    if (atomic_load(&command.state) != PENDING || !transition(PENDING, APPLYING)) return;
    if (esp_timer_get_time() >= command.deadline) {
        command.ok = false;
        strcpy(command.reply, "请求已过期，未执行。");
    } else {
        command.ok = command.apply(command.data, command.size, command.reply, sizeof command.reply);
        command.reply[sizeof command.reply - 1] = '\0';
    }
    if (!transition(APPLYING, DONE)) atomic_store(&command.state, FREE);
}

/* Internal interactions may need a UI acknowledgement without adding a
 * second result item to the caller's MCP reply. */
static esp_err_t dispatch_answer(esp_mcp_tool_result_t *r, bool ok, const char *text)
{
    if (!r) return ok ? ESP_OK : ESP_FAIL;
    return mosaico_board_mcp_answer(r, ok, text);
}

esp_err_t mosaico_board_mcp_dispatch(esp_mcp_tool_result_t *result, mosaico_board_mcp_ui_fn apply,
                                     const void *data, size_t size)
{
    if (!apply || (size && !data) || size > sizeof command.data)
        return dispatch_answer(result, false, "无效参数。");
    if (!transition(FREE, FILLING)) return dispatch_answer(result, false, "设备忙，请稍后重试。");
    const int64_t deadline = esp_timer_get_time() + 1000000;
    command.deadline = deadline;
    command.apply = apply;
#if CONFIG_MOSAICO_BOARD_DEV_MCP_TEST
    command.diagnostic = board_mcp_test_caller();
#endif
    command.size = size;
    if (size) memcpy(command.data, data, size);
    command.reply[0] = '\0';
    atomic_store(&command.state, PENDING);
    while (atomic_load(&command.state) != DONE) {
        if (esp_timer_get_time() >= deadline) {
            if (transition(PENDING, FREE))
                return dispatch_answer(result, false, "请求超时，已取消。");
            if (transition(APPLYING, ABANDONED))
                return dispatch_answer(result, false, "执行结果未知，请查询状态。");
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(5) ? pdMS_TO_TICKS(5) : 1);
    }
    esp_err_t err = dispatch_answer(result, command.ok, command.reply);
    atomic_store(&command.state, FREE);
    return err;
}

typedef struct { enum { STATUS, VOLUME, BRIGHTNESS } op; int value; } setting_t;

static bool apply_setting(const void *data, size_t size, char *reply, size_t capacity)
{
    setting_t cmd;
    if (size != sizeof cmd) return false;
    memcpy(&cmd, data, sizeof cmd);
#if CONFIG_MOSAICO_BOARD_DEV_MCP_TEST
    if (command.diagnostic && cmd.op != STATUS && !board_mcp_test_unchanged(cmd.op == VOLUME, cmd.value))
        return false;
#endif
    if ((cmd.op == VOLUME && !mosaico_rt_set_volume(cmd.value)) ||
        (cmd.op == BRIGHTNESS && !mosaico_rt_set_brightness(cmd.value))) {
        snprintf(reply, capacity, "设置失败。");
        return false;
    }
    const mosaico_state_t *s = mosaico_rt_state();
    if (cmd.op == VOLUME) {
        snprintf(reply, capacity, "{\"volume\":%u}", s->speaker_muted ? 0 : s->vol);
        return true;
    }
    if (cmd.op == BRIGHTNESS) {
        snprintf(reply, capacity, "{\"brightness\":%u}", s->bri);
        return true;
    }
    int battery;
    char percent[12] = "null";
    if (mosaico_board_get_battery_percent(&battery))
        snprintf(percent, sizeof percent, "%d", battery);
    snprintf(reply, capacity, "{\"audio_speaker\":{\"volume\":%u,\"muted\":%s},"
             "\"screen\":{\"brightness\":%u},\"battery_percent\":%s}",
             s->speaker_muted ? 0 : s->vol, s->speaker_muted ? "true" : "false", s->bri, percent);
    return true;
}

static esp_err_t status_cb(const esp_mcp_property_list_t *p, esp_mcp_tool_result_t *r)
{
    (void)p;
    const setting_t cmd = { .op = STATUS };
    return mosaico_board_mcp_dispatch(r, apply_setting, &cmd, sizeof cmd);
}
static esp_err_t volume_cb(const esp_mcp_property_list_t *p, esp_mcp_tool_result_t *r)
{
    const setting_t cmd = { VOLUME, esp_mcp_property_list_get_property_int(p, "volume") };
    if (cmd.value < 0 || cmd.value > 100) return mosaico_board_mcp_answer(r, false, "音量范围 0–100。");
    return mosaico_board_mcp_dispatch(r, apply_setting, &cmd, sizeof cmd);
}
static esp_err_t brightness_cb(const esp_mcp_property_list_t *p, esp_mcp_tool_result_t *r)
{
    const setting_t cmd = { BRIGHTNESS, esp_mcp_property_list_get_property_int(p, "brightness") };
    if (cmd.value < 10 || cmd.value > 100) return mosaico_board_mcp_answer(r, false, "亮度范围 10–100。");
    return mosaico_board_mcp_dispatch(r, apply_setting, &cmd, sizeof cmd);
}

esp_err_t board_device_mcp_register(struct esp_mcp_s *engine)
{
    esp_err_t err = mosaico_board_mcp_add(engine, "self.get_device_status",
        "查电量/音量/静音/亮度，相对调节前先查", status_cb, NULL, 0);
    if (err != ESP_OK) return err;
    esp_mcp_property_t *volume = esp_mcp_property_create_with_range("volume", 0, 100);
    err = mosaico_board_mcp_add(engine, "self.audio_speaker.set_volume",
        "设置音量%，0静音", volume_cb, &volume, 1);
    if (err != ESP_OK) return err;
    esp_mcp_property_t *brightness = esp_mcp_property_create_with_range("brightness", 10, 100);
    return mosaico_board_mcp_add(engine, "self.screen.set_brightness",
        "设置亮度%", brightness_cb, &brightness, 1);
}
