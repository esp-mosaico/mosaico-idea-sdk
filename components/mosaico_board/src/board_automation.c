/* The render task samples existing owners and executes one bounded action.
 * The MCP worker prepares a candidate, the existing store worker commits it.
 * Neither a slow flash write nor a late reply can block a frame. */
#include "board_automation.h"
#include "mosaico_board_automation.h"
#if CONFIG_MOSAICO_AUTOMATIONS
#include "board_internal.h"
#include "board_rules.h"
#include "mosaico_board_mcp.h"
#include "mosaico_board_product.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <limits.h>
#include <string.h>

static const char *TAG = "automation";
static const mosaico_board_automation_hook_t *product_hooks;
static size_t product_count;
static atomic_uint signals;
enum { OFF, IDLE, POLLING, EDITING, SAVING, ABANDONED, SAVED, FAILED };
static atomic_int phase;
static struct {
    rule_engine_t engine;
    rule_book_t draft;
    uint32_t poll_at;
    bool scheduled;
} *state;

static bool transition(int from, int to)
{
    return atomic_compare_exchange_strong(&phase, &from, to);
}

bool mosaico_board_automation_bind(const mosaico_board_automation_hook_t *hooks, size_t count)
{
    if (atomic_load(&phase) != OFF || product_hooks || !count || !rules_hooks_valid(hooks, count)) return false;
    product_hooks = hooks;
    product_count = count;
    return true;
}

bool mosaico_board_automation_signal(const char *key)
{
    if (!key || atomic_load(&phase) == OFF) return false;
    for (unsigned i = 0; i < product_count; ++i) {
        if (product_hooks[i].apply || strcmp(product_hooks[i].key, key)) continue;
        atomic_fetch_or(&signals, 1u << (8 + i));
        return true;
    }
    return false;
}

void board_automation_sense(unsigned event)
{
    _Static_assert(MOSAICO_SENSE_SHAKE == 0 && MOSAICO_SENSE_TILT == 1 && MOSAICO_SENSE_KNOCK == 2 &&
                   MOSAICO_SENSE_CLAP == 3 && MOSAICO_SENSE_BLOW == 4 && MOSAICO_SENSE_PICKUP == 5,
                   "Update the automation signal map");
    if (event <= MOSAICO_SENSE_PICKUP && atomic_load(&phase) != OFF) atomic_fetch_or(&signals, 1u << event);
}

bool board_automation_init(void)
{
    if (atomic_load(&phase) != OFF) return true;
    state = heap_caps_calloc(1, sizeof *state, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!state) return false;
    state->engine.hooks = product_hooks;
    state->engine.hook_count = product_count;
    size_t bytes = 0;
    int found = board_store_rules_restore(&state->draft, sizeof state->draft, &bytes);
    if (found < 0 || !rules_load(&state->engine, found ? &state->draft : NULL, bytes)) {
        /* Fail closed and leave an incompatible or corrupted blob untouched. */
        heap_caps_free(state);
        state = NULL;
        return false;
    }
    ESP_LOGI(TAG, "Rule store ready count=%u", (unsigned)state->engine.active.count);
    atomic_store(&phase, IDLE);
    return true;
}

static bool apply_action(const rule_action_t *action)
{
    switch (action->kind) {
    case RULE_BRIGHTNESS: return mosaico_rt_set_brightness(action->value);
    case RULE_VOLUME: return mosaico_rt_set_volume(action->value);
    case RULE_MUTE: return mosaico_rt_set_speaker_muted(action->value != 0);
    case RULE_SOUNDS: mosaico_rt_set_ui_sounds(action->value != 0); return true;
    case RULE_HAPTIC: return mosaico_rt_set_haptic_feedback(action->value != 0);
    case RULE_VIBRATE:
        if (!mosaico_rt_state()->haptic_feedback) return false;
        mosaico_rt_haptic(MOSAICO_HAPTIC_CLICK);
        return true;
    case RULE_TOAST: mosaico_rt_toast(action->text); return true;
    case RULE_PRODUCT: return action->hook->apply(action->value, action->hook->context);
    default: return false;
    }
}

static bool execute(const rule_action_t *action, void *ctx)
{
    (void)ctx;
    bool ok = apply_action(action);
#if CONFIG_MOSAICO_BOARD_PERF_TELEMETRY
    ESP_LOGI(TAG, "Rule executed id=%u ok=%d", (unsigned)action->id, ok);
#endif
    return ok;
}

