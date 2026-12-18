/* Network callbacks only copy a bounded envelope. The media task owns TLS,
 * Ogg state and its product-stream handle until it closes the stream. */
#include "sdkconfig.h"
#include "board_voice_media.h"
#include "board_camera_mcp.h"
#include "mosaico_runtime_board.h"
#include <stdatomic.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
static portMUX_TYPE display_lock = portMUX_INITIALIZER_UNLOCKED;
static atomic_uint stream_handle;
static atomic_uint stream_generation;
static char display_text[160];
static bool display_changed, display_notification;
static atomic_uint epoch;
static unsigned display_epoch;

static void publish(bool notification, const char *s, unsigned generation)
{
    portENTER_CRITICAL(&display_lock);
    if (generation != atomic_load(&epoch)) {
        portEXIT_CRITICAL(&display_lock);
        return;
    }
    strlcpy(display_text, s, sizeof display_text);
    display_epoch = generation;
    display_notification = notification;
    display_changed = true;
    portEXIT_CRITICAL(&display_lock);
}

void board_voice_media_pump(void)
{
    portENTER_CRITICAL(&display_lock);
    char text[sizeof display_text];
    bool notify = display_notification;
    bool changed = display_changed;
    if (display_epoch != atomic_load(&epoch)) {
        changed = true;
        display_epoch = atomic_load(&epoch);
        display_text[0] = 0;
    }
    if (changed) memcpy(text, display_text, sizeof text);
    display_changed = false;
    portEXIT_CRITICAL(&display_lock);
    if (changed) mosaico_rt_voice_media(notify, text);
}

bool board_voice_media_interrupted(uint32_t stream)
{
    return stream && stream == atomic_load(&stream_handle) &&
           atomic_load(&stream_generation) != atomic_load(&epoch);
}

void board_voice_media_cancel(void)
{
    atomic_fetch_add(&epoch, 1);
#if CONFIG_MOSAICO_CAMERA_MCP
    board_camera_cancel_pending();
#endif
}

#if CONFIG_MOSAICO_VOICE_NOTIFY
#include "board_notify_ogg.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_opus_dec.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "mosaico_board_product.h"
#include "mosaico_task_reaper.h"
#include <math.h>
#include <stdlib.h>

#define PERIOD MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES
#define MAX_SECONDS 180
typedef struct {
    unsigned generation;
    char json[6145];
    char url[768];
    struct { unsigned ms; char text[160]; } lines[24];
    unsigned line, count;
    board_ogg_state_t ogg;
    uint8_t page[65307];
    int16_t decoded[1920];
    int16_t block[PERIOD];
    unsigned partial, written;
    esp_http_client_handle_t http;
    mosaico_board_product_audio_stream_t stream;
    void *decoder;
    int64_t deadline;
} notification_t;

static atomic_bool running;
static atomic_bool stopping;

static bool current(const notification_t *n)
{
    return !atomic_load(&stopping) && atomic_load(&epoch) == n->generation &&
           esp_timer_get_time() < n->deadline;
}

static bool trusted_url(const char *url)
{
    const char *host = CONFIG_MOSAICO_NOTIFY_DOMAIN;
    if (!url || strncmp(url, "https://", 8) || strpbrk(url, " \t\r\n\\") || !*host) return false;
    const char *p = url + 8;
    size_t len = strcspn(p, "/?#");
    size_t suffix = strlen(host);
    if (len < suffix || (len != suffix && p[len - suffix - 1] != '.') || p[len] != '/') return false;
    for (size_t i = 0; i < len; ++i)
        if (!((p[i] >= 'a' && p[i] <= 'z') || (p[i] >= '0' && p[i] <= '9') ||
              p[i] == '-' || p[i] == '.')) return false;
    return !memcmp(p + len - suffix, host, suffix);
}

