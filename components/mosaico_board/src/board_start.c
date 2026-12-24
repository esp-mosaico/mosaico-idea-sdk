/* Owns: the board start-up (mosaico_board_start_ex()) and the build-profile
 * guards.
 * Tested by: board_source_contracts; the firmware build; the boot on
 * hardware.
 *
 * The configuration check, the services in their order, the keys, the battery
 * API, the flash dispatcher and the cleanup of a failed start; the UI adds its
 * display and itself at the points board_start.h names (board_start_gsp.c). */
#include "board_start.h"
#include "board_direct_usb.h"

#include "board_internal.h"
#include "board_automation.h"
#include "board_metrics.h"
#include "board_ui.h"
#include "bsp/esp-bsp.h"
#include "esp_flash_dispatcher.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_private/esp_sys_event_system_init.h"
#include "freertos/FreeRTOS.h"
#include "iot_button.h"
#include "mosaico_board.h"
#include "mosaico_gsp_ui.h"
#include "mosaico_task_reaper.h"
#include "sdkconfig.h"
#include "board_camera_mcp.h"
#if CONFIG_MOSAICO_BOARD_DEV_MCP_TEST
#include "board_mcp_test.h"
#endif

/* The build profile the firmware is qualified on. */
#if ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(6, 2, 0)
#error "Mosaico requires the reviewed ESP-IDF 6.2 master pin; review before changing it"
#endif

/* [MOSAICO] ESP32-S31 board profile: on-package Octal PSRAM at 250 MHz with
 * XIP, DIO/80M flash. External BSS is not qualified on the pinned IDF;
 * docs/SRAM-OPTIMIZATION.md records the linker failure and test boundary.
 * Explicit heap capabilities keep safe task-owned data in PSRAM. */
#if !defined(CONFIG_IDF_TARGET_ESP32S31)
#error "This board integration targets the ESP32-S31 Mosaico board"
#endif
#if !defined(CONFIG_SPIRAM_MODE_OCT) || !defined(CONFIG_SPIRAM_SPEED_250M) || \
    !defined(CONFIG_SPIRAM_XIP_FROM_PSRAM) || \
    !defined(CONFIG_IDF_EXPERIMENTAL_FEATURES) || \
    !defined(CONFIG_ESPTOOLPY_FLASHFREQ_80M) || \
    !defined(CONFIG_COMPILER_OPTIMIZATION_PERF)
#error "Mosaico requires the matched S31 250MHz PSRAM / 80MHz flash profile"
#endif
#if defined(CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY)
#error "External BSS requires S31 linker/MMU and hardware qualification; see docs/SRAM-OPTIMIZATION.md"
#endif

static const char *TAG = "mosaico_board";

static bool s_start_attempted;

void mosaico_board_report_battery_percent(int percent)
{
    board_power_report_battery_percent(percent);
}

bool mosaico_board_get_battery_percent(int *out_percent)
{
    return board_power_get_battery_percent(out_percent);
}

/* ── Keys: raw press/release edges; the runtime disambiguates them ──
 * key0 = lock key (BSP AI-BUTTON, GPIO7), key1 = action key (BOOT, GPIO61). */
static const char *const KEY_NAMES[BSP_KEY_COUNT] = {"lock", "action"};

/* Through the board's key queue: the pump drops edges inside the power-up
 * settle window and keeps KEY-UP lossless. */
static void key_down_cb(void *btn, void *usr)
{
    (void)btn;
#if CONFIG_MOSAICO_CAMERA_MCP
    if ((uintptr_t)usr == BSP_KEY_ACTION_INDEX && board_camera_action_key(true)) return;
#endif
    board_post_key((uint8_t)(uintptr_t)usr, true);
}

static void key_up_cb(void *btn, void *usr)
{
    (void)btn;
#if CONFIG_MOSAICO_CAMERA_MCP
    if ((uintptr_t)usr == BSP_KEY_ACTION_INDEX && board_camera_action_key(false)) return;
#endif
    board_post_key((uint8_t)(uintptr_t)usr, false);
}

/* Register release first and expose the key only when both edges are
 * available. A DOWN-only key can leave a hold gesture armed indefinitely. */
static void key_bind_edges(button_handle_t btn, uint8_t key)
{
    esp_err_t up_err = iot_button_register_cb(btn, BUTTON_PRESS_UP, NULL,
                                              key_up_cb, (void *)(uintptr_t)key);
    esp_err_t down_err = up_err == ESP_OK
                             ? iot_button_register_cb(btn, BUTTON_PRESS_DOWN, NULL,
                                                      key_down_cb, (void *)(uintptr_t)key)
                             : up_err;
    if (up_err != ESP_OK || down_err != ESP_OK) {
        if (up_err == ESP_OK) {
            (void)iot_button_unregister_cb(btn, BUTTON_PRESS_UP, NULL);
        }
        ESP_LOGE(TAG, "%s key callback registration failed: up=%s down=%s",
                 KEY_NAMES[key], esp_err_to_name(up_err), esp_err_to_name(down_err));
    }
}

