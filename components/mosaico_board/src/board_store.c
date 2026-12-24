/* Owns: the NVS worker, the runtime's state blob and the product's store.
 * Tested by: board_source_contracts, device_preferences (its source);
 * hardware. */
/**
 * board_store.c — NVS 持久化（mosaico_hw_persist/restore 的落地）
 * 设计：
 *   · single versioned blob stores mode/style, display/audio preferences,
 *     onboarding and skip-next state;
 *     一次 set_blob+commit，不做逐 key 多次擦写（README 易错项 5）
 *   · provisioned 独立 key：配网成功即写，不被 persist 周期的旧值覆盖
 *   · 读取侧钳位基础范围；模式/样式的够用性验证由 runtime [CORE] 负责
 *   · routine UI-state writes run on a low-priority core0 worker; the critical
 *     provisioning marker is committed synchronously before network state moves
 */
#include "board_internal.h"
#include "board_automation.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "mosaico_state_store.h"
#include "mosaico_runtime_hw.h"

static const char *TAG = "board_store";

#define NS            "mosaico"
#define KEY_STATE     "state"
#define KEY_SCHEDULE  "schedule"
#define KEY_RULES     "rules"
#define KEY_PROV      "prov"
#define KEY_VIBE_SYNC "vibe_sync"
#define KEY_VIBE_WIFI "vibe_wifi"
#define PRODUCT_NS        "mosaico"
#define LEGACY_PRODUCT_NS "mosaico_product"
#define PRODUCT_BLOB_MAGIC      0x32504356u /* "VCP2" little-endian */
#define PREV_PRODUCT_BLOB_MAGIC 0x31504356u /* "VCP1" */
#define PRODUCT_ID_MAX_BYTES 63u
#define PRODUCT_ID_CAPACITY (PRODUCT_ID_MAX_BYTES + 1u)

typedef enum {
    STORE_WRITE_STATE,
    STORE_WRITE_PRODUCT,
    STORE_WRITE_SCHEDULE,
    STORE_WRITE_RULES,
    STORE_STOP,
} store_op_t;

typedef struct {
    uint32_t magic;
    uint32_t product_id_hash;
    uint32_t schema_version;
    uint32_t payload_size;
    uint32_t payload_crc32;
} product_blob_v1_header_t;

typedef struct {
    product_blob_v1_header_t base;
    uint8_t product_id_size;
    uint8_t reserved[3];
    char product_id[PRODUCT_ID_CAPACITY];
} product_blob_header_t;

typedef struct {
    uint32_t schema_version;
    const uint8_t *payload;
    size_t payload_size;
    bool needs_identity_upgrade;
} product_blob_view_t;

_Static_assert(sizeof(product_blob_v1_header_t) == 20,
               "VCP1 compatibility header changed");
_Static_assert(sizeof(product_blob_header_t) == 88,
               "VCP2 product-state header changed");

typedef struct {
    void *blob;
    size_t size;
} product_write_t;

typedef struct {
    store_op_t op;
    union {
        product_write_t product;
        SemaphoreHandle_t stopped;
    } data;
} store_msg_t;

static QueueHandle_t s_store_queue;
static TaskHandle_t s_store_task;
static StaticSemaphore_t s_store_lock_storage;
static SemaphoreHandle_t s_store_lock;
static bool s_store_shutting_down;
static mosaico_board_product_state_t s_product_state;
static uint32_t s_product_id_hash;
static char s_product_key[12];
static char s_product_id[PRODUCT_ID_CAPACITY];
static uint8_t s_product_id_size;
static bool s_product_ready;

/* The runtime's state is a latest-value mailbox: a newer state replaces one
 * the worker has not written yet, and at most one STORE_WRITE_STATE token is
 * queued. A busy lock or a full queue can then never drop the newest state;
 * the worker checks the mailbox after every message. */
static portMUX_TYPE s_state_mailbox_lock = portMUX_INITIALIZER_UNLOCKED;
static mosaico_state_blob_t s_state_mailbox;
static bool s_state_mailbox_full;
static bool s_state_token_queued;

