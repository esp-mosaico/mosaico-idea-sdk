/* Owns: the cross-task event queues, their producer API and the drain the UI
 * pump (board_pump_gsp.c) runs on the runtime's thread.
 * Tested by: board_source_contracts, voice_source_contracts; the firmware build.
 *
 * Cross-task event delivery belongs to the UI owner: the runtime's tick on
 * GSP's render task. */
#include "board_voice_media.h"
#include "board_ui.h"
#include "mosaico_board.h"
#include "board_metrics.h"
#include "board_key_admission.h"
#include "board_internal.h"
#include "board_automation.h"
#include <stdatomic.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "mosaico_board";

/* ── 跨任务事件队列 ─────────────────────────────────────────── */
typedef enum { EV_PROV, EV_SENSE, EV_PRODUCT, EV_WIFI_CHANGE,
               EV_PAIRING } ev_type_t;

typedef struct {
    uint8_t type;
    union {
        struct { uint8_t step; char detail[64]; } prov; /* 定长拷贝：跨线程生命周期安全 */
        struct { uint8_t evt; } sense;
        struct { uint8_t result; } wifi_change;
        struct { bool show; char code[7]; uint32_t timeout_ms; } pairing;
        mosaico_product_event_t product;
    } u;
} board_evt_t;

typedef struct {
    uint32_t generation;
    uint8_t key;
    bool pressed;
} board_key_evt_t;

static QueueHandle_t s_q;
static QueueHandle_t s_key_q;
static QueueHandle_t s_voice_q;
static _Atomic uint32_t s_key_generation[BSP_KEY_COUNT];
static _Atomic bool s_key_latest_pressed[BSP_KEY_COUNT];
static _Atomic bool s_product_invalidate_pending;
static uint32_t s_key_observed_generation[BSP_KEY_COUNT];
static bool s_keep_awake;
static bool s_keep_awake_reported;
static _Atomic bool s_ai_connecting;

typedef struct {
    mosaico_rt_voice_status_t status;
    char detail[192];
} board_voice_evt_t;

static bool post(const board_evt_t *e)
{
    if (!s_q || !e) return false;
    if (xQueueSend(s_q, e, 0) != pdTRUE) {
        /* Count instead of logging every producer event. A log storm would
         * make the UI starvation that filled the queue substantially worse. */
        board_metrics_queue_dropped();
        return false;
    }
    return true;
}

void board_post_key(uint8_t key, bool pressed)
{
    if (key >= BSP_KEY_COUNT) return;
    if (pressed) board_voice_media_cancel();
    atomic_store_explicit(&s_key_latest_pressed[key], pressed, memory_order_relaxed);
    uint32_t generation = atomic_fetch_add_explicit(&s_key_generation[key], 1,
                                                     memory_order_release) + 1u;
    board_key_evt_t event = {
        .generation = generation,
        .key = key,
        .pressed = pressed,
    };
    if (s_key_q == NULL || xQueueSend(s_key_q, &event, 0) != pdTRUE) {
        board_metrics_queue_dropped();
        /* board_ui_drain() compares generation after draining the queue, so
         * the latest state (especially KEY-UP) remains lossless under overload. */
    }
}

void board_post_prov_step(uint8_t step, const char *detail)
{
    board_evt_t e = { .type = EV_PROV, .u.prov = { .step = step } };
    if (detail) strlcpy(e.u.prov.detail, detail, sizeof(e.u.prov.detail));
    post(&e);
}

void board_post_voice(mosaico_rt_voice_status_t status, const char *detail)
{
    if (status == MOSAICO_RT_VOICE_CONNECTING) {
        atomic_store_explicit(&s_ai_connecting, true, memory_order_relaxed);
    } else if (status != MOSAICO_RT_VOICE_USER_TEXT &&
               status != MOSAICO_RT_VOICE_ASSISTANT_TEXT &&
               status != MOSAICO_RT_VOICE_WAKE) {
        atomic_store_explicit(&s_ai_connecting, false, memory_order_relaxed);
    }
    if (s_voice_q == NULL) return;
    board_voice_evt_t event = {.status = status};
    if (detail != NULL) strlcpy(event.detail, detail, sizeof(event.detail));
    if (xQueueSend(s_voice_q, &event, 0) != pdTRUE) {
        /* Voice state has its own PSRAM queue, so it can never evict a KEY-UP.
         * Under a burst, discard the oldest presentation event and retain the
         * newest protocol state. */
        board_voice_evt_t discarded;
        (void)xQueueReceive(s_voice_q, &discarded, 0);
        if (xQueueSend(s_voice_q, &event, 0) != pdTRUE) {
            /* Another producer refilled the freed slot first; count the loss
             * instead of dropping the newest state silently. */
            board_metrics_queue_dropped();
        }
    }
}

