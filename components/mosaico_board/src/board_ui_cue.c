/* Owns: the UI cue and spoken-prompt playback worker.
 * Tested by: board_source_contracts (its source); hardware. */
/**
 * System UI cue and provisioning-prompt playback service.
 *
 * mosaico_hw_ui_cue() must never block the UI task, so cue requests are
 * queued to a small worker that reads the shared mosaico_core flash cue PCM
 * and plays it through the board voice-focus owner. While the continuous
 * product audio stream is focused (for example ambient white noise), cues are
 * instead mixed additively into the outgoing 20 ms periods by the stream
 * worker, so ambience never has to be preempted for a tick.
 *
 * Cues are strictly best-effort: a full queue, a busy voice response or a
 * mid-cue preemption drops or truncates the cue without ever failing the
 * caller. The user-facing enable switch lives in the runtime, which simply
 * stops calling the hook when sounds are off.
 */
#include "board_internal.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_opus_dec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mosaico_task_reaper.h"
#include "mosaico_ui_cue.h"

static const char *TAG = "board_ui_cue";

/* Espressif's codec component recommends about 20 KiB of decoder task stack.
 * Keep margin for the framing/playback calls; this task stack lives in PSRAM. */
#define UI_CUE_TASK_STACK_BYTES (24u * 1024u)
#define UI_CUE_TASK_PRIORITY 4u
#define UI_CUE_TASK_CORE 0
#define UI_CUE_QUEUE_DEPTH 6u
/* Old interaction cues are misleading after a backlog; provisioning prompts
 * have their own generation cancellation and are not subject to this limit. */
#define UI_CUE_QUEUE_EXPIRY_MS 600u
/* A cue parked behind a stalled product stream must not play much later. */
#define UI_CUE_MIX_EXPIRY_MS 600u
/* The startup identity is posted while board_voice_init is still taking codec
 * focus, so an immediate play is preempted after tens of ms. Let the startup
 * burst settle, then replay until the whole identity was actually written.
 * Unlike interaction cues, the boot identity has no deadline (see
 * cue_notice_expired), so a bounded wait here is correct rather than dropping
 * it. */
#define UI_CUE_BOOT_SETTLE_MS 1200u
#define UI_CUE_BOOT_RETRY_MS 500u
#define UI_CUE_BOOT_MAX_ATTEMPTS 10u
#define PROV_PROMPT_STATE_COUNT 5u
#define SPOKEN_PROMPT_HEADER_BYTES 16u
#define SPOKEN_PROMPT_SAMPLE_RATE_HZ 16000u
#define SPOKEN_PROMPT_FRAME_DURATION_MS 60u
#define SPOKEN_PROMPT_FRAME_SAMPLES 960u

#define DECLARE_PROMPT_ASSET(name)                                      \
    extern const uint8_t _binary_##name##_vop_start[];                  \
    extern const uint8_t _binary_##name##_vop_end[]

DECLARE_PROMPT_ASSET(zh_scan);
DECLARE_PROMPT_ASSET(zh_phone_connected);
DECLARE_PROMPT_ASSET(zh_connecting);
DECLARE_PROMPT_ASSET(zh_success);
DECLARE_PROMPT_ASSET(zh_failure);
DECLARE_PROMPT_ASSET(en_scan);
DECLARE_PROMPT_ASSET(en_phone_connected);
DECLARE_PROMPT_ASSET(en_connecting);
DECLARE_PROMPT_ASSET(en_success);
DECLARE_PROMPT_ASSET(en_failure);
DECLARE_PROMPT_ASSET(zh_reset_hold);
DECLARE_PROMPT_ASSET(zh_reset_cancelled);
DECLARE_PROMPT_ASSET(zh_xiaozhi_bound);
DECLARE_PROMPT_ASSET(en_reset_hold);
DECLARE_PROMPT_ASSET(en_reset_cancelled);
DECLARE_PROMPT_ASSET(en_xiaozhi_bound);

typedef struct {
    const uint8_t *start;
    const uint8_t *end;
} prompt_asset_t;

#define PROMPT_ASSET(name) {                                            \
    _binary_##name##_vop_start,                                         \
    _binary_##name##_vop_end                                            \
}