static bool parse(notification_t *n)
{
    cJSON *root = cJSON_ParseWithOpts(n->json, NULL, true);
    const char *url = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "audio_url"));
    const cJSON *lines = cJSON_GetObjectItemCaseSensitive(root, "subtitles");
    bool ok = trusted_url(url) && strlen(url) < sizeof n->url && (!lines || cJSON_IsArray(lines));
    if (ok) strcpy(n->url, url);
    const cJSON *item;
    cJSON_ArrayForEach(item, lines) {
        if (n->count == 24) break;
        const cJSON *at = cJSON_GetObjectItemCaseSensitive(item, "start_ms");
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "text"));
        if (!text || !*text || strlen(text) >= sizeof n->lines[0].text || !cJSON_IsNumber(at) ||
            !isfinite(at->valuedouble) || at->valuedouble != at->valueint ||
            at->valueint < 0 || at->valueint > MAX_SECONDS * 1000) continue;
        unsigned pos = n->count++;
        while (pos && n->lines[pos - 1].ms > (unsigned)at->valueint) {
            n->lines[pos] = n->lines[pos - 1];
            pos--;
        }
        n->lines[pos].ms = at->valueint;
        strcpy(n->lines[pos].text, text);
    }
    cJSON_Delete(root);
    return ok;
}

static bool position(notification_t *n, bool *drained)
{
    mosaico_board_product_audio_stream_snapshot_t snapshot;
    if (!current(n) || !mosaico_board_product_audio_stream_snapshot(n->stream, &snapshot) ||
        !snapshot.valid || snapshot.preemptions || snapshot.state == MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_SUSPENDED)
        return false;
    unsigned played = n->written > snapshot.queued_samples ? n->written - snapshot.queued_samples : 0;
    if (played) {
        while (n->line < n->count && n->lines[n->line].ms <= played / 16)
            publish(true, n->lines[n->line++].text, n->generation);
    }
    if (drained) *drained = snapshot.queued_samples == 0;
    return true;
}

static bool write_period(notification_t *n)
{
    if (!current(n) || n->written >= MAX_SECONDS * 16000) return false;
    if (!n->stream) {
        if (!board_voice_media_idle() || mosaico_board_product_audio_stream_open(&n->stream) != ESP_OK)
            return false;
        atomic_store(&stream_generation, n->generation);
        atomic_store(&stream_handle, n->stream);
        publish(true, "语音通知", n->generation);
    }
    if (!current(n) || mosaico_board_product_audio_stream_write(n->stream, n->block, PERIOD, 100) != ESP_OK)
        return false;
    n->partial = 0;
    n->written += PERIOD;
    return position(n, NULL);
}

static bool decode(void *ctx, const uint8_t *p, size_t len, unsigned ms)
{
    notification_t *n = ctx;
    esp_audio_dec_in_raw_t in = {.buffer = (uint8_t *)p, .len = len, .frame_recover = ESP_AUDIO_DEC_RECOVERY_NONE};
    esp_audio_dec_out_frame_t out = {.buffer = (uint8_t *)n->decoded, .len = sizeof n->decoded};
    esp_audio_dec_info_t info = {0};
    if (!current(n) || esp_opus_dec_decode(n->decoder, &in, &out, &info) != ESP_AUDIO_ERR_OK ||
        in.consumed != len || out.decoded_size != ms * 32 || out.decoded_size > sizeof n->decoded ||
        info.channel != 1 || info.sample_rate != 16000 || info.bits_per_sample != 16) return false;
    for (unsigned i = 0; i < ms * 16; ++i) {
        n->block[n->partial++] = n->decoded[i];
        if (n->partial == PERIOD && !write_period(n)) return false;
    }
    return true;
}

static bool read_exact(notification_t *n, uint8_t *p, size_t bytes)
{
    while (bytes) {
        if (!current(n)) return false;
        int got = esp_http_client_read(n->http, (char *)p, bytes > 2048 ? 2048 : bytes);
        if (got <= 0) return false;
        p += got;
        bytes -= got;
    }
    return true;
}