static uint32_t crc32_le(const void *data, size_t size)
{
    const uint8_t *bytes = data;
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; i++) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; bit++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }
    return ~crc;
}

static uint32_t product_id_hash(const char *id)
{
    uint32_t hash = 2166136261u;
    for (const uint8_t *cursor = (const uint8_t *)id; *cursor; cursor++) {
        hash = (hash ^ *cursor) * 16777619u;
    }
    return hash ? hash : 1u;
}

static void product_key_from_hash(char out[12], uint32_t hash)
{
    (void)snprintf(out, 12, "p%08lx", (unsigned long)hash);
}

static bool product_id_size(const char *product_id, size_t *size_out)
{
    if (product_id == NULL || size_out == NULL) return false;
    const size_t size = strnlen(product_id, PRODUCT_ID_CAPACITY);
    if (size == 0 || size > PRODUCT_ID_MAX_BYTES) return false;
    *size_out = size;
    return true;
}

static bool product_blob_view(const uint8_t *blob, size_t blob_size,
                              const char *product_id, size_t product_id_size,
                              uint32_t product_id_hash,
                              product_blob_view_t *view)
{
    if (blob == NULL || view == NULL ||
        blob_size < sizeof(product_blob_v1_header_t)) {
        return false;
    }

    const product_blob_v1_header_t *base = (const void *)blob;
    size_t header_size;
    bool needs_identity_upgrade = false;
    if (base->magic == PRODUCT_BLOB_MAGIC) {
        if (blob_size < sizeof(product_blob_header_t)) return false;
        const product_blob_header_t *header = (const void *)blob;
        if (header->base.product_id_hash != product_id_hash ||
            header->product_id_size != product_id_size ||
            header->reserved[0] != 0 || header->reserved[1] != 0 ||
            header->reserved[2] != 0 ||
            header->product_id[product_id_size] != '\0' ||
            memcmp(header->product_id, product_id, product_id_size) != 0) {
            return false;
        }
        header_size = sizeof(*header);
    } else if (base->magic == PREV_PRODUCT_BLOB_MAGIC) {
        /* VCP1 used only the compact key hash. Accept it once for compatibility,
         * then rewrite the state with the exact bounded product identity. */
        if (base->product_id_hash != product_id_hash) return false;
        header_size = sizeof(*base);
        needs_identity_upgrade = true;
    } else {
        return false;
    }

    if (base->payload_size != blob_size - header_size ||
        base->payload_size > MOSAICO_BOARD_PRODUCT_STATE_MAX_BYTES) {
        return false;
    }
    const uint8_t *payload = blob + header_size;
    if (base->payload_crc32 != crc32_le(payload, base->payload_size)) {
        return false;
    }

    *view = (product_blob_view_t) {
        .schema_version = base->schema_version,
        .payload = payload,
        .payload_size = base->payload_size,
        .needs_identity_upgrade = needs_identity_upgrade,
    };
    return true;
}

static void write_state(const mosaico_state_blob_t *blob)
{
    mosaico_state_t decoded = {0};
    const bool decoded_ok =
        mosaico_state_blob_decode(&decoded, blob->bytes,
                                  sizeof(blob->bytes)) !=
        MOSAICO_STATE_BLOB_INVALID;
    const uint32_t vibe_sync =
        decoded_ok ? board_vibe_shared_sync_state(&decoded) : 0u;

    nvs_handle_t handle;
    esp_err_t open_err = nvs_open(NS, NVS_READWRITE, &handle);
    if (open_err != ESP_OK) {
        ESP_LOGW(TAG, "NVS state open failed: %s", esp_err_to_name(open_err));
        return;
    }
    esp_err_t err = nvs_set_blob(handle, KEY_STATE, blob->bytes,
                                 sizeof(blob->bytes));
    if (err == ESP_OK && vibe_sync != 0u) {
        (void)nvs_set_u32(handle, KEY_VIBE_SYNC, vibe_sync);
    }
    if (err == ESP_OK) err = nvs_commit(handle);
    if (err != ESP_OK) ESP_LOGW(TAG, "NVS state write failed: %s", esp_err_to_name(err));
    nvs_close(handle);
}

