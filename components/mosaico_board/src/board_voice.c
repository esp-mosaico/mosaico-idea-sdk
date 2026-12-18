/* Owns: the voice bridge's lifecycle and its turn mutex.
 * Tested by: board_voice_manual_turn (compiles it), board_source_contracts,
 * voice_source_contracts; hardware. */
/**
 * Narrow bridge between the hardware/UI board layer and mosaico_voice.
 *
 * mosaico_voice never depends on the UI or the BSP. Status is copied into the
 * board's dedicated voice queue, and decoded PCM is handed back to the sole
 * board audio owner.
 *
 * This file owns the bridge's lifecycle and its turn mutex: init starts
 * mosaico_voice and publishes the product policy it retained; shutdown
 * retires every owner. The turn arbiter is board_voice_turn.c, the
 * voice-to-runtime status bridge board_voice_status.c, and the PCM that
 * shares the codec with a voice turn board_voice_playback.c;
 * private/board_voice_internal.h holds what they share.
 */
#include "board_internal.h"
#include "board_automation.h"
#include "board_camera_mcp.h"
#include "board_voice_media.h"
#include "board_playback_reference.h"
#include "board_product_stream_playback_admission.h"
#include "board_voice_conversation.h"
#include "board_voice_playback_claim.h"
#include "board_voice_wake_admission.h"
#include "board_voice_internal.h"

#include <stdatomic.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"
#include "mosaico_voice.h"
#include "mosaico_wake.h"

static const char *TAG = "board_voice";

static StaticSemaphore_t s_turn_lock_storage;
static SemaphoreHandle_t s_turn_lock;
/* Set once by board_voice_init(); the UI, started before it, reads false
 * until then. */
static atomic_bool s_claw_owns_ai;

bool board_voice_claw_owns_ai(void)
{
    return atomic_load_explicit(&s_claw_owns_ai, memory_order_acquire);
}

static esp_err_t register_system_and_product_tools(struct esp_mcp_s *engine, void *context)
{
#if CONFIG_MOSAICO_DEVICE_MCP
    esp_err_t device_err = board_device_mcp_register(engine);
    if (device_err != ESP_OK) return device_err;
#endif
#if CONFIG_MOSAICO_SYSTEM_SCHEDULER
    esp_err_t err = board_schedule_mcp_register(engine);
    if (err != ESP_OK) return err;
#endif
#if CONFIG_MOSAICO_SEARCH_TAVILY || CONFIG_MOSAICO_SEARCH_FIRECRAWL
    esp_err_t search_err = board_search_mcp_register(engine);
    if (search_err != ESP_OK) return search_err;
#endif
#if CONFIG_MOSAICO_CAMERA_MCP
    esp_err_t camera_err = board_camera_mcp_register(engine);
    if (camera_err != ESP_OK) return camera_err;
#endif
#if CONFIG_MOSAICO_AUTOMATIONS
    esp_err_t automation_err = board_automation_register(engine);
    if (automation_err != ESP_OK) return automation_err;
#endif
    const mosaico_board_mcp_config_t *product = context;
    return product && product->register_tools
            ? product->register_tools(engine, product->user_context) : ESP_OK;
}

bool turn_lock_take(void)
{
    return s_turn_lock != NULL &&
           xSemaphoreTake(s_turn_lock, portMAX_DELAY) == pdTRUE;
}

void turn_lock_give(void)
{
    xSemaphoreGive(s_turn_lock);
}

bool board_voice_init(const mosaico_board_mcp_config_t *mcp_config,
                      mosaico_board_ai_provider_t provider)
{
    if (s_turn_lock == NULL) {
        s_turn_lock = xSemaphoreCreateMutexStatic(&s_turn_lock_storage);
    }
    if (s_turn_lock == NULL || !turn_lock_take()) {
        ESP_LOGE(TAG, "voice turn owner lock is unavailable");
        return false;
    }
    s_turn_owner = BOARD_VOICE_TURN_NONE;
    s_voice_turn_busy = false;
    s_wake_barge_allowed = false;
    s_physical_replaced_automatic = false;
    s_realtime_barge_request_id = 0;
    s_realtime_followup_token = 0;
    s_realtime_followup_expiry_pending = false;
    s_realtime_barge_playback_cancelled = false;
    s_conversation = (board_voice_conversation_t) {0};
    s_handsfree_origin = BOARD_VOICE_WAKE_ORIGIN_KEYWORD;
    atomic_store_explicit(&s_voice_response_active, false,
                          memory_order_release);
    s_playback_claim = (board_voice_playback_claim_t) {0};
    s_product_effect_reference_claim =
            (board_voice_playback_claim_t) {0};
    atomic_store_explicit(&s_voice_playback_epoch,
                          BOARD_AUDIO_PLAYBACK_EPOCH_INVALID,
                          memory_order_release);
    atomic_store_explicit(&s_voice_playback_tts_generation, 0,
                          memory_order_release);
    s_product_stream_admission =
            (board_product_stream_playback_admission_t) {0};
    board_audio_cancel_product_effect_reference_tail();
    atomic_store_explicit(&s_playback_reference.sources, 0,
                          memory_order_release);
    apply_playback_reference(false, NULL);
    mosaico_wake_set_voice_ready(false);
    mosaico_wake_set_manual_turn_ready(false);
    atomic_store_explicit(&s_turn_lock_ready, true, memory_order_release);
    turn_lock_give();
#ifdef ESP_PLATFORM
    board_voice_media_init();
#endif
    if (!board_product_audio_service_init()) {
        ESP_LOGW(TAG, "continuous product audio is unavailable");
    }
    board_product_audio_focus_changed(true);
    atomic_store_explicit(&s_claw_owns_ai, provider == MOSAICO_BOARD_AI_PROVIDER_CLAW,
                          memory_order_release);
    if (provider == MOSAICO_BOARD_AI_PROVIDER_CLAW) {
        /* Claw owns the network conversation in this mode. Keep the board's
         * audio and product playback services alive, but do not create a
         * second XiaoZhi transport or expose its wake/PTT gates. */
        ESP_LOGI(TAG, "AI provider is Claw; XiaoZhi voice transport disabled");
        return true;
    }
    const mosaico_voice_config_t config = {
        .play_pcm_tagged = play_pcm,
#ifdef ESP_PLATFORM
        .media_event = board_voice_media_receive,
#endif
        .status_changed = status_changed,
        .register_mcp_tools = register_system_and_product_tools,
        .mcp_ctx = (void *)mcp_config,
    };
    esp_err_t err = mosaico_voice_init(&config);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "voice initialization failed: %s", esp_err_to_name(err));
        /* Product ambient audio remains available offline. It shares the
         * codec focus owner, not the XiaoZhi network lifecycle. */
        return false;
    }
    if (!turn_lock_take()) {
        (void)mosaico_voice_shutdown(1000);
        return false;
    }
    update_wake_gate_locked(mosaico_voice_is_ready());
    update_product_audio_focus_locked();
    turn_lock_give();
    mosaico_voice_network_changed(board_network_is_online());
    return true;
}