#if MOSAICO_WITH_WIFI_SETUP_UI
static const prompt_asset_t s_prompt_assets[2][PROV_PROMPT_STATE_COUNT] = {
    {
        PROMPT_ASSET(zh_scan), PROMPT_ASSET(zh_phone_connected),
        PROMPT_ASSET(zh_connecting), PROMPT_ASSET(zh_success),
        PROMPT_ASSET(zh_failure),
    },
    {
        PROMPT_ASSET(en_scan), PROMPT_ASSET(en_phone_connected),
        PROMPT_ASSET(en_connecting), PROMPT_ASSET(en_success),
        PROMPT_ASSET(en_failure),
    },
};
#else
static const prompt_asset_t s_prompt_assets[2][PROV_PROMPT_STATE_COUNT] = {0};
#endif
#if MOSAICO_WITH_XIAOZHI_SETUP_UI
#define LINK_PROMPT(name) PROMPT_ASSET(name)
#else
#define LINK_PROMPT(name) {NULL, NULL}
#endif

static const prompt_asset_t
s_system_prompt_assets[2][MOSAICO_SPOKEN_PROMPT_COUNT] = {
    {
        PROMPT_ASSET(zh_reset_hold), PROMPT_ASSET(zh_reset_cancelled),
        LINK_PROMPT(zh_xiaozhi_bound),
    },
    {
        PROMPT_ASSET(en_reset_hold), PROMPT_ASSET(en_reset_cancelled),
        LINK_PROMPT(en_xiaozhi_bound),
    },
};

typedef enum {
    AUDIO_NOTICE_CUE = 0,
    AUDIO_NOTICE_PROV_PROMPT,
    AUDIO_NOTICE_SYSTEM_PROMPT,
} audio_notice_kind_t;

typedef struct {
    uint8_t kind;
    uint8_t id;
    uint8_t lang_en;
    uint8_t reserved;
    uint32_t generation;
    TickType_t posted_tick;
} audio_notice_t;

/* Stream-mix slot control word: [31:16 generation][15:8 cue][0 active].
 * The UI-task poster replaces it; the single stream worker consumes it. */
static _Atomic uint32_t s_mix_ctrl;
static _Atomic uint32_t s_mix_post_tick;
static _Atomic uint32_t s_prompt_generation;
static _Atomic(QueueHandle_t) s_cue_queue;
static _Atomic bool s_service_ready;
static _Atomic bool s_boot_pending;
static int16_t *s_prompt_pcm;