static void write_product_blob(const product_write_t *write)
{
    if (write == NULL || write->blob == NULL || write->size == 0) return;
    nvs_handle_t handle;
    esp_err_t open_err = nvs_open(PRODUCT_NS, NVS_READWRITE, &handle);
    if (open_err != ESP_OK) {
        ESP_LOGW(TAG, "product state open failed: %s", esp_err_to_name(open_err));
        return;
    }
    if (s_product_key[0] == '\0') {
        nvs_close(handle);
        return;
    }
    esp_err_t error = nvs_set_blob(handle, s_product_key,
                                   write->blob, write->size);
    if (error == ESP_OK) error = nvs_commit(handle);
    if (error != ESP_OK) {
        ESP_LOGW(TAG, "product state write failed: %s",
                 esp_err_to_name(error));
    }
    nvs_close(handle);
}

static bool write_provisioned(bool on)
{
    nvs_handle_t handle;
    esp_err_t open_err = nvs_open(NS, NVS_READWRITE, &handle);
    if (open_err != ESP_OK) {
        ESP_LOGW(TAG, "NVS provisioning open failed: %s", esp_err_to_name(open_err));
        return false;
    }
    esp_err_t err = nvs_set_u8(handle, KEY_PROV, on ? 1 : 0);
    if (err == ESP_OK && !on) {
        (void)nvs_set_u8(handle, KEY_VIBE_WIFI, 0);
    }
    if (err == ESP_OK) err = nvs_commit(handle);
    if (err != ESP_OK) ESP_LOGW(TAG, "NVS provisioning write failed: %s", esp_err_to_name(err));
    nvs_close(handle);
    return err == ESP_OK;
}

/* Take the newest runtime state, if one waits. */
static bool state_mailbox_take(mosaico_state_blob_t *out)
{
    bool full;
    portENTER_CRITICAL(&s_state_mailbox_lock);
    full = s_state_mailbox_full;
    if (full) *out = s_state_mailbox;
    s_state_mailbox_full = false;
    s_state_token_queued = false;
    portEXIT_CRITICAL(&s_state_mailbox_lock);
    return full;
}

static void store_task(void *arg)
{
    (void)arg;
    store_msg_t message;
    mosaico_state_blob_t state;
    for (;;) {
        if (xQueueReceive(s_store_queue, &message, portMAX_DELAY) != pdTRUE) continue;
        if (message.op == STORE_WRITE_STATE) {
            /* The mailbox below writes it. */
        } else if (message.op == STORE_WRITE_PRODUCT) {
            write_product_blob(&message.data.product);
            heap_caps_free(message.data.product.blob);
        } else if (message.op == STORE_WRITE_SCHEDULE || message.op == STORE_WRITE_RULES) {
            bool rules = message.op == STORE_WRITE_RULES;
            nvs_handle_t handle;
            esp_err_t err = nvs_open(NS, NVS_READWRITE, &handle);
            if (err == ESP_OK) {
                err = nvs_set_blob(handle, rules ? KEY_RULES : KEY_SCHEDULE,
                                  message.data.product.blob, message.data.product.size);
                if (err == ESP_OK) err = nvs_commit(handle);
                nvs_close(handle);
            }
            if (err != ESP_OK) ESP_LOGW(TAG, "%s save failed: %s", rules ? KEY_RULES : KEY_SCHEDULE, esp_err_to_name(err));
#if CONFIG_MOSAICO_AUTOMATIONS
            if (rules) board_automation_saved(err == ESP_OK);
#endif
            if (!rules) heap_caps_free(message.data.product.blob);
        } else {
            SemaphoreHandle_t stopped = message.data.stopped;
            s_store_task = NULL;
            if (stopped) xSemaphoreGive(stopped);
            vTaskDelete(NULL);
        }
        if (state_mailbox_take(&state)) write_state(&state);
    }
}

