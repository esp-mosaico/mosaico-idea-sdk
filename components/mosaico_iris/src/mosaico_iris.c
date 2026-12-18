#include "mosaico_iris.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_iris.h"
#include "esp_iris_protocol.h"
#include "esp_iris_service_profiles.h"
#include "esp_iris_system_inventory.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_private/startup_internal.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "bsp/display.h"
#include "mosaico_board.h"
#include "mosaico_iris_screen.h"
#include "mosaico_boot.h"
#include "mosaico_recovery_contract.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "psa/crypto.h"
#include "sdkconfig.h"

#define OTA_SERVICE_ID        0x1200U
#define OTA_STATE_METHOD_ID   1U
#define OTA_ACCEPT_METHOD_ID  2U
#define RECOVERY_SERVICE_ID   ESP_IRIS_RECOVERY_SERVICE_ID
#define ENTER_RECOVERY_METHOD ESP_IRIS_ENTER_RECOVERY_METHOD_ID
#define POINTER_SERVICE_ID    ESP_IRIS_POINTER_SERVICE_ID
#define POINTER_METHOD_ID     ESP_IRIS_POINTER_METHOD_ID
#define POINTER_MESSAGE_SIZE  ESP_IRIS_POINTER_MESSAGE_SIZE
/* Shared with the retained esp-mosaico-utils Recovery through the product
 * ABI: Recovery reads last_good/target when it selects the OTA target. */
#define OTA_NVS_NAMESPACE     MOSAICO_OTA_NAMESPACE
#define SYSTEM_HASH_CHUNK_BYTES 1024U
#define ENTER_RECOVERY_TASK_STACK 6144

_Static_assert(ESP_IRIS_PROTOCOL_VERSION == 2U,
               "Mosaico applications require ESP-Iris wire protocol 2");

/* The OTA writer lives only in the esp-mosaico-utils Recovery. */
#if CONFIG_ESP_IRIS_OTA
#error "The ESP-Iris OTA writer belongs only in the esp-mosaico-utils Recovery"
#endif

#if !CONFIG_ESP_IRIS_OTA_DEFAULT_VIA_RECOVERY
#error "Mosaico applications must use the retained Recovery for OTA"
#endif

#if !CONFIG_ESP_IRIS_SYSTEM_INVENTORY
#error "The Recovery system update reads its result through the app inventory"
#endif

#if !CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#error "Mosaico image acceptance requires the ESP-IDF rollback state machine"
#endif

_Static_assert(ESP_IRIS_SYSTEM_OPERATION_ID_BYTES == MOSAICO_OPERATION_ID_BYTES,
               "Iris operation ID must fit the Mosaico product ABI");

typedef enum {
    MOSAICO_IRIS_STOPPED,
    MOSAICO_IRIS_STARTING,
    MOSAICO_IRIS_STARTED,
    MOSAICO_IRIS_STOPPING,
    MOSAICO_IRIS_FAILED,
} mosaico_iris_state_t;

static const char *TAG = "mosaico_iris";
static StaticSemaphore_t s_operation_mutex_storage;
static SemaphoreHandle_t s_operation_mutex;
static StaticEventGroup_t s_acceptance_events_storage;
static EventGroupHandle_t s_acceptance_events;
static portMUX_TYPE s_mutex_guard = portMUX_INITIALIZER_UNLOCKED;
static mosaico_iris_state_t s_state = MOSAICO_IRIS_STOPPED;
static TaskHandle_t s_acceptance_task;
static bool s_state_rpc_registered;
static bool s_accept_rpc_registered;
static bool s_recovery_rpc_registered;
static bool s_pointer_rpc_registered;
static bool s_screen_registered;
static bool s_inventory_registered;

#define ACCEPTANCE_TASK_DONE BIT0

static SemaphoreHandle_t operation_mutex(void)
{
    taskENTER_CRITICAL(&s_mutex_guard);
    if (s_operation_mutex == NULL) {
        s_operation_mutex = xSemaphoreCreateMutexStatic(
            &s_operation_mutex_storage);
        s_acceptance_events = xEventGroupCreateStatic(
            &s_acceptance_events_storage);
    }
    SemaphoreHandle_t mutex = s_operation_mutex;
    taskEXIT_CRITICAL(&s_mutex_guard);
    return mutex;
}

