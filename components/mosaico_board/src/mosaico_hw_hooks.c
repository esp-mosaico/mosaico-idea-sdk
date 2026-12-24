/* Owns: every mosaico_hw_* hook the private mosaico_runtime_hw.h declares.
 * Tested by: board_source_contracts, device_preferences (its source); both
 * firmware builds.
 *
 * Runtime calls them from the UI's owner task; these bridges remain thin,
 * non-blocking, and lock-free. */
#include "board_internal.h"
#include "board_network_internal.h"

#include <stdatomic.h>
#include <string.h>
#include <time.h>

#include "board_ui.h"
#include "bsp/esp-bsp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "esp_log.h"
#include "mosaico_spec.h"
#include "mosaico_ui_cue.h"
#include "mosaico_voice.h"
#include "mosaico_wake.h"

static const char *TAG = "mosaico_hw";
static _Atomic bool s_factory_reset_started;

#define FACTORY_RESET_TASK_STACK_BYTES 6144u
#define FACTORY_RESET_TASK_PRIORITY 6u
#define FACTORY_RESET_TASK_CORE 0

_Static_assert(
        (FACTORY_RESET_TASK_STACK_BYTES % sizeof(StackType_t)) == 0,
        "factory-reset stack byte size must align to StackType_t");

static StaticTask_t s_factory_reset_task_storage;
static StackType_t s_factory_reset_task_stack[
        FACTORY_RESET_TASK_STACK_BYTES / sizeof(StackType_t)];

void mosaico_hw_set_backlight(uint8_t pct)
{
    /* 边缘拖动是高频调用；同值去重（顺带抑制 BSP 每次 set 的 INFO 日志） */
    static int last = -1;
    if ((int)pct == last) return;
    const bool first_apply = last < 0;
    esp_err_t err = bsp_display_brightness_set(pct);   /* Runtime clamps 10..100%. */
    if (err != ESP_OK) {
        /* Do not cache a failed write; a later restore/gesture must retry it. */
        ESP_LOGE(TAG, "LCD backlight update failed at %u%%: %s",
                 (unsigned)pct, esp_err_to_name(err));
        return;
    }
    last = pct;
    if (first_apply || pct == MOSAICO_SPEC_BRI_MIN ||
        pct == MOSAICO_SPEC_BRI_MAX) {
        ESP_LOGI(TAG, "LCD backlight applied: %u%%", (unsigned)pct);
    }
}

void mosaico_hw_set_volume(uint8_t pct)
{
    board_audio_set_volume(pct);       /* async: codec I2C never blocks the UI */
}

void mosaico_hw_haptic(mosaico_haptic_t pattern)
{
    board_haptic_post((uint8_t)pattern);   /* atomic post; the pump renders */
}

void mosaico_hw_haptic_stop(void)
{
    board_haptic_stop();
}

void mosaico_hw_ui_cue(mosaico_ui_cue_t cue)
{
    board_ui_cue_post((uint8_t)cue);   /* queued; the cue worker owns playback */
}

void mosaico_hw_prov_prompt(uint8_t step, bool lang_en)
{
    board_prov_prompt_post(step, lang_en);
}

void mosaico_hw_spoken_prompt(mosaico_spoken_prompt_t prompt, bool lang_en)
{
    board_spoken_prompt_post(prompt, lang_en);
}

void mosaico_hw_spoken_prompt_cancel(void)
{
    board_spoken_prompt_cancel();
}

void mosaico_hw_set_display_off(bool off) { board_display_set_blank(off); }

/* Read cached services only; the caller is the latency-sensitive runtime. */
bool mosaico_hw_binding_retry(void)
{
    return !board_voice_claw_owns_ai() && mosaico_voice_binding_retry();
}

bool mosaico_hw_binding_code(char code[7])
{
    mosaico_voice_binding_snapshot_t binding;
    mosaico_voice_get_binding_snapshot(&binding);
    code[0] = 0;
    if (binding.state == MOSAICO_VOICE_BINDING_ACTIVATION_REQUIRED &&
        strlen(binding.code) == 6 && strspn(binding.code, "0123456789") == 6)
        memcpy(code, binding.code, 7);
    return true;
}

void mosaico_hw_chrome_status(mosaico_chrome_status_t *out)
{
    if (!out) return;
    *out = (mosaico_chrome_status_t){.battery_percent = -1, .hour = -1, .minute = -1};
    out->wifi_online = board_network_is_online();
    out->wifi_connecting = !out->wifi_online && board_network_has_credentials();
    out->ai_ready = mosaico_voice_is_ready();
#if !defined(CONFIG_MOSAICO_XIAOZHI_ENABLE) || !CONFIG_MOSAICO_XIAOZHI_ENABLE
    out->ai_disabled = true;
#endif
    out->ai_claw = board_voice_claw_owns_ai();
    if (out->ai_claw) out->ai_disabled = true;
    out->ai_connecting = !out->ai_ready && board_ui_ai_connecting();
    (void)board_power_get_battery_percent(&out->battery_percent);
    time_t wall = time(NULL);
    struct tm local;
    if (wall >= 1704067200 && localtime_r(&wall, &local)) {
        out->hour = local.tm_hour;
        out->minute = local.tm_min;
    }
}