static void discard_pending_messages(QueueHandle_t queue)
{
    store_msg_t pending;
    while (queue != NULL && xQueueReceive(queue, &pending, 0) == pdTRUE) {
#if CONFIG_MOSAICO_AUTOMATIONS
        if (pending.op == STORE_WRITE_RULES) board_automation_saved(false);
#endif
        if (pending.op == STORE_WRITE_PRODUCT || pending.op == STORE_WRITE_SCHEDULE) {
            heap_caps_free(pending.data.product.blob);
        }
    }
}

/* Caller holds s_store_lock. */
static bool store_enqueue_locked(const store_msg_t *message, const char *full_warning)
{
    bool queued = false;
    if (message != NULL && !s_store_shutting_down && s_store_queue != NULL) {
        queued = xQueueSend(s_store_queue, message, 0) == pdTRUE;
        if (!queued && full_warning != NULL) {
            ESP_LOGW(TAG, "%s", full_warning);
        }
    }
    return queued;
}

static bool store_enqueue(const store_msg_t *message, const char *full_warning)
{
    if (message == NULL || s_store_lock == NULL ||
            xSemaphoreTake(s_store_lock, 0) != pdTRUE) {
        return false;
    }
    const bool queued = store_enqueue_locked(message, full_warning);
    xSemaphoreGive(s_store_lock);
    return queued;
}

static int read_store_blob(const char *key, void *data, size_t capacity, size_t *size)
{
    if (!data || !size) return -1;
    *size = 0;
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NS, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return 0;
    if (err != ESP_OK) return -1;
    size_t needed = 0;
    err = nvs_get_blob(handle, key, NULL, &needed);
    if (err == ESP_ERR_NVS_NOT_FOUND) { nvs_close(handle); return 0; }
    if (err != ESP_OK || needed > capacity || !needed) { nvs_close(handle); return -1; }
    err = nvs_get_blob(handle, key, data, &needed);
    nvs_close(handle);
    if (err != ESP_OK) return -1;
    *size = needed;
    return 1;
}

int board_store_schedule_restore(void *data, size_t capacity, size_t *size)
{
    return read_store_blob(KEY_SCHEDULE, data, capacity, size);
}

#if CONFIG_MOSAICO_AUTOMATIONS
int board_store_rules_restore(void *data, size_t capacity, size_t *size)
{
    return read_store_blob(KEY_RULES, data, capacity, size);
}

bool board_store_rules_save(const void *data, size_t size)
{
    /* The rule engine owns this immutable draft until the worker replies. */
    const store_msg_t message = {.op = STORE_WRITE_RULES,
                                 .data.product = {.blob = (void *)data, .size = size}};
    return data && size && store_enqueue(&message, "automation save queue full");
}
#endif

bool board_store_schedule_save(const void *data, size_t size)
{
    if (!data || !size || size > MOSAICO_SCHEDULE_STORAGE_MAX_BYTES) return false;
    void *copy = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return false;
    memcpy(copy, data, size);
    const store_msg_t message = { .op = STORE_WRITE_SCHEDULE,
        .data.product = { .blob = copy, .size = size } };
    if (store_enqueue(&message, "system schedule save queue full")) return true;
    heap_caps_free(copy);
    return false;
}

#ifdef ESP_PLATFORM
static bool board_store_nvs_namespace_preserved(const char *ns)
{
    static const char *const k_keep[] = {
        NS,
        LEGACY_PRODUCT_NS,
        "mosaico_search",
        "nvs.net80211",
        "phy",
        "nimble_bond",
        "board",
        "mqtt",
        "websocket",
        "wifi",
        "mp_ncm",
        "pocket_fans",
        "esp_claw",
        "claw_app",
        "claw_rt",
    };
    if (ns == NULL || ns[0] == '\0') return true;
    for (size_t i = 0; i < sizeof(k_keep) / sizeof(k_keep[0]); i++) {
        if (strcmp(ns, k_keep[i]) == 0) return true;
    }
    return false;
}

/* Reclaim orphaned namespaces left behind in the Application Region's default
 * `nvs` partition (0x200000) by previously installed third-party IDEAs when
 * writable headroom drops below one page above NVS's mandatory 126-entry GC
 * reserve. Never touches `sysmeta` (Vibe Mode / Recovery / Iris identity) or
 * active SDK / XiaoZhi / Wi-Fi / BLE namespaces. */