static bool is_ota_partition(const esp_partition_t *partition)
{
    return partition != NULL &&
           partition->subtype >= ESP_PARTITION_SUBTYPE_APP_OTA_0 &&
           partition->subtype < ESP_PARTITION_SUBTYPE_APP_OTA_MAX;
}

static esp_err_t recovery_write(uint32_t last_good, uint32_t target,
                                bool planned)
{
    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(
        nvs_open_from_partition(CONFIG_ESP_IRIS_NVS_PARTITION_NAME,
                                OTA_NVS_NAMESPACE, NVS_READWRITE, &handle),
        TAG, "open recovery metadata");

    esp_err_t err = nvs_set_u32(handle, "last_good", last_good);
    if (err == ESP_OK) {
        err = nvs_set_u32(handle, "target", target);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, "planned", planned ? 1U : 0U);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static void recovery_write_best_effort(uint32_t last_good, uint32_t target,
                                       bool planned, const char *operation)
{
    const esp_err_t err = recovery_write(last_good, target, planned);
    if (err != ESP_OK) {
        /* Planned restart metadata must not strand a device before the
         * recovery action can run. Healthy publication uses the required
         * write path instead, so its bookkeeping can be retried on failure. */
        ESP_LOGW(TAG, "%s metadata was not recorded: %s", operation,
                 esp_err_to_name(err));
    }
}

static uint32_t recovery_read_u32(const char *key)
{
    nvs_handle_t handle;
    uint32_t value = 0;
    if (nvs_open_from_partition(CONFIG_ESP_IRIS_NVS_PARTITION_NAME,
                                OTA_NVS_NAMESPACE, NVS_READONLY,
                                &handle) == ESP_OK) {
        (void)nvs_get_u32(handle, key, &value);
        nvs_close(handle);
    }
    return value;
}

static uint8_t recovery_read_u8(const char *key)
{
    nvs_handle_t handle;
    uint8_t value = 0;
    if (nvs_open_from_partition(CONFIG_ESP_IRIS_NVS_PARTITION_NAME,
                                OTA_NVS_NAMESPACE, NVS_READONLY,
                                &handle) == ESP_OK) {
        (void)nvs_get_u8(handle, key, &value);
        nvs_close(handle);
    }
    return value;
}

#if CONFIG_MOSAICO_IRIS_ACCEPT_DEADLINE_S > 0
static esp_err_t recovery_plan_deadline_restart(void)
{
    /* The deadline also covers startup before esp_iris_start() initializes
     * NVS. Never erase a damaged partition, or replace last_good/target. */
    ESP_RETURN_ON_ERROR(
        nvs_flash_init_partition(CONFIG_ESP_IRIS_NVS_PARTITION_NAME), TAG,
        "initialize deadline recovery metadata");
    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(nvs_open_from_partition(
                            CONFIG_ESP_IRIS_NVS_PARTITION_NAME,
                            OTA_NVS_NAMESPACE, NVS_READWRITE, &handle), TAG,
                        "open deadline recovery metadata");
    esp_err_t err = nvs_set_u8(handle, "planned", 1U);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static esp_err_t accept_deadline_recover(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!is_ota_partition(running)) {
        return running == NULL ? ESP_ERR_NOT_FOUND : ESP_ERR_INVALID_STATE;
    }
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    ESP_RETURN_ON_ERROR(esp_ota_get_state_partition(running, &state), TAG,
                        "read image state at acceptance deadline");
    if (state != ESP_OTA_IMG_PENDING_VERIFY) {
        return ESP_OK;
    }

    /* A single OTA slot has no previous application bytes to restore. IDF's
     * native rollback ignores app/test and may select the same overwritten
     * OTA slot. The retained Recovery API verifies its exact app/test image
     * and commits the boot intent that its bootloader honors before OTA. */
    ESP_RETURN_ON_ERROR(recovery_plan_deadline_restart(), TAG,
                        "record deadline recovery restart");
    ESP_RETURN_ON_ERROR(mosaico_boot_request_recovery(), TAG,
                        "select verified deadline Recovery");
    ESP_LOGE(TAG, "new image not accepted within %d s; entering retained Recovery",
             CONFIG_MOSAICO_IRIS_ACCEPT_DEADLINE_S);
    esp_restart();
    return ESP_OK;
}

static void accept_deadline_task(void *arg)
{
    (void)arg;
    SemaphoreHandle_t mutex = operation_mutex();
    esp_err_t err = ESP_ERR_NO_MEM;
    if (mutex != NULL) {
        err = ESP_ERR_TIMEOUT;
        if (xSemaphoreTake(mutex, portMAX_DELAY) == pdTRUE) {
            /* Recheck PENDING under the same lock as automatic and RPC
             * acceptance. Keep it locked until restart commits to Recovery. */
            err = accept_deadline_recover();
            xSemaphoreGive(mutex);
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "deadline Recovery failed: %s", esp_err_to_name(err));
    }
    vTaskDelete(NULL);
}

static void accept_deadline_expired(void *arg)
{
    (void)arg;
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (!is_ota_partition(running) ||
        esp_ota_get_state_partition(running, &state) != ESP_OK ||
        state != ESP_OTA_IMG_PENDING_VERIFY) {
        return;
    }
    /* Image validation, NVS and restart shutdown handlers need an internal
     * task stack; do not run them on the smaller shared esp_timer task. */
    if (xTaskCreate(accept_deadline_task, "iris_deadline",
                    ENTER_RECOVERY_TASK_STACK, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "cannot allocate deadline Recovery task");
    }
}

/* Arm before app_main so startup that never reaches mosaico_iris_start()
 * still returns an unaccepted image to the retained Recovery. */
ESP_SYSTEM_INIT_FN(mosaico_iris_accept_deadline, SECONDARY, BIT(0), 110)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (!is_ota_partition(running) || esp_ota_get_state_partition(running, &state) != ESP_OK ||
        state != ESP_OTA_IMG_PENDING_VERIFY) {
        return ESP_OK;
    }
    static esp_timer_handle_t timer;
    const esp_timer_create_args_t args = {
        .callback = accept_deadline_expired,
        .name = "iris_accept_deadline",
    };
    if (esp_timer_create(&args, &timer) != ESP_OK ||
        esp_timer_start_once(timer, (uint64_t)CONFIG_MOSAICO_IRIS_ACCEPT_DEADLINE_S * 1000000ULL) !=
            ESP_OK) {
        ESP_LOGE(TAG, "acceptance deadline unavailable");
    }
    return ESP_OK;
}
#endif