bool board_voice_media_idle(void)
{
    if (!s_turn_lock || xSemaphoreTake(s_turn_lock, 0) != pdTRUE) return false;
    bool idle = voice_service_ready_locked() && !s_voice_turn_busy &&
                s_turn_owner == BOARD_VOICE_TURN_NONE && !atomic_load(&s_voice_response_active);
    turn_lock_give();
    return idle;
}

bool board_voice_shutdown(uint32_t timeout_ms)
{
    if (turn_lock_take()) {
        /* Closing readiness under the same lock used by stream admission
         * prevents a final PCM period from crossing the shutdown boundary.
         * update_product_audio_focus_locked() also keeps every later callback
         * focused=false while shutdown is in progress. */
        atomic_store_explicit(&s_turn_lock_ready, false,
                              memory_order_release);
        atomic_store_explicit(&s_voice_playback_epoch,
                              BOARD_AUDIO_PLAYBACK_EPOCH_INVALID,
                              memory_order_release);
        atomic_store_explicit(&s_voice_playback_tts_generation, 0,
                              memory_order_release);
        s_realtime_barge_playback_cancelled = false;
        mosaico_wake_set_voice_ready(false);
        mosaico_wake_set_manual_turn_ready(false);
        mosaico_voice_cancel_turn();
        release_turn_locked(true);
        cancel_conversation_locked();
        board_voice_playback_claim_invalidate(&s_playback_claim);
        cancel_product_effect_reference_locked();
        turn_lock_give();
    } else {
        const uint32_t realtime_followup_token =
                s_realtime_followup_token;
        s_realtime_followup_token = 0;
        if (realtime_followup_token != 0) {
            (void)mosaico_voice_realtime_followup_expire(
                    realtime_followup_token);
        }
        atomic_store_explicit(&s_turn_lock_ready, false,
                              memory_order_release);
        atomic_store_explicit(&s_voice_playback_epoch,
                              BOARD_AUDIO_PLAYBACK_EPOCH_INVALID,
                              memory_order_release);
        atomic_store_explicit(&s_voice_playback_tts_generation, 0,
                              memory_order_release);
        s_realtime_barge_request_id = 0;
        s_realtime_barge_playback_cancelled = false;
        board_audio_cancel_product_effect_reference_tail();
        set_playback_reference(BOARD_PLAYBACK_REFERENCE_PRODUCT_EFFECT, false);
        set_playback_reference(BOARD_PLAYBACK_REFERENCE_VOICE, false);
        s_wake_barge_allowed = false;
        atomic_store_explicit(&s_voice_response_active, false,
                              memory_order_release);
        mosaico_wake_cancel_turn();
        board_product_audio_focus_changed(false);
    }
    board_network_set_realtime(false);
    board_audio_barge_in();
#if CONFIG_MOSAICO_VOICE_NOTIFY
    bool media_stopped = board_voice_media_shutdown(timeout_ms);
    if (!media_stopped) ESP_LOGW(TAG, "Notification worker still draining");
#endif
    bool product_audio_stopped = board_product_audio_shutdown();
    if (!product_audio_stopped) {
        ESP_LOGE(TAG, "Product audio stream did not stop cleanly");
    }
    esp_err_t err = mosaico_voice_shutdown(timeout_ms);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "voice shutdown failed: %s", esp_err_to_name(err));
        return false;
    }
#if CONFIG_MOSAICO_VOICE_NOTIFY
    return media_stopped && product_audio_stopped;
#else
    return product_audio_stopped;
#endif
}

uint32_t board_voice_stack_min_free_bytes(void)
{
    return mosaico_voice_stack_min_free_bytes();
}