static void board_store_reclaim_nvs_if_starved(void)
{
    nvs_stats_t before = {0};
    if (nvs_get_stats("nvs", &before) != ESP_OK) return;
    if (before.free_entries >= 256u) return;

    unsigned reclaimed_ns = 0u;
    for (unsigned pass = 0u; pass < 3u; pass++) {
        char foreign[32][16];
        size_t n_foreign = 0u;
        nvs_iterator_t it = NULL;
        esp_err_t it_err = nvs_entry_find("nvs", NULL, NVS_TYPE_ANY, &it);
        while (it_err == ESP_OK) {
            nvs_entry_info_t info;
            if (nvs_entry_info(it, &info) == ESP_OK &&
                !board_store_nvs_namespace_preserved(info.namespace_name)) {
                bool dup = false;
                for (size_t i = 0u; i < n_foreign; i++) {
                    if (strcmp(foreign[i], info.namespace_name) == 0) {
                        dup = true;
                        break;
                    }
                }
                if (!dup && n_foreign < 32u) {
                    strlcpy(foreign[n_foreign], info.namespace_name,
                            sizeof(foreign[n_foreign]));
                    n_foreign++;
                }
            }
            it_err = nvs_entry_next(&it);
        }
        nvs_release_iterator(it);
        if (n_foreign == 0u) break;

        unsigned pass_reclaimed = 0u;
        for (size_t i = 0u; i < n_foreign; i++) {
            nvs_handle_t h;
            if (nvs_open(foreign[i], NVS_READWRITE, &h) == ESP_OK) {
                if (nvs_erase_all(h) == ESP_OK && nvs_commit(h) == ESP_OK) {
                    pass_reclaimed++;
                    reclaimed_ns++;
                }
                nvs_close(h);
            }
        }
        if (pass_reclaimed == 0u) break;
    }

    nvs_stats_t after = {0};
    (void)nvs_get_stats("nvs", &after);
    ESP_LOGW(TAG,
             "Default NVS starved (%u/%u free=%u ns=%u): reclaimed %u foreign namespaces -> free=%u",
             (unsigned)before.used_entries, (unsigned)before.total_entries,
             (unsigned)before.free_entries, (unsigned)before.namespace_count,
             reclaimed_ns, (unsigned)after.free_entries);
}
#endif

/* Start the NVS worker and its queue (idempotent until deinit). */
bool board_store_init(void)
{
#ifdef ESP_PLATFORM
    static bool s_nvs_checked;
    if (!s_nvs_checked) {
        s_nvs_checked = true;
        board_store_reclaim_nvs_if_starved();
    }
#endif
    if (s_store_lock == NULL) {
        s_store_lock = xSemaphoreCreateMutexStatic(&s_store_lock_storage);
        if (s_store_lock == NULL) return false;
    }
    if (xSemaphoreTake(s_store_lock, portMAX_DELAY) != pdTRUE) return false;
    if (s_store_queue != NULL) {
        xSemaphoreGive(s_store_lock);
        return true;
    }
    if (s_store_shutting_down) {
        xSemaphoreGive(s_store_lock);
        return false;
    }
    s_store_queue = xQueueCreate(8, sizeof(store_msg_t));
    if (s_store_queue == NULL) {
        xSemaphoreGive(s_store_lock);
        return false;
    }
    if (xTaskCreatePinnedToCore(store_task, "mosaico_store", 3072, NULL, 2,
                                &s_store_task, 0) != pdPASS) {
        vQueueDelete(s_store_queue);
        s_store_queue = NULL;
        xSemaphoreGive(s_store_lock);
        return false;
    }
    xSemaphoreGive(s_store_lock);
    return true;
}