void board_automation_pump(bool powered)
{
    if (atomic_load(&phase) != IDLE) return;
    uint32_t now = mosaico_rt_now_ms();
    if (state->scheduled && (int32_t)(now - state->poll_at) < 0) return;
    if (!transition(IDLE, POLLING)) return;
    state->scheduled = true;
    state->poll_at = now + 125u;
    rule_sample_t sample = {.now_ms = now, .signals = atomic_exchange(&signals, 0),
                            .timer_count = mosaico_rt_timer_completions(), .powered = powered,
                            .minute = -1, .battery = -1};
    if (state->engine.need_network) sample.online = board_network_is_online();
    if (state->engine.need_battery) {
        board_power_snapshot_t battery;
        if (board_power_get_snapshot(&battery) && battery.available) {
            sample.battery = battery.state_of_charge;
            sample.charging = battery.charging;
        }
    }
    if (state->engine.need_clock) {
        mosaico_board_clock_snapshot_t clock;
        if (mosaico_board_clock_snapshot(&clock) && clock.synchronized) {
            sample.day = (clock.local_time.tm_year + 1900) * 366 + clock.local_time.tm_yday;
            sample.minute = clock.local_time.tm_hour * 60 + clock.local_time.tm_min;
        }
    }
    rules_tick(&state->engine, &sample, execute, NULL);
    atomic_store(&phase, IDLE);
}

/* The store queue borrows the draft until this acknowledgement, even
 * after a client has timed out. Never reuse the slot while flash owns it. */
void board_automation_saved(bool ok)
{
    if (ok) rules_accept(&state->engine, &state->draft);
    if (!transition(SAVING, ok ? SAVED : FAILED)) (void)transition(ABANDONED, IDLE);
}

static esp_err_t command(esp_mcp_tool_result_t *out, const char *op, int id,
                         const char *when, const char *then)
{
    char reply[RULE_REPLY];
    const int64_t deadline = esp_timer_get_time() + 2000000;
    while (!transition(IDLE, EDITING)) {
        if (atomic_load(&phase) == OFF || esp_timer_get_time() >= deadline)
            return mosaico_board_mcp_answer(out, false, "规则服务忙，请稍后查询。");
        vTaskDelay(1);
    }
    bool changed;
    bool ok = rules_command(&state->engine, &state->draft, op, id, when, then, reply, &changed);
    if (ok && changed) {
        atomic_store(&phase, SAVING);
        if (!board_store_rules_save(&state->draft, rules_bytes(&state->draft))) {
            atomic_store(&phase, IDLE);
            return mosaico_board_mcp_answer(out, false, "存储队列忙，规则未修改。");
        }
        while (atomic_load(&phase) == SAVING) {
            if (esp_timer_get_time() >= deadline && transition(SAVING, ABANDONED))
                return mosaico_board_mcp_answer(out, false, "保存结果待确认，请查询规则。");
            vTaskDelay(1);
        }
        ok = atomic_load(&phase) == SAVED;
        if (!ok) strcpy(reply, "存储失败，规则未修改。");
        else ESP_LOGI(TAG, "Rules committed count=%u", (unsigned)state->engine.active.count);
    }
    atomic_store(&phase, IDLE);
    return mosaico_board_mcp_answer(out, ok, reply);
}

static esp_err_t add_cb(const esp_mcp_property_list_t *p, esp_mcp_tool_result_t *r)
{
    return command(r, "add", 0, esp_mcp_property_list_get_property_string(p, "when"),
                   esp_mcp_property_list_get_property_string(p, "then"));
}

static esp_err_t manage_cb(const esp_mcp_property_list_t *p, esp_mcp_tool_result_t *r)
{
    return command(r, esp_mcp_property_list_get_property_string(p, "op"),
                   esp_mcp_property_list_get_property_int(p, "id"), NULL, NULL);
}

esp_err_t board_automation_register(struct esp_mcp_s *engine)
{
    if (atomic_load(&phase) == OFF) return ESP_OK;
    esp_mcp_property_t *fields[] = {esp_mcp_property_create("when", ESP_MCP_PROPERTY_TYPE_STRING),
                                    esp_mcp_property_create("then", ESP_MCP_PROPERTY_TYPE_STRING)};
    esp_err_t err = mosaico_board_mcp_add(engine, "self.automation.add",
        "添加并启用自动化联动规则。每隔N秒循环用when=every=N，或at=22:00/shake/battery_le=20。"
        "then如toast=文字(屏幕提示)/brightness=20/volume=30/vibrate。其他查manage的catalog", add_cb, fields, 2);
    if (err != ESP_OK) return err;
    esp_mcp_property_t *args[] = {esp_mcp_property_create("op", ESP_MCP_PROPERTY_TYPE_STRING),
                                  esp_mcp_property_create_with_int_and_range("id", 0, 0, INT_MAX)};
    return mosaico_board_mcp_add(engine, "self.automation.manage",
        "查自动化联动规则用op=list，查能力用catalog。next传id翻页。get/pause/resume/delete须传规则id", manage_cb, args, 2);
}
#else
bool mosaico_board_automation_bind(const mosaico_board_automation_hook_t *hooks, size_t count)
{
    (void)hooks;
    (void)count;
    return false;
}

bool mosaico_board_automation_signal(const char *key)
{
    (void)key;
    return false;
}
#endif