void board_post_wifi_change(uint8_t result)
{
    board_evt_t e = { .type = EV_WIFI_CHANGE, .u.wifi_change = { .result = result } };
    post(&e);
}

bool mosaico_board_pairing_show(const char *code, uint32_t timeout_ms)
{
    if (code == NULL || strlen(code) != 6 || timeout_ms == 0) return false;
    board_evt_t e = { .type = EV_PAIRING,
                      .u.pairing = { .show = true, .timeout_ms = timeout_ms } };
    memcpy(e.u.pairing.code, code, 6);
    const bool posted = post(&e);
    memset(&e, 0, sizeof(e));
    return posted;
}

void mosaico_board_pairing_hide(void)
{
    board_evt_t e = { .type = EV_PAIRING, .u.pairing = { .show = false } };
    post(&e);
}

void mosaico_board_post_sense(mosaico_sense_evt_t evt)
{
    board_evt_t e = { .type = EV_SENSE, .u.sense = { .evt = (uint8_t)evt } };
    post(&e);
}

bool mosaico_board_product_post_sense(mosaico_sense_evt_t evt)
{
    if ((unsigned)evt > (unsigned)MOSAICO_SENSE_PICKUP) return false;
    board_evt_t e = { .type = EV_SENSE, .u.sense = { .evt = (uint8_t)evt } };
    return post(&e);
}

bool mosaico_board_post_product_event(const mosaico_product_event_t *event)
{
    if (event == NULL || event->type == MOSAICO_PRODUCT_EVENT_NONE ||
        event->payload_size > MOSAICO_PRODUCT_EVENT_PAYLOAD_CAPACITY ||
        (event->flags & ~MOSAICO_PRODUCT_EVENT_FLAG_MASK) != 0) {
        return false;
    }
    board_evt_t queued = {
        .type = EV_PRODUCT,
        .u.product = *event,
    };
    return post(&queued);
}

uint32_t board_ui_clock_ms(void)
{
    /* The GSP UI's clock (mosaico_ui_clock_ms()): the FreeRTOS tick. */
    return (uint32_t)pdTICKS_TO_MS(xTaskGetTickCount());
}

bool mosaico_board_product_invalidate(uint32_t reason)
{
    bool expected = false;
    if (!atomic_compare_exchange_strong_explicit(
            &s_product_invalidate_pending, &expected, true,
            memory_order_acq_rel, memory_order_acquire)) {
        return true;
    }

    mosaico_product_event_t event;
    mosaico_product_event_init(&event, MOSAICO_PRODUCT_EVENT_INVALIDATE,
                             board_ui_clock_ms());
    event.flags = MOSAICO_PRODUCT_EVENT_FLAG_INVALIDATE_CONTENT;
    if (!mosaico_product_event_set_payload(&event, &reason, sizeof(reason)) ||
        !mosaico_board_post_product_event(&event)) {
        atomic_store_explicit(&s_product_invalidate_pending, false,
                              memory_order_release);
        return false;
    }
    return true;
}

/* ── The drain both pumps share ─────────────────────────────── */
/* Ignore physical-key edges during the boot settle window: after download
 * reset the user's finger may still hold the BOOT action key. */
/* Bound product callback work per 10 ms pump. Remaining queue entries retain
 * FIFO order for the next tick, so a fast producer cannot starve input/timers. */
#define UI_EVENT_BUDGET_PER_PUMP 8u

static void dispatch_key_event(uint8_t key, bool pressed, uint32_t now)
{
    static board_key_admission_t gate;
    if (!board_key_admit(&gate, key, BSP_KEY_COUNT, now)) {
        return;
    }
    mosaico_rt_key(key, pressed, now);
}