static void play(notification_t *n)
{
    if (!current(n) || !parse(n)) return;
    esp_http_client_config_t config = {.url = n->url, .method = HTTP_METHOD_GET, .disable_auto_redirect = true,
                                      .timeout_ms = 5000, .crt_bundle_attach = esp_crt_bundle_attach};
    n->http = esp_http_client_init(&config);
    if (!n->http || esp_http_client_open(n->http, 0) != ESP_OK || !current(n)) return;
    const unsigned limit = 2 * 1024 * 1024;
    int64_t length = esp_http_client_fetch_headers(n->http);
    if (length < 0 || length > limit || esp_http_client_get_status_code(n->http) != 200) return;
    if (esp_http_client_set_timeout_ms(n->http, 1200) != ESP_OK) return;
    esp_opus_dec_cfg_t cfg = ESP_OPUS_DEC_CONFIG_DEFAULT();
    cfg.sample_rate = 16000;
    cfg.channel = 1;
    cfg.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_120_MS;
    cfg.self_delimited = false;
    if (esp_opus_dec_open(&cfg, sizeof cfg, &n->decoder) != ESP_AUDIO_ERR_OK) return;
    unsigned total = 0;
    while (!n->ogg.eos) {
        if (!read_exact(n, n->page, 27) || memcmp(n->page, "OggS", 4)) return;
        unsigned segments = n->page[26];
        if (!read_exact(n, n->page + 27, segments)) return;
        size_t size = 0;
        for (unsigned i = 0; i < segments; ++i) size += n->page[27 + i];
        total += 27 + segments + size;
        if (total > limit || !read_exact(n, n->page + 27 + segments, size) ||
            !board_ogg_page(&n->ogg, n->page, 27 + segments + size, decode, n)) return;
    }
    char extra;
    if (esp_http_client_read(n->http, &extra, 1) != 0 || !esp_http_client_is_complete_data_received(n->http)) return;
    while (n->partial || n->written < PERIOD * MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIME_PERIODS) {
        memset(n->block + n->partial, 0, (PERIOD - n->partial) * sizeof(int16_t));
        if (!write_period(n)) return;
    }
    bool drained = false;
    while (position(n, &drained) && !drained) vTaskDelay(pdMS_TO_TICKS(10));
    if (drained) vTaskDelay(pdMS_TO_TICKS(20));
}

static void worker(void *arg)
{
    notification_t *n = arg;
    play(n);
    if (n->stream) {
        publish(true, "", n->generation);
        if (mosaico_board_product_audio_stream_close(n->stream) == ESP_ERR_TIMEOUT)
            (void)mosaico_board_product_audio_stream_close(n->stream);
        atomic_store(&stream_handle, 0);
    }
    if (n->decoder) esp_opus_dec_close(n->decoder);
    if (n->http) esp_http_client_cleanup(n->http);
    free(n);
    atomic_store(&running, false);
    mosaico_task_reap_current_with_caps();
}
#endif

void board_voice_media_init(void)
{
#if CONFIG_MOSAICO_VOICE_NOTIFY
    atomic_store(&stopping, false);
#endif
}

void board_voice_media_receive(bool notification, const char *text, size_t len)
{
    if (!text || !len) return;
    if (!notification) {
        if (len < 32) publish(false, text, atomic_load(&epoch));
        return;
    }
#if CONFIG_MOSAICO_VOICE_NOTIFY
    unsigned generation = atomic_load(&epoch);
    if (len > 6144 || atomic_load(&stopping) || !board_voice_media_idle() || atomic_exchange(&running, true))
        return;
    notification_t *n = heap_caps_calloc(1, sizeof *n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (n) {
        memcpy(n->json, text, len);
        n->generation = generation;
        n->deadline = esp_timer_get_time() + (MAX_SECONDS + 15) * 1000000LL;
        if (current(n) && xTaskCreateWithCaps(worker, "xz_notify", 12288, n, 4, NULL,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) return;
        free(n);
    }
    atomic_store(&running, false);
#endif
}

bool board_voice_media_shutdown(uint32_t timeout_ms)
{
#if CONFIG_MOSAICO_VOICE_NOTIFY
    atomic_store(&stopping, true);
    board_voice_media_cancel();
    const int64_t deadline = esp_timer_get_time() + timeout_ms * 1000LL;
    while (atomic_load(&running)) {
        if (esp_timer_get_time() >= deadline) return false;
        vTaskDelay(1);
    }
#else
    (void)timeout_ms;
#endif
    return true;
}