static esp_err_t hash_flash_region(
    uint32_t address, size_t size,
    uint8_t output[ESP_IRIS_SYSTEM_SHA256_BYTES])
{
    uint8_t *buffer = heap_caps_malloc(SYSTEM_HASH_CHUNK_BYTES,
                                       MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(buffer != NULL, ESP_ERR_NO_MEM, TAG,
                        "allocate Flash hash buffer");

    psa_hash_operation_t operation = PSA_HASH_OPERATION_INIT;
    if (psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_setup(&operation, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        free(buffer);
        return ESP_FAIL;
    }

    esp_err_t err = ESP_OK;
    for (size_t offset = 0; offset < size;) {
        size_t chunk = size - offset;
        if (chunk > SYSTEM_HASH_CHUNK_BYTES) {
            chunk = SYSTEM_HASH_CHUNK_BYTES;
        }
        err = esp_flash_read(NULL, buffer, address + offset, chunk);
        if (err != ESP_OK ||
            psa_hash_update(&operation, buffer, chunk) != PSA_SUCCESS) {
            err = err == ESP_OK ? ESP_FAIL : err;
            break;
        }
        offset += chunk;
    }

    size_t output_size = 0;
    if (err == ESP_OK &&
        (psa_hash_finish(&operation, output, ESP_IRIS_SYSTEM_SHA256_BYTES,
                         &output_size) != PSA_SUCCESS ||
         output_size != ESP_IRIS_SYSTEM_SHA256_BYTES)) {
        err = ESP_FAIL;
    }
    if (err != ESP_OK) {
        (void)psa_hash_abort(&operation);
    }
    free(buffer);
    return err;
}

/* Recovery records each system update's result in sysmeta; the Gateway
 * accepts the update only when this application reports it back. */
static void system_inventory_load_last_result(
    esp_iris_system_inventory_t *inventory)
{
    nvs_handle_t handle;
    if (nvs_open_from_partition(MOSAICO_SYSMETA_PARTITION,
                                MOSAICO_UPDATE_NAMESPACE, NVS_READONLY,
                                &handle) != ESP_OK) {
        return;
    }

    mosaico_sysmeta_record_t record;
    size_t size = sizeof(record);
    const esp_err_t err = nvs_get_blob(handle, MOSAICO_UPDATE_RESULT_KEY,
                                       &record, &size);
    nvs_close(handle);
    if (err != ESP_OK || size != sizeof(record) ||
        record.magic != MOSAICO_SYSMETA_MAGIC ||
        record.version != MOSAICO_SYSMETA_VERSION) {
        return;
    }

    memcpy(inventory->last_operation_id, record.operation_id,
           sizeof(inventory->last_operation_id));
    inventory->last_result = record.result;
    inventory->flags |= ESP_IRIS_SYSTEM_INVENTORY_LAST_OPERATION;
}

static esp_err_t system_inventory_get(esp_iris_system_inventory_t *inventory,
                                      void *user_ctx)
{
    (void)user_ctx;
    ESP_RETURN_ON_FALSE(inventory != NULL, ESP_ERR_INVALID_ARG, TAG,
                        "inventory is null");
    memset(inventory, 0, sizeof(*inventory));
    inventory->layout_version = MOSAICO_LAYOUT_VERSION;

    const uint32_t bootloader_offset = CONFIG_BOOTLOADER_OFFSET_IN_FLASH;
    const uint32_t partition_offset = CONFIG_PARTITION_TABLE_OFFSET;
    ESP_RETURN_ON_FALSE(partition_offset > bootloader_offset,
                        ESP_ERR_INVALID_STATE, TAG,
                        "invalid protected Flash ranges");
    ESP_RETURN_ON_ERROR(
        hash_flash_region(bootloader_offset,
                          partition_offset - bootloader_offset,
                          inventory->bootloader_sha256),
        TAG, "hash bootloader range");
    inventory->flags |= ESP_IRIS_SYSTEM_INVENTORY_BOOTLOADER_SHA256;

    ESP_RETURN_ON_ERROR(
        hash_flash_region(partition_offset, 0x1000,
                          inventory->partition_table_sha256),
        TAG, "hash partition table");
    inventory->flags |= ESP_IRIS_SYSTEM_INVENTORY_PARTITION_TABLE_SHA256;
    system_inventory_load_last_result(inventory);
    return ESP_OK;
}

esp_err_t esp_iris_platform_mark_planned_restart(void)
{
    recovery_write_best_effort(recovery_read_u32("last_good"),
                               recovery_read_u32("target"), true,
                               "planned restart");
    return ESP_OK;
}

static esp_err_t required_ota_health_result(esp_err_t result)
{
    /* ESP-Iris treats NOT_SUPPORTED as a successful optional platform hook.
     * This application requires rollback support, so it must fail closed. */
    return result == ESP_ERR_NOT_SUPPORTED ? ESP_ERR_INVALID_STATE : result;
}

esp_err_t esp_iris_platform_mark_healthy(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!is_ota_partition(running)) {
        return running == NULL ? ESP_ERR_NOT_FOUND : ESP_ERR_INVALID_STATE;
    }

    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    ESP_RETURN_ON_ERROR(required_ota_health_result(
                            esp_ota_get_state_partition(running, &state)), TAG,
                        "read running image state");
    if (state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_RETURN_ON_ERROR(required_ota_health_result(
                                esp_ota_mark_app_valid_cancel_rollback()), TAG,
                            "accept pending image");
        ESP_RETURN_ON_ERROR(required_ota_health_result(
                                esp_ota_get_state_partition(running, &state)), TAG,
                            "verify accepted image state");
    }
    if (state != ESP_OTA_IMG_VALID) {
        ESP_LOGE(TAG, "refusing healthy metadata for OTA state %d", (int)state);
        return ESP_ERR_INVALID_STATE;
    }
    return required_ota_health_result(recovery_write(running->address, 0, false));
}

static esp_err_t state_rpc(const esp_iris_rpc_request_t *request,
                           uint8_t *response, size_t response_capacity,
                           size_t *response_size, void *user_ctx)
{
    (void)user_ctx;
    if (request == NULL || response == NULL || response_size == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (request->payload_size != 0) {
        return ESP_ERR_INVALID_SIZE;
    }

    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    const esp_app_desc_t *app = esp_app_get_description();
    if (running == NULL || app == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    esp_ota_img_states_t image_state;
    const esp_err_t state_err = esp_ota_get_state_partition(running,
                                                             &image_state);
    const int written = snprintf(
        (char *)response, response_capacity,
        "{\"project\":\"%s\",\"version\":\"%s\",\"mode\":\"%s\","
        "\"ota_execution\":\"%s\",\"ota_writer\":%s,"
        "\"running\":\"%s\",\"next\":\"%s\",\"image_state\":%d,"
        "\"last_good\":%" PRIu32 ",\"target\":%" PRIu32
        ",\"planned\":%u}",
        app->project_name, app->version, "normal", "recovery", "false",
        running->label, next != NULL ? next->label : "",
        state_err == ESP_OK ? (int)image_state : -1,
        recovery_read_u32("last_good"), recovery_read_u32("target"),
        recovery_read_u8("planned"));

    if (written < 0 || (size_t)written >= response_capacity) {
        return ESP_ERR_INVALID_SIZE;
    }
    *response_size = (size_t)written;
    return ESP_OK;
}

static esp_err_t accept_rpc(const esp_iris_rpc_request_t *request,
                            uint8_t *response, size_t response_capacity,
                            size_t *response_size, void *user_ctx)
{
    (void)response;
    (void)response_capacity;
    (void)user_ctx;
    if (request == NULL || response_size == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (request->payload_size != 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    *response_size = 0;
    SemaphoreHandle_t mutex = operation_mutex();
    if (mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    const esp_err_t err = esp_iris_mark_healthy();
    xSemaphoreGive(mutex);
    return err;
}

/* esp_restart() runs the registered shutdown handlers on the calling task's
 * stack, among them esp_wifi_stop(). With a 2 KiB stack the Wi-Fi stop did not
 * complete, and the Recovery that boots next crashed in its own Wi-Fi task
 * (hardware, 2026-09-22). Give the restart at least ESP-Iris's own margin. */
static void enter_recovery_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

static esp_err_t enter_recovery_rpc(const esp_iris_rpc_request_t *request,
                                    uint8_t *response,
                                    size_t response_capacity,
                                    size_t *response_size, void *user_ctx)
{
    (void)response;
    (void)response_capacity;
    (void)user_ctx;
    if (request == NULL || response_size == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (request->payload_size != 0) {
        return ESP_ERR_INVALID_SIZE;
    }

    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *recovery = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_TEST,
        MOSAICO_RECOVERY_PARTITION);
    if (running == NULL || recovery == NULL ||
        running->address == recovery->address) {
        return ESP_ERR_INVALID_STATE;
    }

    ESP_RETURN_ON_ERROR(esp_iris_mark_planned_restart(), TAG,
                        "record recovery restart");
    ESP_RETURN_ON_ERROR(mosaico_boot_request_recovery(), TAG,
                        "persist Vibe Mode boot intent");
    if (xTaskCreate(enter_recovery_task, "enter_recovery",
                    ENTER_RECOVERY_TASK_STACK, NULL, 5,
                    NULL) != pdPASS) {
        (void)mosaico_boot_select(running->address);
        return ESP_ERR_NO_MEM;
    }

    *response_size = 0;
    return ESP_OK;
}

/* The Gateway's pointer profile, for remote gesture tests: 12 bytes, phase
 * (0 down, 1 move, 2 up), pointer 0, then x and y in screen pixels
 * (esp_iris_service_profiles.h). Accepted, as the Recovery accepts it, only
 * over USB in a ready session. */
static esp_err_t pointer_rpc(const esp_iris_rpc_request_t *request,
                             uint8_t *response, size_t response_capacity,
                             size_t *response_size, void *user_ctx)
{
    (void)user_ctx;
    esp_iris_status_t status = {0};
    esp_err_t err = esp_iris_get_status(&status);
    if (err != ESP_OK) {
        return err;
    }
    if (!status.session_ready || status.transport != ESP_IRIS_TRANSPORT_KIND_USB) {
        return ESP_ERR_NOT_ALLOWED;
    }
    if (request == NULL || request->payload == NULL ||
        request->payload_size != POINTER_MESSAGE_SIZE || response == NULL ||
        response_size == NULL || response_capacity < POINTER_MESSAGE_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }
    const uint8_t *message = request->payload;
    const int16_t x = (int16_t)(message[2] | ((uint16_t)message[3] << 8));
    const int16_t y = (int16_t)(message[4] | ((uint16_t)message[5] << 8));
    if (message[0] > 2 || message[1] != 0 || x < 0 || x >= BSP_LCD_H_RES || y < 0 ||
        y >= BSP_LCD_V_RES) {
        return ESP_ERR_INVALID_ARG;
    }
    err = mosaico_board_inject_pointer(x, y, message[0] != 2);
    if (err != ESP_OK) {
        return err;
    }
    memcpy(response, message, POINTER_MESSAGE_SIZE);
    *response_size = POINTER_MESSAGE_SIZE;
    return ESP_OK;
}

#if CONFIG_MOSAICO_IRIS_AUTO_ACCEPT
static void acceptance_task(void *arg)
{
    (void)arg;
    const uint32_t notified = ulTaskNotifyTake(
        pdTRUE, pdMS_TO_TICKS(CONFIG_MOSAICO_IRIS_ACCEPT_DELAY_MS));

    SemaphoreHandle_t mutex = operation_mutex();
    if (mutex != NULL && xSemaphoreTake(mutex, portMAX_DELAY) == pdTRUE) {
        if (notified == 0 && s_state == MOSAICO_IRIS_STARTED) {
            const esp_partition_t *running = esp_ota_get_running_partition();
            if (is_ota_partition(running)) {
                const esp_err_t err = esp_iris_mark_healthy();
                if (err == ESP_OK) {
                    esp_rom_printf("IRIS_OTA_HEALTHY partition=%s\n",
                                   running->label);
                } else {
                    ESP_LOGE(TAG, "automatic OTA acceptance failed: %s",
                             esp_err_to_name(err));
                }
            }
        }
        s_acceptance_task = NULL;
        xSemaphoreGive(mutex);
    }
    ESP_LOGI(TAG, "OTA acceptance stack headroom: %u bytes",
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    xEventGroupSetBits(s_acceptance_events, ACCEPTANCE_TASK_DONE);
    vTaskDelete(NULL);
}
#endif

static void unregister_rpc(uint16_t service_id, uint16_t method_id,
                           bool *registered)
{
    if (!*registered) {
        return;
    }
    const esp_err_t err = esp_iris_rpc_unregister(service_id, method_id);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "RPC unregister 0x%04x/%u failed: %s", service_id,
                 method_id, esp_err_to_name(err));
    }
    *registered = false;
}

static void unregister_services(void)
{
    if (s_screen_registered) {
        const esp_err_t err = mosaico_iris_screen_unregister();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            /* The SDK may still read the capture frame, so the screen module
             * keeps it. Stay registered here too, so the next stop retries
             * the unregister and eventually releases the frame. */
            ESP_LOGW(TAG, "screen unregister failed: %s",
                     esp_err_to_name(err));
        } else {
            s_screen_registered = false;
        }
    }
    unregister_rpc(POINTER_SERVICE_ID, POINTER_METHOD_ID,
                   &s_pointer_rpc_registered);
    unregister_rpc(RECOVERY_SERVICE_ID, ENTER_RECOVERY_METHOD,
                   &s_recovery_rpc_registered);
    unregister_rpc(OTA_SERVICE_ID, OTA_ACCEPT_METHOD_ID,
                   &s_accept_rpc_registered);
    unregister_rpc(OTA_SERVICE_ID, OTA_STATE_METHOD_ID,
                   &s_state_rpc_registered);
    if (s_inventory_registered) {
        const esp_err_t err = esp_iris_system_inventory_unregister(NULL);
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
            ESP_LOGW(TAG, "inventory unregister failed: %s",
                     esp_err_to_name(err));
        }
        s_inventory_registered = false;
    }
}

static esp_err_t register_services(void)
{
    /* ESP-Iris initialized the shared metadata partition in its boot probe;
     * repeating it is harmless and keeps start() independent of that order. */
    esp_err_t err = nvs_flash_init_partition(MOSAICO_SYSMETA_PARTITION);
    if (err != ESP_OK) {
        return err;
    }
    /* ESP-Iris requires the provider before esp_iris_start(). */
    const esp_iris_system_inventory_provider_t provider = {
        .get_inventory = system_inventory_get,
        .user_ctx = NULL,
    };
    err = esp_iris_system_inventory_register(&provider);
    if (err != ESP_OK) {
        return err;
    }
    s_inventory_registered = true;

    err = esp_iris_rpc_register(OTA_SERVICE_ID,
                                          OTA_STATE_METHOD_ID,
                                          state_rpc, NULL);
    if (err != ESP_OK) {
        return err;
    }
    s_state_rpc_registered = true;

    err = esp_iris_rpc_register(OTA_SERVICE_ID, OTA_ACCEPT_METHOD_ID,
                                accept_rpc, NULL);
    if (err != ESP_OK) {
        return err;
    }
    s_accept_rpc_registered = true;

    err = esp_iris_rpc_register(RECOVERY_SERVICE_ID, ENTER_RECOVERY_METHOD,
                                enter_recovery_rpc, NULL);
    if (err != ESP_OK) {
        return err;
    }
    s_recovery_rpc_registered = true;

    err = esp_iris_rpc_register(POINTER_SERVICE_ID, POINTER_METHOD_ID,
                                pointer_rpc, NULL);
    if (err != ESP_OK) {
        return err;
    }
    s_pointer_rpc_registered = true;

    err = mosaico_iris_screen_register();
    if (err != ESP_OK) {
        return err;
    }
    s_screen_registered = true;
    return ESP_OK;
}

esp_err_t mosaico_iris_start(void)
{
    SemaphoreHandle_t mutex = operation_mutex();
    if (mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    if (s_state == MOSAICO_IRIS_STARTED) {
        xSemaphoreGive(mutex);
        return ESP_OK;
    }
    if (s_state != MOSAICO_IRIS_STOPPED) {
        xSemaphoreGive(mutex);
        return ESP_ERR_INVALID_STATE;
    }
    s_state = MOSAICO_IRIS_STARTING;

    esp_err_t err = register_services();
    if (err == ESP_OK) {
        err = esp_iris_start();
    }

#if CONFIG_MOSAICO_IRIS_AUTO_ACCEPT
    if (err == ESP_OK) {
        (void)xEventGroupClearBits(s_acceptance_events,
                                   ACCEPTANCE_TASK_DONE);
        TaskHandle_t task = NULL;
        if (xTaskCreate(acceptance_task, "ota_accept", 2048, NULL, 4,
                        &task) != pdPASS) {
            err = ESP_ERR_NO_MEM;
        } else {
            s_acceptance_task = task;
        }
    }
#endif

    if (err != ESP_OK) {
        if (esp_iris_is_started()) {
            const esp_err_t stop_err = esp_iris_stop();
            if (stop_err != ESP_OK) {
                /* The ESP-Iris worker may still be leaving its polling loop.
                 * Keep every callback registered so a retrying stop remains
                 * safe; start() stays blocked until teardown completes. */
                ESP_LOGE(TAG, "ESP-Iris rollback stop failed: %s",
                         esp_err_to_name(stop_err));
                s_state = MOSAICO_IRIS_FAILED;
                xSemaphoreGive(mutex);
                return stop_err;
            }
        }
        unregister_services();
        s_state = MOSAICO_IRIS_STOPPED;
        xSemaphoreGive(mutex);
        return err;
    }

    s_state = MOSAICO_IRIS_STARTED;
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_app_desc_t *app = esp_app_get_description();
    esp_rom_printf("IRIS_READY version=%s mode=normal writer=0 partition=%s\n",
                   app != NULL ? app->version : "unknown",
                   running != NULL ? running->label : "unknown");
    xSemaphoreGive(mutex);
    return ESP_OK;
}

esp_err_t mosaico_iris_stop(void)
{
    SemaphoreHandle_t mutex = operation_mutex();
    if (mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    if (s_state == MOSAICO_IRIS_STOPPED) {
        xSemaphoreGive(mutex);
        return ESP_OK;
    }
    if (s_state != MOSAICO_IRIS_STARTED &&
        s_state != MOSAICO_IRIS_FAILED) {
        xSemaphoreGive(mutex);
        return ESP_ERR_INVALID_STATE;
    }
    s_state = MOSAICO_IRIS_STOPPING;
    const TaskHandle_t acceptance = s_acceptance_task;

    /* Stop transport workers while every backend registration is still
     * valid. A failed stop retains those registrations for a safe retry. */
    const esp_err_t err = esp_iris_stop();
    if (err != ESP_OK) {
        s_state = MOSAICO_IRIS_FAILED;
        xSemaphoreGive(mutex);
        return err;
    }

    if (acceptance != NULL) {
        xTaskNotifyGive(acceptance);
    }
    xSemaphoreGive(mutex);

    if (acceptance != NULL) {
        (void)xEventGroupWaitBits(
            s_acceptance_events, ACCEPTANCE_TASK_DONE, pdTRUE, pdTRUE,
            portMAX_DELAY);
    }

    if (xSemaphoreTake(mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    unregister_services();
    s_state = MOSAICO_IRIS_STOPPED;
    xSemaphoreGive(mutex);
    return ESP_OK;
}