bool board_store_deinit(void)
{
    static StaticSemaphore_t stopped_storage;

    if (s_store_lock == NULL) return true;
    if (xSemaphoreTake(s_store_lock, portMAX_DELAY) != pdTRUE) return false;
    s_store_shutting_down = true;
    QueueHandle_t queue = s_store_queue;
    if (queue == NULL) {
        memset(&s_product_state, 0, sizeof(s_product_state));
        s_product_id_hash = 0;
        memset(s_product_key, 0, sizeof(s_product_key));
        memset(s_product_id, 0, sizeof(s_product_id));
        s_product_id_size = 0;
        s_product_ready = false;
        xSemaphoreGive(s_store_lock);
        return true;
    }
    if (s_store_task != NULL) {
        SemaphoreHandle_t stopped = xSemaphoreCreateBinaryStatic(&stopped_storage);
        if (stopped == NULL) {
            xSemaphoreGive(s_store_lock);
            return false;
        }
        /* Factory reset does not need stale pending writes. Product messages
         * own PSRAM blobs, so drain and release them instead of xQueueReset(). */
        discard_pending_messages(queue);
        store_msg_t message = {
            .op = STORE_STOP,
            .data.stopped = stopped,
        };
        if (xQueueSend(queue, &message, pdMS_TO_TICKS(250)) == pdTRUE) {
            if (xSemaphoreTake(stopped, pdMS_TO_TICKS(2000)) != pdTRUE) {
                ESP_LOGE(TAG, "NVS worker did not stop within 2 seconds");
                xSemaphoreGive(s_store_lock);
                return false;
            }
        } else {
            ESP_LOGW(TAG, "NVS worker stop request timed out");
            xSemaphoreGive(s_store_lock);
            return false;
        }
    }
    s_store_queue = NULL;
    vQueueDelete(queue);
    portENTER_CRITICAL(&s_state_mailbox_lock);
    s_state_mailbox_full = false;
    s_state_token_queued = false;
    portEXIT_CRITICAL(&s_state_mailbox_lock);
    memset(&s_product_state, 0, sizeof(s_product_state));
    s_product_id_hash = 0;
    memset(s_product_key, 0, sizeof(s_product_key));
    memset(s_product_id, 0, sizeof(s_product_id));
    s_product_id_size = 0;
    s_product_ready = false;
    xSemaphoreGive(s_store_lock);
    return true;
}

bool board_store_restore(mosaico_state_t *inout)
{
    if (inout == NULL) return false;
    bool has_local = false;
    bool has_sync = false;
    uint32_t vibe_sync = 0u;
    mosaico_state_blob_status_t status = MOSAICO_STATE_BLOB_INVALID;

    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        mosaico_state_blob_t blob;
        size_t len = sizeof(blob.bytes);
        esp_err_t err = nvs_get_blob(h, KEY_STATE, blob.bytes, &len);
        if (err == ESP_OK) {
            status = mosaico_state_blob_decode(inout, blob.bytes, len);
            has_local = status != MOSAICO_STATE_BLOB_INVALID;
        }
        if (has_local && nvs_get_u32(h, KEY_VIBE_SYNC, &vibe_sync) == ESP_OK &&
            (vibe_sync & BOARD_VIBE_SYNC_VALID) != 0u) {
            has_sync = true;
        }
        nvs_close(h);
    }

    mosaico_state_t merged = *inout;
    if (!has_local && merged.vol == 0u && !merged.speaker_muted &&
        merged.bri == 0u && !merged.sounds && !merged.haptic_feedback) {
        merged.bri = MOSAICO_SPEC_BRI_MAX;
        merged.vol = MOSAICO_SPEC_VOL_DEFAULT;
        merged.sounds = true;
        merged.haptic_feedback = true;
    }

    bool vibe_changed = false;
    const bool has_vibe = board_vibe_shared_merge_state(
        &merged, has_local, has_sync, vibe_sync, &vibe_changed);

    if (!has_local && !has_vibe) return false;
    *inout = merged;
    if (status == MOSAICO_STATE_BLOB_MIGRATED) board_store_persist(inout);
    else if (!has_local || vibe_changed || !has_sync) board_store_persist(inout);
    return true;
}

