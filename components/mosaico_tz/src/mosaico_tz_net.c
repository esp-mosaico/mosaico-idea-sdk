// SPDX-License-Identifier: Apache-2.0
#ifndef ESP_PLATFORM
#define _POSIX_C_SOURCE 200809L
#endif

#include "mosaico_tz_net.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#else
#include <pthread.h>
#include <time.h>
#endif

#define TZ_RESPONSE_CAP     4096u
#define TZ_HTTP_TIMEOUT_MS  4000
#define TZ_ONLINE_DELAY_MS  2000u
#define TZ_SSID_COOLDOWN_MS 30000u
#define TZ_MAX_RETRIES      3u

enum {
    PH_IDLE = 0,
    PH_RUNNING,
    PH_READY,
    PH_CANCELLED,
};

typedef struct {
    bool ok;
    bool geo_ok;
    bool overflow;
    uint8_t idx;
    int16_t custom_min;
    mosaico_geo_t geo;
    size_t used;
    char body[TZ_RESPONSE_CAP + 1u];
} tz_job_t;

/* Keyless HTTPS endpoints sorted by payload compactness and reliability.
 * ipwho.is & api.ip.sb return both IANA ID and exact UTC offset in seconds;
 * api.ipapi.is works directly from mainland China egress IPs as fallback. */
static const char *const k_endpoints[] = {
    "https://ipwho.is/?fields=success,latitude,longitude,city,country_code,timezone",
    "https://api.ip.sb/geoip",
    "https://get.geojs.io/v1/ip/geo.json",
    "https://api.ipapi.is/",
};

static _Atomic int s_phase = PH_IDLE;
static _Atomic int s_state = MOSAICO_TZ_NET_IDLE;
static _Atomic bool s_force_offline = false;
static tz_job_t *s_result = NULL;
static mosaico_geo_t s_geo;
static char s_user_agent[64] = "Mosaico-Idea-SDK/1.0";

#ifdef ESP_PLATFORM
static StaticSemaphore_t s_geo_mtx_buf;
static SemaphoreHandle_t s_geo_mtx = NULL;
static void geo_lock_init(void)
{
    if (!s_geo_mtx) s_geo_mtx = xSemaphoreCreateMutexStatic(&s_geo_mtx_buf);
}
static void geo_lock(void)
{
    geo_lock_init();
    if (s_geo_mtx) (void)xSemaphoreTake(s_geo_mtx, portMAX_DELAY);
}
static void geo_unlock(void)
{
    if (s_geo_mtx) (void)xSemaphoreGive(s_geo_mtx);
}
static void job_free(tz_job_t *job)
{
    if (job) heap_caps_free(job);
}
#else
static pthread_mutex_t s_geo_mtx = PTHREAD_MUTEX_INITIALIZER;
static void geo_lock_init(void) {}
static void geo_lock(void) { (void)pthread_mutex_lock(&s_geo_mtx); }
static void geo_unlock(void) { (void)pthread_mutex_unlock(&s_geo_mtx); }
static void job_free(tz_job_t *job) { free(job); }
#endif

static bool s_auto_done = false;
static bool s_ever_succeeded = false;
static bool s_was_online = false;
static uint8_t s_retries = 0u;
static uint32_t s_next_try_ms = 0u;
static uint32_t s_last_attempt_ms = 0u;
static char s_last_ssid[33];

static bool due(uint32_t now, uint32_t target)
{
    return target == 0u || (int32_t)(now - target) >= 0;
}

static uint32_t deadline_after(uint32_t now, uint32_t delay_ms)
{
    uint32_t t = now + delay_ms;
    return (t == 0u) ? 1u : t;
}

static bool is_offline(void)
{
    if (atomic_load_explicit(&s_force_offline, memory_order_acquire)) return true;
#ifndef ESP_PLATFORM
    const char *env = getenv("MOSAICO_TZ_OFFLINE_TEST");
    if (env && env[0]) return true;
#endif
    return false;
}

static const char *active_user_agent(void)
{
    return s_user_agent[0] ? s_user_agent : "Mosaico-Idea-SDK/1.0";
}

#ifdef ESP_PLATFORM
static esp_err_t on_http_event(esp_http_client_event_t *ev)
{
    tz_job_t *job = (tz_job_t *)ev->user_data;
    if (atomic_load_explicit(&s_phase, memory_order_acquire) == PH_CANCELLED) return ESP_FAIL;
    if (ev->event_id == HTTP_EVENT_ON_DATA) {
        if (ev->data_len < 0 || (size_t)ev->data_len > TZ_RESPONSE_CAP - job->used) {
            job->overflow = true;
            return ESP_ERR_INVALID_SIZE;
        }
        if (ev->data_len > 0) {
            memcpy(job->body + job->used, ev->data, (size_t)ev->data_len);
            job->used += (size_t)ev->data_len;
        }
    }
    return ESP_OK;
}