static uint16_t read_le16(const uint8_t *data)
{
    return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

static uint32_t read_le32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static esp_err_t play_spoken_prompt(const prompt_asset_t *asset,
                                    uint32_t generation)
{
    const size_t asset_size = (size_t)((uintptr_t)asset->end -
                                       (uintptr_t)asset->start);
    const uint8_t *data = asset->start;
    if (asset_size < SPOKEN_PROMPT_HEADER_BYTES ||
            memcmp(data, "VOP1", 4) != 0 ||
            read_le16(data + 4) != SPOKEN_PROMPT_SAMPLE_RATE_HZ ||
            data[6] != SPOKEN_PROMPT_FRAME_DURATION_MS || data[7] != 1u) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    uint32_t samples_remaining = read_le32(data + 8);
    uint16_t skip_remaining = read_le16(data + 12);
    const uint16_t packet_count = read_le16(data + 14);
    if (samples_remaining == 0 || packet_count == 0) {
        return ESP_ERR_INVALID_SIZE;
    }

    if (s_prompt_pcm == NULL) {
        s_prompt_pcm = heap_caps_malloc(
                SPOKEN_PROMPT_FRAME_SAMPLES * sizeof(*s_prompt_pcm),
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_prompt_pcm == NULL) return ESP_ERR_NO_MEM;
    }

    esp_opus_dec_cfg_t decoder_config = ESP_OPUS_DEC_CONFIG_DEFAULT();
    decoder_config.sample_rate = SPOKEN_PROMPT_SAMPLE_RATE_HZ;
    decoder_config.channel = 1;
    decoder_config.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_60_MS;
    decoder_config.self_delimited = false;
    void *decoder = NULL;
    if (esp_opus_dec_open(&decoder_config, sizeof(decoder_config), &decoder) !=
            ESP_AUDIO_ERR_OK) {
        return ESP_FAIL;
    }

    esp_err_t result = ESP_OK;
    size_t offset = SPOKEN_PROMPT_HEADER_BYTES;
    for (uint16_t packet_index = 0;
         packet_index < packet_count && samples_remaining > 0;
         packet_index++) {
        if (atomic_load_explicit(&s_prompt_generation,
                                 memory_order_acquire) != generation) {
            result = ESP_ERR_INVALID_STATE;
            break;
        }
        if (offset + 2u > asset_size) {
            result = ESP_ERR_INVALID_SIZE;
            break;
        }
        const uint16_t packet_size = read_le16(data + offset);
        offset += 2u;
        if (packet_size == 0 || offset + packet_size > asset_size) {
            result = ESP_ERR_INVALID_SIZE;
            break;
        }

        esp_audio_dec_in_raw_t raw = {
            .buffer = (uint8_t *)(data + offset),
            .len = packet_size,
            .frame_recover = ESP_AUDIO_DEC_RECOVERY_NONE,
        };
        esp_audio_dec_out_frame_t output = {
            .buffer = (uint8_t *)s_prompt_pcm,
            .len = SPOKEN_PROMPT_FRAME_SAMPLES * sizeof(*s_prompt_pcm),
        };
        esp_audio_dec_info_t info = {0};
        esp_audio_err_t decode_error = esp_opus_dec_decode(
                decoder, &raw, &output, &info);
        offset += packet_size;
        if (decode_error != ESP_AUDIO_ERR_OK || raw.consumed != packet_size ||
                output.decoded_size == 0 ||
                (output.decoded_size % sizeof(*s_prompt_pcm)) != 0 ||
                info.sample_rate != SPOKEN_PROMPT_SAMPLE_RATE_HZ ||
                info.channel != 1 || info.bits_per_sample != 16) {
            result = ESP_FAIL;
            break;
        }

        size_t decoded_samples = output.decoded_size / sizeof(*s_prompt_pcm);
        size_t skip = skip_remaining < decoded_samples
                            ? skip_remaining
                            : decoded_samples;
        skip_remaining -= (uint16_t)skip;
        decoded_samples -= skip;
        size_t play_samples = decoded_samples < samples_remaining
                                    ? decoded_samples
                                    : samples_remaining;
        if (play_samples > 0) {
            result = board_voice_play_ui_cue_pcm(s_prompt_pcm + skip,
                                                  play_samples, NULL);
            if (result != ESP_OK) break;
            samples_remaining -= (uint32_t)play_samples;
        }
    }
    if (result == ESP_OK && samples_remaining != 0) {
        result = ESP_ERR_INVALID_SIZE;
    }
    esp_opus_dec_close(decoder);
    return result;
}

static uint32_t mix_ctrl_pack(uint16_t generation, uint8_t cue)
{
    return ((uint32_t)generation << 16) | ((uint32_t)cue << 8) | 1u;
}

static bool cue_notice_expired(const audio_notice_t *notice)
{
    if (notice == NULL || notice->id == (uint8_t)MOSAICO_UI_CUE_BOOT) {
        return false;
    }
    return (xTaskGetTickCount() - notice->posted_tick) >
           pdMS_TO_TICKS(UI_CUE_QUEUE_EXPIRY_MS);
}

static void ui_cue_task(void *argument)
{
    (void)argument;
    QueueHandle_t queue = atomic_load_explicit(&s_cue_queue,
                                               memory_order_acquire);
    audio_notice_t notice = {0};
    while (xQueueReceive(queue, &notice, portMAX_DELAY) == pdTRUE) {
        if (notice.kind == AUDIO_NOTICE_CUE) {
            const mosaico_ui_cue_t cue = (mosaico_ui_cue_t)notice.id;
            /* A flash cue is free to obtain, but it is still confusing when
             * replayed after a long spoken prompt has occupied the worker. */
            if (cue_notice_expired(&notice)) {
                ESP_LOGD(TAG, "stale cue %s dropped",
                         mosaico_ui_cue_name(cue));
                continue;
            }
            size_t total = 0;
            const int16_t *pcm = mosaico_ui_cue_pcm(cue, &total);
            if (pcm == NULL || total == 0) {
                continue;
            }
            const uint32_t expected_ms =
                    (uint32_t)((uint64_t)total * 1000u /
                               MOSAICO_UI_CUE_SAMPLE_RATE_HZ);
            const uint32_t queue_ms =
                    (uint32_t)((xTaskGetTickCount() - notice.posted_tick) *
                               portTICK_PERIOD_MS);
            /* The boot identity races codec focus during startup and is
             * preempted mid-play. Let the startup burst settle, then replay
             * until the whole identity was actually written; every other cue
             * plays once, truncation included, as documented best-effort. */
            const bool boot = cue == MOSAICO_UI_CUE_BOOT;
            if (boot) vTaskDelay(pdMS_TO_TICKS(UI_CUE_BOOT_SETTLE_MS));
            esp_err_t err;
            size_t played = 0;
            uint32_t play_ms = 0;
            unsigned attempts = 0;
            do {
                const uint32_t t0 = (uint32_t)xTaskGetTickCount();
                err = board_voice_play_ui_cue_pcm(pcm, total, &played);
                play_ms = (uint32_t)((xTaskGetTickCount() - t0) *
                                     portTICK_PERIOD_MS);
                attempts++;
                if (!boot || (err == ESP_OK && played == total)) break;
                vTaskDelay(pdMS_TO_TICKS(UI_CUE_BOOT_RETRY_MS));
            } while (attempts < UI_CUE_BOOT_MAX_ATTEMPTS);
            /* Latency instrumentation is bench material, not a fault: keep it
             * at DEBUG so a normal product log is not flooded with one WARN
             * per successfully played cue. A cue that actually failed is the
             * event worth surfacing, so that line carries WARN instead. */
            ESP_LOGD(TAG,
                     "LAT cue %u flash queue=%ums play=%ums/%ums att=%u err=%d",
                     (unsigned)cue, (unsigned)queue_ms, (unsigned)play_ms,
                     (unsigned)expected_ms, attempts, (int)err);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "cue %s dropped: %s",
                         mosaico_ui_cue_name(cue), esp_err_to_name(err));
            }
        } else if (notice.kind == AUDIO_NOTICE_PROV_PROMPT &&
                   notice.id < PROV_PROMPT_STATE_COUNT) {
            const prompt_asset_t *asset =
                    &s_prompt_assets[notice.lang_en ? 1 : 0][notice.id];
            esp_err_t err = play_spoken_prompt(asset, notice.generation);
            if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
                ESP_LOGD(TAG, "provisioning prompt %u dropped: %s",
                         (unsigned)notice.id, esp_err_to_name(err));
            }
        } else if (notice.kind == AUDIO_NOTICE_SYSTEM_PROMPT &&
                   notice.id < (uint8_t)MOSAICO_SPOKEN_PROMPT_COUNT) {
            const prompt_asset_t *asset =
                    &s_system_prompt_assets[notice.lang_en ? 1 : 0][notice.id];
            esp_err_t err = play_spoken_prompt(asset, notice.generation);
            if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
                ESP_LOGD(TAG, "system prompt %u dropped: %s",
                         (unsigned)notice.id, esp_err_to_name(err));
            }
        }
    }
    mosaico_task_reap_current_with_caps();
}

