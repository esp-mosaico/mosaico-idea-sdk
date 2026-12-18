/**
 * main.c - product entry point for the reference firmware.
 * The product initializes NVS, starts mosaico_board, then starts the ESP-Iris
 * integration. Display, touch, buttons, audio, IMU and provisioning remain
 * owned by mosaico_board; system interaction remains owned by mosaico_core.
 */
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_iris.h"
#include "mosaico_board.h"
#include "mosaico_iris.h"
#if MOSAICO_WITH_ESP_CLAW
#include "esp_claw.h"
#include "esp_claw_runtime.h"
#endif
#include "sdkconfig.h"

/* The status bar needs wall time; a NULL server uses the board default. */
static const mosaico_board_clock_config_t s_clock_config = {
    .timezone = "CST-8",
};

#if MOSAICO_WITH_CLAW_WEB
static bool main_esp_claw_portal_handler(
        mosaico_board_portal_request_t *request, void *user_context)
{
    (void)user_context;
    int method = 0;
    if (request->method == MOSAICO_BOARD_HTTP_POST) method = 1;
    return esp_claw_portal_handle(method, request->uri, request->body,
                                  request->body_size, request->response,
                                  request->response_capacity,
                                  &request->response_size,
                                  &request->status_code,
                                  request->content_type,
                                  sizeof(request->content_type));
}

/* The pairing code a portal client asked for shows on the device; the
 * device's Cancel (or the card's timeout) ends it. */
static bool main_esp_claw_pairing_show(const char *code, uint32_t timeout_ms,
                                       void *user_context)
{
    (void)user_context;
    return mosaico_board_pairing_show(code, timeout_ms);
}

static void main_esp_claw_pairing_hide(void *user_context)
{
    (void)user_context;
    mosaico_board_pairing_hide();
}

static void main_esp_claw_pairing_cancelled(void *user_context)
{
    (void)user_context;
    esp_claw_pairing_cancel();
}

static const esp_claw_pairing_display_t s_pairing_display = {
    .show = main_esp_claw_pairing_show,
    .hide = main_esp_claw_pairing_hide,
};

static const mosaico_board_portal_config_t s_portal_config = {
    .request_body_limit = MOSAICO_BOARD_PORTAL_BODY_MAX_BYTES,
    .response_limit = MOSAICO_BOARD_PORTAL_RESPONSE_MAX_BYTES,
    .handle_request = main_esp_claw_portal_handler,
    /* The home network's address opens the ESP-Claw management server;
     * changes there need the pairing code shown on the device. */
    .station_home = "/claw",
};
#endif

void app_main(void)
{
    ESP_LOGI("main", "boot reset_reason=%d", (int)esp_reset_reason());
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGE("main", "NVS initialization failed; stored data preserved: %s",
                 esp_err_to_name(err));
        return;
    }

#if MOSAICO_WITH_ESP_CLAW
    /* Without a working ESP-Claw service the device still boots, and the
     * portal simply has no ESP-Claw routes. */
    const bool esp_claw_ready = esp_claw_init() == ESP_OK
#if MOSAICO_WITH_CLAW_WEB
        && esp_claw_pairing_set_display(&s_pairing_display) == ESP_OK
#endif
        ;
    esp_claw_provider_t esp_claw_provider = ESP_CLAW_PROVIDER_XIAOZHI;
    if (esp_claw_ready) (void)esp_claw_provider_get(&esp_claw_provider);
    if (!esp_claw_ready) {
        ESP_LOGE("main", "ESP-Claw configuration service unavailable; continuing without it");
#if MOSAICO_WITH_CLAW_WEB
    } else {
        mosaico_board_set_pairing_cancel_handler(main_esp_claw_pairing_cancelled, NULL);
#endif
    }
#endif

    /* Attribute early board/display failures before the link is initialized. */
    err = esp_iris_boot_probe();
    if (err != ESP_OK) {
        ESP_LOGE("main", "ESP-Iris boot tracking failed: %s", esp_err_to_name(err));
        return;
    }

    /* The framework owns the system scene. A product application supplies its
     * own GSP scene and content adapter when it is linked as an application.
     * This reference image intentionally keeps only the framework shell. */
    mosaico_board_config_t config = MOSAICO_BOARD_CONFIG_INIT(NULL);
    config.clock = &s_clock_config;
#if MOSAICO_WITH_ESP_CLAW
#if MOSAICO_WITH_CLAW_WEB
    if (esp_claw_ready) config.portal = &s_portal_config;
#endif
    if (esp_claw_ready && esp_claw_provider == ESP_CLAW_PROVIDER_CLAW) {
        config.ai_provider = MOSAICO_BOARD_AI_PROVIDER_CLAW;
    }
#endif
    /* The screen capture mirrors GSP's frames and must see the first one. */
    err = mosaico_iris_prepare_screen();
    if (err != ESP_OK) {
        ESP_LOGW("main", "ESP-Iris screen capture unavailable: %s", esp_err_to_name(err));
    }
    if (!mosaico_board_start_ex(&config)) {
        ESP_LOGE("main", "Mosaico IDEA SDK startup failed");
        return;
    }

    /* Iris before the NAND mount. The mount runs on its own task and can
     * stall on a foreign filesystem; the USB link has to be up first. */
    err = mosaico_iris_start();
    if (err != ESP_OK) {
        ESP_LOGE("main", "ESP-Iris startup failed: %s",
                 esp_err_to_name(err));
    }

#if MOSAICO_WITH_ESP_CLAW
    if (esp_claw_ready) {
        err = esp_claw_runtime_start();
        if (err != ESP_OK) ESP_LOGE("main", "ESP-Claw runtime failed: %s", esp_err_to_name(err));
    }
#endif
}