static int fetch_url(tz_job_t *job, const char *url)
{
    job->used = 0u;
    job->overflow = false;
    job->body[0] = '\0';
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = TZ_HTTP_TIMEOUT_MS,
        .buffer_size = 1024,
        .buffer_size_tx = 512,
        .disable_auto_redirect = true,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = active_user_agent(),
        .event_handler = on_http_event,
        .user_data = job,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return 0;
    esp_http_client_set_header(client, "Accept", "application/json");
    esp_http_client_set_header(client, "Accept-Encoding", "identity");
    esp_err_t err = esp_http_client_perform(client);
    int code = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    job->body[job->used] = '\0';
    return (err == ESP_OK) ? code : 0;
}
#else
static int fetch_url(tz_job_t *job, const char *url)
{
    if (is_offline()) return 0;
    job->used = 0u;
    job->overflow = false;
    job->body[0] = '\0';
    /* URLs come strictly from static constant k_endpoints[]; user_agent is sanitized. */
    char cmd[320];
    int cn = snprintf(cmd, sizeof(cmd),
                      "curl -q -s --max-time 4 -H 'Accept: application/json' "
                      "-A '%s' -w '%%{http_code}' '%s'",
                      active_user_agent(), url);
    if (cn < 0 || (size_t)cn >= sizeof(cmd)) return 0;
    FILE *fp = popen(cmd, "r");
    if (!fp) return 0;
    size_t n = fread(job->body, 1u, sizeof(job->body), fp);
    int rc = pclose(fp);
    if (rc != 0 || n < 3u || n == sizeof(job->body)) return 0;
    job->body[n] = '\0';
    job->used = n - 3u;
    int code = atoi(job->body + job->used);
    job->body[job->used] = '\0';
    return code;
}
#endif

static void run_job(tz_job_t *job)
{
    for (size_t i = 0u; i < sizeof(k_endpoints) / sizeof(k_endpoints[0]); ++i) {
        if (atomic_load_explicit(&s_phase, memory_order_acquire) != PH_RUNNING) break;
        int code = fetch_url(job, k_endpoints[i]);
        if (code != 200 || job->overflow || job->used == 0u || memchr(job->body, 0, job->used)) {
            continue;
        }
        char iana[48];
        int off_min = 0;
        bool has_off = false;
        if (!mosaico_tz_parse_json(job->body, iana, sizeof(iana), &off_min, &has_off)) {
            continue;
        }
        if (mosaico_tz_resolve(iana, has_off, off_min, &job->idx, &job->custom_min)) {
            job->ok = true;
            if (!job->geo_ok) {
                job->geo_ok = mosaico_tz_parse_geo(job->body, &job->geo);
            }
#ifdef ESP_PLATFORM
            ESP_LOGI("mosaico_tz", "detected iana=%s off=%dmin idx=%u geo=%d via ep=%u",
                     iana[0] ? iana : "-", off_min, (unsigned)job->idx,
                     (int)job->geo_ok, (unsigned)i);
#endif
            break;
        }
        if (!job->geo_ok) {
            job->geo_ok = mosaico_tz_parse_geo(job->body, &job->geo);
        }
    }
    s_result = job;
    int running = PH_RUNNING;
    if (!atomic_compare_exchange_strong_explicit(&s_phase, &running, PH_READY,
                                                 memory_order_acq_rel, memory_order_acquire)) {
        s_result = NULL;
        job_free(job);
        atomic_store_explicit(&s_phase, PH_IDLE, memory_order_release);
    }
}

#ifdef ESP_PLATFORM
static void worker(void *arg)
{
    run_job((tz_job_t *)arg);
    vTaskDeleteWithCaps(NULL);
}
#else
static void *worker(void *arg)
{
    run_job((tz_job_t *)arg);
    return NULL;
}
#endif