void board_store_persist(const mosaico_state_t *s)
{
    mosaico_state_blob_t blob;
    if (s == NULL || !mosaico_state_blob_encode(&blob, s)) return;
    bool post;
    portENTER_CRITICAL(&s_state_mailbox_lock);
    s_state_mailbox = blob;
    s_state_mailbox_full = true;
    post = !s_state_token_queued;
    s_state_token_queued = true;
    portEXIT_CRITICAL(&s_state_mailbox_lock);
    if (!post) return;
    const store_msg_t message = { .op = STORE_WRITE_STATE };
    if (!store_enqueue(&message, NULL)) {
        /* The state stays in the mailbox: the worker writes it after the
         * next message it takes, and the next persist posts again. */
        portENTER_CRITICAL(&s_state_mailbox_lock);
        s_state_token_queued = false;
        portEXIT_CRITICAL(&s_state_mailbox_lock);
    }
}

static bool product_state_is_valid(const mosaico_board_product_state_t *state)
{
    return state != NULL && state->schema_version != 0 && state->data != NULL &&
           state->size > 0 &&
           state->size <= MOSAICO_BOARD_PRODUCT_STATE_MAX_BYTES;
}

static void product_apply_defaults(const mosaico_board_product_state_t *state)
{
    if (state->defaults != NULL) memcpy(state->data, state->defaults, state->size);
    else memset(state->data, 0, state->size);
}

static bool product_validate_current(const mosaico_board_product_state_t *state)
{
    return state->validate == NULL ||
           state->validate(state->data, state->size, state->user_context);
}

bool board_store_product_configure(const char *product_id,
                                   const mosaico_board_product_state_t *state)
{
    size_t canonical_id_size = 0;
    if (!product_id_size(product_id, &canonical_id_size)) {
        ESP_LOGE(TAG, "product ID must contain 1..%u bytes",
                 (unsigned)PRODUCT_ID_MAX_BYTES);
        return false;
    }
    if (!product_state_is_valid(state) || s_store_lock == NULL) return false;

    product_apply_defaults(state);
    const uint32_t id_hash = product_id_hash(product_id);
    char product_key[12];
    product_key_from_hash(product_key, id_hash);
    bool restored = false;
    bool migrated = false;
    bool identity_upgraded = false;
    nvs_handle_t handle;
    bool migrate_legacy_copy = false;
    for (int ns_pass = 0; ns_pass < 2 && !restored; ++ns_pass) {
        const char *ns_name = ns_pass == 0 ? PRODUCT_NS : LEGACY_PRODUCT_NS;
        if (nvs_open(ns_name, NVS_READONLY, &handle) != ESP_OK) continue;
        size_t blob_size = 0;
        esp_err_t error = nvs_get_blob(handle, product_key, NULL, &blob_size);
        const size_t maximum = sizeof(product_blob_header_t) +
                               MOSAICO_BOARD_PRODUCT_STATE_MAX_BYTES;
        if (error == ESP_OK &&
            blob_size >= sizeof(product_blob_v1_header_t) &&
            blob_size <= maximum) {
            uint8_t *blob = heap_caps_malloc(blob_size,
                                             MALLOC_CAP_SPIRAM |
                                             MALLOC_CAP_8BIT);
            if (blob != NULL &&
                nvs_get_blob(handle, product_key, blob, &blob_size) == ESP_OK) {
                product_blob_view_t view = {0};
                const bool envelope_valid = product_blob_view(
                        blob, blob_size, product_id, canonical_id_size,
                        id_hash, &view);
                if (envelope_valid &&
                    view.schema_version == state->schema_version &&
                    view.payload_size == state->size) {
                    memcpy(state->data, view.payload, state->size);
                    restored = product_validate_current(state);
                } else if (envelope_valid && state->migrate != NULL) {
                    product_apply_defaults(state);
                    migrated = state->migrate(
                            view.schema_version, view.payload,
                            view.payload_size, state->data, state->size,
                            state->user_context) && product_validate_current(state);
                    restored = migrated;
                }
                identity_upgraded = restored &&
                                    view.needs_identity_upgrade;
            }
            if (blob != NULL && ns_pass == 1 && restored) {
                nvs_handle_t dst;
                if (nvs_open(PRODUCT_NS, NVS_READWRITE, &dst) == ESP_OK) {
                    if (nvs_set_blob(dst, product_key, blob, blob_size) == ESP_OK &&
                        nvs_commit(dst) == ESP_OK) {
                        migrate_legacy_copy = true;
                    }
                    nvs_close(dst);
                }
            }
            heap_caps_free(blob);
        }
        nvs_close(handle);
    }
    if (migrate_legacy_copy && nvs_open(LEGACY_PRODUCT_NS, NVS_READWRITE, &handle) == ESP_OK) {
        (void)nvs_erase_key(handle, product_key);
        (void)nvs_commit(handle);
        nvs_close(handle);
    }

    if (!restored) {
        product_apply_defaults(state);
        if (!product_validate_current(state)) {
            ESP_LOGE(TAG, "product state defaults failed validation");
            return false;
        }
    }

    if (xSemaphoreTake(s_store_lock, portMAX_DELAY) != pdTRUE) return false;
    s_product_state = *state;
    s_product_id_hash = id_hash;
    strlcpy(s_product_key, product_key, sizeof(s_product_key));
    memset(s_product_id, 0, sizeof(s_product_id));
    memcpy(s_product_id, product_id, canonical_id_size);
    s_product_id[canonical_id_size] = '\0';
    s_product_id_size = (uint8_t)canonical_id_size;
    s_product_ready = true;
    xSemaphoreGive(s_store_lock);

    ESP_LOGI(TAG, "product state %s schema=%lu bytes=%u",
             restored ? (migrated ? "migrated" : "restored") : "defaulted",
             (unsigned long)state->schema_version, (unsigned)state->size);
    if (migrated || identity_upgraded) {
        (void)board_store_product_save();
    }
    return true;
}