bool board_ui_cue_init(void)
{
    if (atomic_load_explicit(&s_service_ready, memory_order_acquire)) {
        return true;
    }
    QueueHandle_t queue = xQueueCreateWithCaps(
            UI_CUE_QUEUE_DEPTH, sizeof(audio_notice_t),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (queue == NULL) {
        ESP_LOGW(TAG, "cue service resources unavailable");
        return false;
    }
    atomic_store_explicit(&s_cue_queue, queue, memory_order_release);
    if (xTaskCreatePinnedToCoreWithCaps(ui_cue_task, "mosaico_ui_cue",
                                        UI_CUE_TASK_STACK_BYTES, NULL,
                                        UI_CUE_TASK_PRIORITY, NULL,
                                        UI_CUE_TASK_CORE,
                                        MALLOC_CAP_SPIRAM |
                                        MALLOC_CAP_8BIT) != pdPASS) {
        atomic_store_explicit(&s_cue_queue, NULL, memory_order_release);
        vQueueDeleteWithCaps(queue);
        ESP_LOGW(TAG, "cue worker creation failed");
        return false;
    }
    atomic_store_explicit(&s_service_ready, true, memory_order_release);
    if (atomic_exchange_explicit(&s_boot_pending, false,
                                 memory_order_acq_rel)) {
        board_ui_cue_post((uint8_t)MOSAICO_UI_CUE_BOOT);
    }
    return true;
}

void board_ui_cue_post(uint8_t cue)
{
    if (cue >= (uint8_t)MOSAICO_UI_CUE_COUNT) {
        return;
    }
    if (!atomic_load_explicit(&s_service_ready, memory_order_acquire)) {
        /* Runtime enters the brand screen before the codec service exists.
         * Retain only that one intentional pre-init request. The runtime
         * preference gate has already decided whether it is allowed. */
        if (cue == (uint8_t)MOSAICO_UI_CUE_BOOT) {
            atomic_store_explicit(&s_boot_pending, true,
                                  memory_order_release);
        }
        return;
    }
    if (board_product_audio_stream_is_open() &&
            board_product_audio_focused()) {
        /* Ambient stream owns the speaker: hand the cue to its mixer. The
         * generation counter makes a rapid replacement unambiguous. */
        uint32_t previous = atomic_load_explicit(&s_mix_ctrl,
                                                 memory_order_relaxed);
        uint16_t generation = (uint16_t)((previous >> 16) + 1u);
        if (generation == 0) generation = 1;
        atomic_store_explicit(&s_mix_post_tick,
                              (uint32_t)xTaskGetTickCount(),
                              memory_order_relaxed);
        atomic_store_explicit(&s_mix_ctrl, mix_ctrl_pack(generation, cue),
                              memory_order_release);
        return;
    }
    QueueHandle_t queue = atomic_load_explicit(&s_cue_queue,
                                               memory_order_acquire);
    audio_notice_t notice = {
        .kind = AUDIO_NOTICE_CUE,
        .id = cue,
        .posted_tick = xTaskGetTickCount(),
    };
    if (queue == NULL || xQueueSend(queue, &notice, 0) != pdTRUE) {
        ESP_LOGD(TAG, "cue queue full; %s dropped",
                 mosaico_ui_cue_name((mosaico_ui_cue_t)cue));
    }
}

void board_prov_prompt_post(uint8_t step, bool lang_en)
{
    if (!atomic_load_explicit(&s_service_ready, memory_order_acquire) ||
            step >= PROV_PROMPT_STATE_COUNT) {
        return;
    }
    const uint32_t generation = atomic_fetch_add_explicit(
            &s_prompt_generation, 1u, memory_order_acq_rel) + 1u;
    audio_notice_t notice = {
        .kind = AUDIO_NOTICE_PROV_PROMPT,
        .id = step,
        .lang_en = lang_en ? 1u : 0u,
        .generation = generation,
        .posted_tick = xTaskGetTickCount(),
    };
    QueueHandle_t queue = atomic_load_explicit(&s_cue_queue,
                                               memory_order_acquire);
    if (queue == NULL || xQueueSend(queue, &notice, 0) != pdTRUE) {
        ESP_LOGD(TAG, "provisioning prompt queue full; step %u dropped",
                 (unsigned)step);
    }
}

void board_spoken_prompt_post(mosaico_spoken_prompt_t prompt, bool lang_en)
{
    if (!atomic_load_explicit(&s_service_ready, memory_order_acquire) ||
            (unsigned)prompt >= (unsigned)MOSAICO_SPOKEN_PROMPT_COUNT) {
        return;
    }
    const uint32_t generation = atomic_fetch_add_explicit(
            &s_prompt_generation, 1u, memory_order_acq_rel) + 1u;
    audio_notice_t notice = {
        .kind = AUDIO_NOTICE_SYSTEM_PROMPT,
        .id = (uint8_t)prompt,
        .lang_en = lang_en ? 1u : 0u,
        .generation = generation,
        .posted_tick = xTaskGetTickCount(),
    };
    QueueHandle_t queue = atomic_load_explicit(&s_cue_queue,
                                               memory_order_acquire);
    if (queue == NULL || xQueueSend(queue, &notice, 0) != pdTRUE) {
        ESP_LOGD(TAG, "system prompt queue full; prompt %u dropped",
                 (unsigned)prompt);
    }
}

void board_spoken_prompt_cancel(void)
{
    atomic_fetch_add_explicit(&s_prompt_generation, 1u,
                              memory_order_acq_rel);
}

void board_ui_cue_mix_period(int16_t *samples, size_t sample_count)
{
    /* Single consumer: only the product-stream worker advances the cursor. */
    static uint32_t s_active_ctrl;
    static size_t s_position;

    uint32_t ctrl = atomic_load_explicit(&s_mix_ctrl, memory_order_acquire);
    if ((ctrl & 1u) == 0u || samples == NULL || sample_count == 0) return;
    if (ctrl != s_active_ctrl) {
        s_active_ctrl = ctrl;
        s_position = 0;
        TickType_t posted = (TickType_t)atomic_load_explicit(
                &s_mix_post_tick, memory_order_relaxed);
        if ((uint32_t)((xTaskGetTickCount() - posted) * portTICK_PERIOD_MS) >
                UI_CUE_MIX_EXPIRY_MS) {
            /* Stale request from a stall; drop it instead of playing late. */
            atomic_compare_exchange_strong_explicit(
                    &s_mix_ctrl, &ctrl, 0u,
                    memory_order_acq_rel, memory_order_acquire);
            return;
        }
    }

    mosaico_ui_cue_t cue = (mosaico_ui_cue_t)((ctrl >> 8) & 0xffu);
    size_t mixed = mosaico_ui_cue_mix(cue, MOSAICO_UI_CUE_SAMPLE_RATE_HZ,
                                    s_position, samples, sample_count);
    s_position += mixed;
    if (mixed < sample_count) {
        /* Cue finished inside this period; release the slot unless a newer
         * post already replaced it. */
        atomic_compare_exchange_strong_explicit(
                &s_mix_ctrl, &ctrl, 0u,
                memory_order_acq_rel, memory_order_acquire);
    }
}