/* The lock-key hold opens the same hands-free turn the wake word does — via
 * the wake component's fetch task, so its VAD endpointing closes the turn the
 * moment the speaker goes quiet. Calling board_voice_wake_start() directly
 * bypassed that state machine and every turn ran to the 10 s uplink cap. The
 * request passes the lock-key gate, which follows the product's manual
 * permission, not the wake-word one. */
bool mosaico_hw_voice_handsfree_start(void) { return mosaico_wake_request_manual_turn(); }
void mosaico_hw_mic_arm(void)   { board_voice_ptt_arm(); }
void mosaico_hw_mic_disarm(void){ board_voice_ptt_disarm(); }
bool mosaico_hw_mic_start(void) { return board_voice_ptt_start(); }
void mosaico_hw_mic_stop(void)  { board_voice_ptt_stop(); }
void mosaico_hw_voice_cancel(void) { board_voice_cancel_turn(); }
void mosaico_hw_set_wake_allowed(bool allowed)
{
    board_voice_set_wake_allowed(allowed);
}
void mosaico_hw_set_manual_voice_allowed(bool allowed)
{
    board_voice_set_manual_allowed(allowed);
}
void mosaico_hw_set_voice_processing_allowed(bool allowed)
{
    board_audio_set_voice_processing_allowed(allowed);
}

void mosaico_hw_persist(const mosaico_state_t *s) { board_store_persist(s); }   /* 节流已在 runtime（2s 合并） */
bool mosaico_hw_restore(mosaico_state_t *inout)   { return board_store_restore(inout); }
int mosaico_hw_schedule_restore(void *data, size_t capacity, size_t *size)
{ return board_store_schedule_restore(data, capacity, size); }
bool mosaico_hw_schedule_save(const void *data, size_t size)
{ return board_store_schedule_save(data, size); }
bool mosaico_hw_schedule_clock(int64_t *seconds)
{
    mosaico_board_clock_snapshot_t clock = {0};
    if (!seconds || !mosaico_board_clock_snapshot(&clock) || !clock.synchronized) return false;
    *seconds = mosaico_calendar_wall_minute(clock.local_time.tm_year + 1900,
        clock.local_time.tm_mon + 1, clock.local_time.tm_mday,
        clock.local_time.tm_hour, clock.local_time.tm_min) * 60 + clock.local_time.tm_sec;
    return true;
}
mosaico_schedule_voice_result_t mosaico_hw_voice_prompt(const char *text)
{
    mosaico_chrome_status_t status = {0};
    mosaico_hw_chrome_status(&status);
    if (!status.wifi_online || status.ai_disabled)
        return MOSAICO_SCHEDULE_VOICE_UNAVAILABLE;
    return mosaico_board_voice_prompt(text) == ESP_OK
            ? MOSAICO_SCHEDULE_VOICE_ACCEPTED : MOSAICO_SCHEDULE_VOICE_BUSY;
}

void mosaico_hw_prov_start(void) { board_prov_start(); }
mosaico_wifi_request_t mosaico_hw_network_connect_request(const char *ssid,
                                                          const char *password)
{
    switch (mosaico_board_network_connect_request(ssid, password)) {
    case ESP_OK: return MOSAICO_WIFI_REQUEST_ACCEPTED;
    case ESP_ERR_INVALID_ARG:
    case ESP_ERR_INVALID_SIZE: return MOSAICO_WIFI_REQUEST_INVALID;
    default: return MOSAICO_WIFI_REQUEST_BUSY;
    }
}

/* The configured station network: the one the station joins or last joined. */
bool mosaico_hw_network_ssid(char *out, size_t capacity)
{
    if (!out || capacity == 0) return false;
    out[0] = '\0';
    mosaico_board_network_snapshot_t snapshot;
    if (!mosaico_board_network_snapshot(&snapshot)) return false;
    strlcpy(out, snapshot.ssid, capacity);
    return out[0] != '\0';
}

/* The scan cache is in SSID order; the setup screen lists remembered networks
 * first, then the strongest signal first. */
size_t mosaico_hw_network_scan_copy(mosaico_wifi_ap_t *out, size_t capacity)
{
    if (!out || capacity == 0) return 0;
    mosaico_board_wifi_ap_t found[16];
    const size_t count = mosaico_board_network_scan_copy(found, 16);
    for (size_t i = 1; i < count; i++) {
        const mosaico_board_wifi_ap_t ap = found[i];
        const bool ap_saved = board_network_is_remembered_ssid(ap.ssid);
        size_t j = i;
        while (j > 0) {
            const bool prev_saved =
                board_network_is_remembered_ssid(found[j - 1].ssid);
            if (prev_saved != ap_saved ? !ap_saved
                                       : found[j - 1].rssi >= ap.rssi) {
                break;
            }
            found[j] = found[j - 1];
            j--;
        }
        found[j] = ap;
    }
    const size_t written = count < capacity ? count : capacity;
    for (size_t i = 0; i < written; i++) {
        memcpy(out[i].ssid, found[i].ssid, sizeof out[i].ssid);
        out[i].secured = found[i].secured;
    }
    return written;
}