static void keys_init(void)
{
    static button_handle_t lock_btns[BSP_BUTTON_NUM];
    static button_handle_t action_btn;
    int count = 0;
    if (bsp_iot_button_create(lock_btns, &count, BSP_BUTTON_NUM) == ESP_OK && count > 0) {
        key_bind_edges(lock_btns[0], BSP_KEY_LOCK_INDEX);
    } else {
        ESP_LOGW(TAG, "lock key unavailable");
    }
    /* The action key is the BOOT strap. Power-save wake-up stays off: the pin
     * is sampled by the ROM at reset and does not need to be a wake source. */
    const button_config_t common = {0};
    const button_gpio_config_t action_cfg = {
        .gpio_num = BSP_BUTTON_ACTION_GPIO,
        .active_level = BSP_BUTTON_ACTIVE_LEVEL,
        .enable_power_save = false,
        .disable_pull = false,
    };
    if (iot_button_new_gpio_device(&common, &action_cfg, &action_btn) == ESP_OK) {
        key_bind_edges(action_btn, BSP_KEY_ACTION_INDEX);
    } else {
        ESP_LOGW(TAG, "action key unavailable");
    }
}

static void board_start_cleanup(void)
{
    mosaico_board_subboard_stop();
    board_haptic_stop();
    /* Network and clock start only after all fatal startup checks. */
    board_indicator_deinit();
    board_backend_stop_display();
    if (!board_store_deinit()) {
        ESP_LOGE(TAG, "NVS worker cleanup failed after startup error");
    }
    board_ui_deinit();
    board_direct_usb_deinit();
}

/* PSRAM-stack services need flash operations routed through an internal-RAM
 * task. */
ESP_SYSTEM_INIT_SECONDARY(board_flash_dispatcher_system_init, 250)
{
    (void)user_arg;
    (void)ctx;
    const esp_flash_dispatcher_config_t dispatcher_config = {
        .task_stack_size = 2048,
        .task_priority = configMAX_PRIORITIES - 1,
        .task_core_id = tskNO_AFFINITY,
        .queue_size = 1,
    };
    esp_err_t error = esp_flash_dispatcher_init(&dispatcher_config);
    if (error != ESP_OK) {
        ESP_EARLY_LOGE(TAG, "Flash dispatcher initialization failed: %s",
                       esp_err_to_name(error));
        return error;
    }
    ESP_EARLY_LOGI(TAG, "Flash dispatcher ready for PSRAM-stack services");
    return ESP_OK;
}