void board_ui_drain(uint32_t now)
{
    board_key_evt_t key_event;
    while (s_key_q != NULL && xQueueReceive(s_key_q, &key_event, 0) == pdTRUE) {
        uint8_t key = key_event.key;
        if (key < BSP_KEY_COUNT && (int32_t)(key_event.generation -
                                 s_key_observed_generation[key]) > 0) {
            dispatch_key_event(key, key_event.pressed, now);
            s_key_observed_generation[key] = key_event.generation;
        }
    }
    for (uint8_t key = 0; key < BSP_KEY_COUNT; key++) {
        uint32_t generation = atomic_load_explicit(&s_key_generation[key],
                                                   memory_order_acquire);
        if (generation != s_key_observed_generation[key]) {
            bool pressed = atomic_load_explicit(&s_key_latest_pressed[key],
                                                memory_order_relaxed);
            dispatch_key_event(key, pressed, now);
            s_key_observed_generation[key] = generation;
        }
    }
    board_evt_t e;
    for (unsigned event_count = 0;
         s_q != NULL && event_count < UI_EVENT_BUDGET_PER_PUMP &&
             xQueueReceive(s_q, &e, 0) == pdTRUE;
         event_count++) {
        switch ((ev_type_t)e.type) {
        case EV_PROV:
            mosaico_rt_prov_step(e.u.prov.step, e.u.prov.detail[0] ? e.u.prov.detail : NULL);
            break;
        case EV_SENSE:
#if CONFIG_MOSAICO_AUTOMATIONS
            board_automation_sense(e.u.sense.evt);
#endif
            mosaico_rt_sense((mosaico_sense_evt_t)e.u.sense.evt);
            break;
        case EV_WIFI_CHANGE:
            mosaico_rt_wifi_change_result(
                    (mosaico_wifi_change_result_t)e.u.wifi_change.result);
            break;
        case EV_PAIRING:
            if (e.u.pairing.show) {
                if (!mosaico_rt_pairing_show(e.u.pairing.code, e.u.pairing.timeout_ms))
                    mosaico_hw_pairing_cancelled();
            } else {
                mosaico_rt_pairing_hide();
            }
            memset(&e, 0, sizeof(e));
            break;
        case EV_PRODUCT:
            if (e.u.product.type == MOSAICO_PRODUCT_EVENT_INVALIDATE) {
                atomic_store_explicit(&s_product_invalidate_pending, false,
                                      memory_order_release);
            }
            (void)mosaico_rt_product_dispatch(&e.u.product);
            break;
        }
    }
    board_voice_evt_t voice_event;
    while (s_voice_q != NULL && xQueueReceive(s_voice_q, &voice_event, 0) == pdTRUE) {
        mosaico_rt_voice_event(voice_event.status,
                             voice_event.detail[0] ? voice_event.detail : NULL);
    }
}

void board_ui_report_external_power(void)
{
    bool keep_awake = board_power_keep_awake();
#if CONFIG_MOSAICO_AUTOMATIONS
    board_automation_pump(keep_awake);
#endif
    /* Report the initial state once, even "unpowered" after a battery boot,
     * so the runtime can tell the first real plug-in from the startup state. */
    if (!s_keep_awake_reported || keep_awake != s_keep_awake) {
        s_keep_awake_reported = true;
        s_keep_awake = keep_awake;
        mosaico_rt_set_external_power(keep_awake);
    }

    /* The charge direction, sampled by board_power_keep_awake() above. */
    static bool charging_known;
    static bool charging;
    static int percent = -1;
    board_power_snapshot_t snapshot;
    if (board_power_get_snapshot(&snapshot)) {
        if (!charging_known || charging != snapshot.charging ||
            percent != (int)snapshot.state_of_charge) {
            charging_known = true;
            charging = snapshot.charging;
            percent = snapshot.state_of_charge;
            mosaico_rt_set_charging(charging, percent);
        }
    }
}

bool board_ui_ai_connecting(void)
{
    return atomic_load_explicit(&s_ai_connecting, memory_order_relaxed);
}

bool board_ui_init(void)
{
    /* Create every cross-task queue before registering a producer. */
    s_q = xQueueCreateWithCaps(16, sizeof(board_evt_t),
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_key_q = xQueueCreateWithCaps(8, sizeof(board_key_evt_t),
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_voice_q = xQueueCreateWithCaps(8, sizeof(board_voice_evt_t),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_q || !s_key_q) {
        ESP_LOGE(TAG, "事件队列分配失败");
        board_ui_deinit();
        return false;
    }
    if (!s_voice_q) {
        ESP_LOGW(TAG, "voice UI queue unavailable: voice status will be headless");
    }
    return true;
}

void board_ui_deinit(void)
{
    if (s_voice_q != NULL) {
        vQueueDeleteWithCaps(s_voice_q);
        s_voice_q = NULL;
    }
    if (s_key_q != NULL) {
        vQueueDeleteWithCaps(s_key_q);
        s_key_q = NULL;
    }
    if (s_q != NULL) {
        vQueueDeleteWithCaps(s_q);
        s_q = NULL;
    }
    atomic_store_explicit(&s_product_invalidate_pending, false,
                          memory_order_release);
}