bool board_store_product_save(void)
{
    if (s_store_lock == NULL ||
        xSemaphoreTake(s_store_lock, pdMS_TO_TICKS(20)) != pdTRUE) {
        return false;
    }
    if (!s_product_ready || s_store_shutting_down || s_store_queue == NULL) {
        xSemaphoreGive(s_store_lock);
        return false;
    }

    const size_t blob_size = sizeof(product_blob_header_t) +
                             s_product_state.size;
    uint8_t *blob = heap_caps_malloc(blob_size,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (blob == NULL) {
        xSemaphoreGive(s_store_lock);
        return false;
    }
    product_blob_header_t *header = (void *)blob;
    void *payload = blob + sizeof(*header);
    memcpy(payload, s_product_state.data, s_product_state.size);
    *header = (product_blob_header_t) {
        .base = {
            .magic = PRODUCT_BLOB_MAGIC,
            .product_id_hash = s_product_id_hash,
            .schema_version = s_product_state.schema_version,
            .payload_size = (uint32_t)s_product_state.size,
            .payload_crc32 = crc32_le(payload, s_product_state.size),
        },
        .product_id_size = s_product_id_size,
    };
    memcpy(header->product_id, s_product_id, s_product_id_size + 1u);
    store_msg_t message = {
        .op = STORE_WRITE_PRODUCT,
        .data.product = { .blob = blob, .size = blob_size },
    };
    /* Enqueue under the lock already held. Releasing it first and calling
     * store_enqueue() (a zero-wait try-lock) dropped the save whenever any
     * other caller took the lock in between. */
    const bool queued = store_enqueue_locked(
            &message, "product state queue full; update dropped");
    xSemaphoreGive(s_store_lock);
    if (!queued) {
        heap_caps_free(blob);
    }
    return queued;
}

bool mosaico_board_product_state_save(void)
{
    return board_store_product_save();
}

bool board_store_get_provisioned(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    uint8_t v = 0;
    esp_err_t err = nvs_get_u8(h, KEY_PROV, &v);
    nvs_close(h);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND)
        ESP_LOGW(TAG, "NVS 配网状态读取失败: %s", esp_err_to_name(err));
    return v != 0;
}

bool board_store_set_provisioned(bool on)
{
    /* This bit gates boot routing and must never be a best-effort queue write:
     * false is durable before unverified credentials reach Wi-Fi flash, and
     * true is durable before the setup flow reports success. */
    return write_provisioned(on);
}