void mosaico_hw_network_scan_request(void)
{
    (void)mosaico_board_network_scan_request();
}

uint32_t mosaico_hw_network_scan_generation(void)
{
    return mosaico_board_network_scan_generation();
}

/* The station page answers at the bare address: "/" redirects to it. */
bool mosaico_hw_network_station_page(char *out, size_t capacity)
{
    if (!out || capacity == 0) return false;
    out[0] = '\0';
    mosaico_board_network_snapshot_t snapshot;
    if (board_prov_http_station_home() == NULL ||
        !mosaico_board_network_snapshot(&snapshot) ||
        snapshot.state != MOSAICO_BOARD_NETWORK_ONLINE) {
        return false;
    }
    strlcpy(out, snapshot.ipv4, capacity);
    return out[0] != '\0';
}
void mosaico_hw_prov_stop(void) { board_prov_stop(); }

static atomic_bool s_claw_console;
void mosaico_board_set_claw_console(bool running)
{
    atomic_store_explicit(&s_claw_console, running, memory_order_release);
}
bool mosaico_hw_claw_console(void)
{
    return atomic_load_explicit(&s_claw_console, memory_order_acquire);
}

/* The pairing card's product handler: set from any task, called on the UI
 * task (mosaico_hw_pairing_cancelled()). */
static struct {
    mosaico_board_pairing_cancel_fn handler;
    void *context;
} s_pairing_cancel;
static portMUX_TYPE s_pairing_cancel_lock = portMUX_INITIALIZER_UNLOCKED;

void mosaico_board_set_pairing_cancel_handler(mosaico_board_pairing_cancel_fn handler,
                                              void *user_context)
{
    portENTER_CRITICAL(&s_pairing_cancel_lock);
    s_pairing_cancel.handler = handler;
    s_pairing_cancel.context = user_context;
    portEXIT_CRITICAL(&s_pairing_cancel_lock);
}

void mosaico_hw_pairing_cancelled(void)
{
    portENTER_CRITICAL(&s_pairing_cancel_lock);
    const mosaico_board_pairing_cancel_fn handler = s_pairing_cancel.handler;
    void *const context = s_pairing_cancel.context;
    portEXIT_CRITICAL(&s_pairing_cancel_lock);
    if (handler != NULL) handler(context);
}

static void factory_reset_task(void *arg)
{
    (void)arg;
    ESP_LOGW(TAG, "恢复出厂：擦除 NVS 后重启");
    /* The reset endpoint can run on the HTTP server task, while the panel reset
     * runs on the runtime's thread. The render task, the runtime's only owner,
     * stops the product, whichever caller won the reset admission race. */
    if (!board_ui_stop_product(5000)) {
        ESP_LOGE(TAG, "Could not serialize product shutdown; rebooting without erase");
        esp_restart();
    }

    /* The pinned XiaoZhi audio hello has an upstream 10-second wait. Allow it
     * to return before NVS erase so no hidden transport still owns storage. */
    if (!board_voice_shutdown(12000)) {
        ESP_LOGE(TAG, "Voice transport did not stop cleanly; rebooting without erase");
        esp_restart();
    }
    /* Stop every producer before closing the store admission gate. Network
     * callbacks can persist provisioning state until their handlers are
     * unregistered, so deleting the queue first is a cross-core use-after-free. */
    board_clock_deinit();
    if (!board_network_shutdown()) {
        ESP_LOGE(TAG, "Wi-Fi did not stop cleanly; rebooting without erase");
        esp_restart();
    }
    if (!board_store_deinit()) {        /* never erase while a commit may still be active */
        ESP_LOGE(TAG, "NVS worker is busy; rebooting without erase");
        esp_restart();
    }
    const esp_err_t err = board_store_factory_reset();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Factory reset failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "NVS erase completed; restarting");
    }
    esp_restart();                     /* 不返回 */
}

void mosaico_hw_factory_reset(void)
{
    bool expected = false;
    if (!atomic_compare_exchange_strong_explicit(
            &s_factory_reset_started, &expected, true,
            memory_order_acq_rel, memory_order_acquire)) {
        return;
    }

    /* Flash erase disables the external-memory cache. Reserve the complete
     * worker stack and TCB in internal BSS at link time so an explicit reset
     * cannot silently degrade into a reboot when the runtime heap is tight. */
    TaskHandle_t reset_task = xTaskCreateStaticPinnedToCore(
            factory_reset_task, "mosaico_reset",
            FACTORY_RESET_TASK_STACK_BYTES, NULL,
            FACTORY_RESET_TASK_PRIORITY, s_factory_reset_task_stack,
            &s_factory_reset_task_storage, FACTORY_RESET_TASK_CORE);
    if (reset_task == NULL) {
        atomic_store_explicit(&s_factory_reset_started, false,
                              memory_order_release);
        ESP_LOGE(TAG, "Static factory-reset worker creation failed; reset aborted");
    }
}