/* ── Startup orchestration ─────────────────────────────────── */
bool mosaico_board_start_ex(const mosaico_board_config_t *config)
{
    if (config == NULL ||
        config->abi_version != MOSAICO_BOARD_CONFIG_ABI_VERSION ||
        config->struct_size < MOSAICO_BOARD_CONFIG_V1_BASE_SIZE) {
        ESP_LOGE(TAG, "Invalid board configuration ABI");
        return false;
    }
    const mosaico_board_mcp_config_t *mcp_config =
        config->struct_size >= MOSAICO_BOARD_CONFIG_V1_MCP_SIZE ? config->mcp : NULL;
    if (mcp_config != NULL && mcp_config->register_tools == NULL) {
        ESP_LOGE(TAG, "Invalid product MCP configuration");
        return false;
    }
    const mosaico_board_subboard_config_t *subboard_config =
        config->struct_size >= MOSAICO_BOARD_CONFIG_V1_SUBBOARDS_SIZE ? config->subboards : NULL;
    const mosaico_board_ai_provider_t ai_provider =
        config->struct_size >= MOSAICO_BOARD_CONFIG_V1_AI_PROVIDER_SIZE
            ? config->ai_provider : MOSAICO_BOARD_AI_PROVIDER_XIAOZHI;
#if CONFIG_MOSAICO_CAMERA_MCP
    /* Product drivers retain precedence and own both slots when supplied. */
    if (!subboard_config) subboard_config = &board_camera_subboards;
#endif
    if (subboard_config != NULL) {
        const char *subboard_error = NULL;
        if (!mosaico_board_subboard_config_validate(subboard_config, &subboard_error)) {
            ESP_LOGE(TAG, "Invalid product subboard configuration: %s",
                     subboard_error ? subboard_error : "unknown");
            return false;
        }
    }
    const char *product_error = NULL;
    if (!mosaico_gsp_runtime_validate_product(config->product, &product_error)) {
        ESP_LOGE(TAG, "Invalid product configuration: %s",
                 product_error ? product_error : "unknown");
        return false;
    }
    if (config->product_state != NULL && config->product == NULL) {
        ESP_LOGE(TAG, "Product state requires a product descriptor");
        return false;
    }
    const char *portal_error = NULL;
    if (!mosaico_board_portal_config_validate(config->portal, &portal_error)) {
        ESP_LOGE(TAG, "Invalid product portal configuration: %s",
                 portal_error ? portal_error : "unknown");
        return false;
    }
    if (s_start_attempted) {
        ESP_LOGE(TAG, "mosaico_board_start_ex may only be called once");
        return false;
    }
    s_start_attempted = true;

    BOARD_MEM_PHASE("entry");
    ESP_LOGI(TAG, "ESP-GSP UI backend: product callbacks with compiled Home pages");

    if (mosaico_task_reaper_init() != ESP_OK) {
        ESP_LOGE(TAG, "WithCaps task reaper initialization failed");
        return false;
    }
#if CONFIG_MOSAICO_BOARD_DIRECT_USB_CONSOLE
    if (board_direct_usb_init() != ESP_OK) {
        ESP_LOGE(TAG, "Direct USB console startup failed");
        return false;
    }
#endif
    if (subboard_config != NULL) {
        const esp_err_t subboard_status = mosaico_board_subboard_start(subboard_config);
        if (subboard_status != ESP_OK) {
            ESP_LOGW(TAG, "Subboard service started with degraded drivers: %s",
                     esp_err_to_name(subboard_status));
        }
    }
    BOARD_MEM_PHASE("subboards");
    if (!board_ui_init()) {
        board_start_cleanup();
        return false;
    }
    BOARD_MEM_PHASE("ui");
    const bool store_ready = board_store_init();
    if (!store_ready) {
        ESP_LOGW(TAG, "NVS worker unavailable: runtime state will not persist");
    }
    if (config->product_state != NULL &&
        (!store_ready ||
         !board_store_product_configure(config->product->legacy_ui->id,
                                        config->product_state))) {
        ESP_LOGE(TAG, "Product state configuration failed");
        board_start_cleanup();
        return false;
    }
    BOARD_MEM_PHASE("store");
    board_power_init();
    if (!board_indicator_init()) {
        ESP_LOGW(TAG, "Product indicator unavailable");
    }
    BOARD_MEM_PHASE("power");
    if (!board_backend_start_display()) {
        board_start_cleanup();
        return false;
    }

    /* Restore the product before allocating the station or starting its
     * asynchronous connection. Network calls report unavailable until ready. */
    const bool has_network = board_store_get_provisioned() ||
                             board_store_has_shared_wifi();
    if (!board_backend_start_ui(config, has_network)) {
        board_start_cleanup();
        return false;
    }

    const bool network_ready = board_network_init(config->portal);
    if (!network_ready)
        ESP_LOGW(TAG, "Wi-Fi initialization failed: provisioning and voice unavailable");
    BOARD_MEM_PHASE("wifi");
    if (network_ready && config->clock && !board_clock_init(config->clock))
        ESP_LOGW(TAG, "SNTP initialization failed: the clock is unsynchronized");
    BOARD_MEM_PHASE("clock");
#if CONFIG_MOSAICO_AUTOMATIONS
    if (store_ready && !board_automation_init())
        ESP_LOGW(TAG, "Automation store unavailable. Rules remain inactive");
#endif

    /* No fatal startup path follows this point. Audio precedes IMU because
     * codec power-up resets the shared I2C bus on this hardware. Volume was
     * already restored into board_audio's pending mailbox by runtime init. */
    keys_init();
    BOARD_MEM_PHASE("keys");
    if (!board_audio_init()) {
        ESP_LOGW(TAG, "Audio initialization failed: PTT and volume unavailable");
    }
    BOARD_MEM_PHASE("audio");
    if (!board_imu_init()) ESP_LOGW(TAG, "IMU initialization failed: shake unavailable");
    BOARD_MEM_PHASE("imu");
    if (!board_voice_init(mcp_config, ai_provider)) {
        ESP_LOGW(TAG, "XiaoZhi initialization failed: voice unavailable");
    }
    BOARD_MEM_PHASE("voice");
    if (!board_ui_cue_init()) {
        ESP_LOGW(TAG, "UI cue service initialization failed: UI runs muted");
    }
    BOARD_MEM_PHASE("ui cue");
    board_backend_started();
#if CONFIG_MOSAICO_BOARD_DEV_MCP_TEST
    board_mcp_test_start();
#endif
    ESP_LOGI(TAG, "Mosaico framework started on ESP-GSP fw=%s (%s)", MOSAICO_FW_VERSION,
             MOSAICO_FW_BEHAVIOR_REF);
    return true;
}