static bool start_job(void)
{
    if (is_offline()) {
        atomic_store_explicit(&s_state, MOSAICO_TZ_NET_ERR, memory_order_release);
        return false;
    }
    int idle = PH_IDLE;
    if (!atomic_compare_exchange_strong_explicit(&s_phase, &idle, PH_RUNNING,
                                                 memory_order_acq_rel, memory_order_acquire)) {
        return false;
    }
#ifdef ESP_PLATFORM
    tz_job_t *job = (tz_job_t *)heap_caps_calloc(1u, sizeof(*job),
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    tz_job_t *job = (tz_job_t *)calloc(1u, sizeof(*job));
#endif
    if (job) {
        atomic_store_explicit(&s_state, MOSAICO_TZ_NET_BUSY, memory_order_release);
#ifdef ESP_PLATFORM
        if (xTaskCreatePinnedToCoreWithCaps(worker, "mosaico_tz", 8192u, job, 2, NULL, 0,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
            return true;
        }
#else
        pthread_t tid;
        if (pthread_create(&tid, NULL, worker, job) == 0) {
            pthread_detach(tid);
            return true;
        }
#endif
        job_free(job);
    }
    atomic_store_explicit(&s_state, MOSAICO_TZ_NET_ERR, memory_order_release);
    atomic_store_explicit(&s_phase, PH_IDLE, memory_order_release);
    return false;
}

static tz_job_t *take_ready(void)
{
    if (atomic_load_explicit(&s_phase, memory_order_acquire) != PH_READY) return NULL;
    tz_job_t *job = s_result;
    s_result = NULL;
    atomic_store_explicit(&s_phase, PH_IDLE, memory_order_release);
    return job;
}

void mosaico_tz_net_init(void)
{
    geo_lock_init();
    s_auto_done = false;
    s_ever_succeeded = false;
    s_was_online = false;
    s_retries = 0u;
    s_next_try_ms = 0u;
    s_last_attempt_ms = 0u;
    s_last_ssid[0] = '\0';
    geo_lock();
    memset(&s_geo, 0, sizeof(s_geo));
    geo_unlock();
    if (atomic_load_explicit(&s_phase, memory_order_acquire) == PH_IDLE) {
        atomic_store_explicit(&s_state, MOSAICO_TZ_NET_IDLE, memory_order_release);
    }
}

void mosaico_tz_net_set_user_agent(const char *user_agent)
{
    if (!user_agent || !user_agent[0]) {
        snprintf(s_user_agent, sizeof(s_user_agent), "Mosaico-Idea-SDK/1.0");
        return;
    }
    size_t n = 0u;
    for (size_t i = 0u; user_agent[i] != '\0' && n + 1u < sizeof(s_user_agent); ++i) {
        unsigned char c = (unsigned char)user_agent[i];
        /* Keep shell-safe printable ASCII (no quotes/backticks/control chars). */
        if (c >= 0x20u && c <= 0x7Eu && c != '\'' && c != '"' && c != '\\' && c != '`') {
            s_user_agent[n++] = (char)c;
        }
    }
    s_user_agent[n] = '\0';
    if (n == 0u) snprintf(s_user_agent, sizeof(s_user_agent), "Mosaico-Idea-SDK/1.0");
}

void mosaico_tz_net_set_offline(bool offline)
{
    atomic_store_explicit(&s_force_offline, offline, memory_order_release);
}

void mosaico_tz_net_reset_auto(void)
{
    s_auto_done = false;
    s_retries = 0u;
    s_next_try_ms = 0u;
    if (atomic_load_explicit(&s_phase, memory_order_acquire) == PH_IDLE) {
        atomic_store_explicit(&s_state, MOSAICO_TZ_NET_IDLE, memory_order_release);
    }
}

void mosaico_tz_net_stop(void)
{
    int running = PH_RUNNING;
    if (!atomic_compare_exchange_strong_explicit(&s_phase, &running, PH_CANCELLED,
                                                 memory_order_acq_rel, memory_order_acquire)) {
        job_free(take_ready());
    }
    atomic_store_explicit(&s_state, MOSAICO_TZ_NET_IDLE, memory_order_release);
}

void mosaico_tz_net_wait_idle(uint32_t timeout_ms)
{
    mosaico_tz_net_stop();
#ifdef ESP_PLATFORM
    const TickType_t start = xTaskGetTickCount();
    const TickType_t limit = pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        int ph = atomic_load_explicit(&s_phase, memory_order_acquire);
        if (ph == PH_IDLE) return;
        if (ph == PH_READY) {
            job_free(take_ready());
            return;
        }
        if ((TickType_t)(xTaskGetTickCount() - start) >= limit) return;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
#else
    uint32_t waited = 0u;
    struct timespec ts = {0, 5000000L};
    while (waited < timeout_ms) {
        int ph = atomic_load_explicit(&s_phase, memory_order_acquire);
        if (ph == PH_IDLE) return;
        if (ph == PH_READY) {
            job_free(take_ready());
            return;
        }
        nanosleep(&ts, NULL);
        waited += 5u;
    }
    job_free(take_ready());
#endif
}

bool mosaico_tz_net_request_now(void)
{
    if (atomic_load_explicit(&s_phase, memory_order_acquire) == PH_RUNNING) return true;
    job_free(take_ready());
    s_retries = 0u;
    s_next_try_ms = 0u;
    return start_job();
}

bool mosaico_tz_net_request_geo(void)
{
    geo_lock();
    bool have = s_geo.valid;
    geo_unlock();
    if (have) return true;
    if (atomic_load_explicit(&s_phase, memory_order_acquire) == PH_RUNNING) return true;
    return start_job();
}

bool mosaico_tz_net_get_geo(mosaico_geo_t *out)
{
    if (!out) return false;
    geo_lock();
    *out = s_geo;
    geo_unlock();
    return out->valid;
}

mosaico_tz_net_state_t mosaico_tz_net_state(void)
{
    return (mosaico_tz_net_state_t)atomic_load_explicit(&s_state, memory_order_acquire);
}

bool mosaico_tz_net_poll(bool auto_enabled, bool wifi_online,
                         const char *wifi_ssid, uint32_t now_ms,
                         mosaico_tz_net_result_t *out_result)
{
    bool got_tz = false;
    if (out_result) memset(out_result, 0, sizeof(*out_result));

    tz_job_t *job = take_ready();
    if (job) {
        if (job->geo_ok) {
            geo_lock();
            s_geo = job->geo;
            geo_unlock();
        }
        if (job->ok && auto_enabled) {
            if (out_result) {
                out_result->tz_ok = true;
                out_result->idx = job->idx;
                out_result->custom_min = job->custom_min;
                out_result->geo_ok = job->geo_ok;
                out_result->geo = job->geo;
            }
            got_tz = true;
            s_auto_done = true;
            s_ever_succeeded = true;
            s_retries = 0u;
            atomic_store_explicit(&s_state, MOSAICO_TZ_NET_OK, memory_order_release);
        } else if (!job->ok) {
            atomic_store_explicit(&s_state, MOSAICO_TZ_NET_ERR, memory_order_release);
            if (auto_enabled && s_retries < TZ_MAX_RETRIES) {
                uint32_t backoff = 30000u << s_retries; /* 30s, 60s, 120s */
                s_next_try_ms = deadline_after(now_ms, backoff);
                ++s_retries;
            } else {
                s_auto_done = true;
            }
        } else {
            /* Caller switched to Manual mid-flight: discard stale IP timezone result. */
            atomic_store_explicit(&s_state, MOSAICO_TZ_NET_IDLE, memory_order_release);
        }
        job_free(job);
    }

    if (!wifi_online) {
        s_was_online = false;
        return got_tz;
    }

    bool fresh_online = !s_was_online;
    s_was_online = true;
    bool ssid_changed = false;
    bool have_ssid = wifi_ssid && wifi_ssid[0] != '\0';
    bool ssid_diff = have_ssid &&
        strncmp(s_last_ssid, wifi_ssid, sizeof(s_last_ssid) - 1u) != 0;
    if (ssid_diff) {
        if (s_last_ssid[0] == '\0') {
            snprintf(s_last_ssid, sizeof(s_last_ssid), "%.32s", wifi_ssid);
        } else if (!s_auto_done || (uint32_t)(now_ms - s_last_attempt_ms) >= TZ_SSID_COOLDOWN_MS) {
            ssid_changed = true;
            snprintf(s_last_ssid, sizeof(s_last_ssid), "%.32s", wifi_ssid);
            geo_lock();
            memset(&s_geo, 0, sizeof(s_geo));
            geo_unlock();
        }
    }

    if (!auto_enabled) return got_tz;

#ifndef ESP_PLATFORM
    /* Keep host tests and headless renders strictly offline unless opted in. */
    const char *sim_auto = getenv("MOSAICO_TZ_AUTO_SIM");
    if (!sim_auto || !sim_auto[0]) return got_tz;
#endif

    if (ssid_changed && s_auto_done) {
        s_auto_done = false;
        s_retries = 0u;
        s_next_try_ms = deadline_after(now_ms, TZ_ONLINE_DELAY_MS);
    } else if (fresh_online && s_auto_done && !s_ever_succeeded &&
               (uint32_t)(now_ms - s_last_attempt_ms) >= TZ_SSID_COOLDOWN_MS) {
        /* Allow retrying after reconnect (e.g. after passing a captive portal). */
        s_auto_done = false;
        s_retries = 0u;
        s_next_try_ms = deadline_after(now_ms, TZ_ONLINE_DELAY_MS);
    } else if (fresh_online && !s_auto_done && s_next_try_ms == 0u) {
        /* Delay slightly after Wi-Fi link-up to avoid TLS peak alongside XiaoZhi. */
        s_next_try_ms = deadline_after(now_ms, TZ_ONLINE_DELAY_MS);
    }

    if (!s_auto_done && atomic_load_explicit(&s_phase, memory_order_acquire) == PH_IDLE &&
        due(now_ms, s_next_try_ms)) {
        s_last_attempt_ms = now_ms;
        if (!start_job()) {
            s_next_try_ms = deadline_after(now_ms, 30000u);
        }
    }
    return got_tz;
}
