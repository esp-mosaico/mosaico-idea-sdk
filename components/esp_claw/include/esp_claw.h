/*
 * ESP-Claw provider selection and device pairing for Mosaico IDEA SDK.
 *
 * The ESP-Claw runtime (components/esp_claw_runtime, built with
 * MOSAICO_WITH_ESP_CLAW) owns the Claw configuration, its messaging bindings
 * and its management WebUI. This component keeps the two pieces that the
 * framework's portal and the runtime share: which AI service owns the
 * product's AI entry point, and the pairing that authorizes a browser.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ESP_CLAW_PROVIDER_XIAOZHI = 0,
    ESP_CLAW_PROVIDER_CLAW = 1,
} esp_claw_provider_t;

/** Initialize the storage-backed provider selection and the pairing state. */
esp_err_t esp_claw_init(void);

/** Read or persist which AI service owns the product's AI entry point. A
 *  change takes effect at the next boot. */
esp_err_t esp_claw_provider_get(esp_claw_provider_t *out_provider);
esp_err_t esp_claw_provider_set(esp_claw_provider_t provider);
const char *esp_claw_provider_name(esp_claw_provider_t provider);

/**
 * Pairing: a browser proves it can see the device. start() makes a
 * six-digit code the display shows (single use, 60 s, five attempts);
 * confirm() exchanges it for a token valid until reboot.
 *
 * start() refuses (ESP_ERR_INVALID_STATE) within
 * ESP_CLAW_PAIRING_START_INTERVAL_MS of the previous start, and after
 * ESP_CLAW_PAIRING_FREE_FAILURES codes in a row ended by wrong attempts it
 * refuses for a lockout that starts at ESP_CLAW_PAIRING_LOCKOUT_MS and
 * doubles with every further failed code, up to
 * ESP_CLAW_PAIRING_LOCKOUT_MAX_MS. A successful pairing ends the lockout
 * sequence. A client on the network therefore cannot cycle codes to guess
 * one.
 */
#define ESP_CLAW_PAIRING_TIMEOUT_MS 60000u
#define ESP_CLAW_PAIRING_START_INTERVAL_MS 10000u
#define ESP_CLAW_PAIRING_FREE_FAILURES 2u
#define ESP_CLAW_PAIRING_LOCKOUT_MS 60000u
#define ESP_CLAW_PAIRING_LOCKOUT_MAX_MS 3600000u
#define ESP_CLAW_PAIRING_TOKEN_CHARS 32u
typedef struct {
    bool (*show)(const char *code, uint32_t timeout_ms, void *user_ctx);
    void (*hide)(void *user_ctx);
    void *user_ctx;
} esp_claw_pairing_display_t;
esp_err_t esp_claw_pairing_set_display(const esp_claw_pairing_display_t *display);
esp_err_t esp_claw_pairing_start(void);
/** ESP_ERR_INVALID_STATE without a live code; ESP_ERR_INVALID_RESPONSE for a
 *  wrong one (the last attempt also ends the code). */
esp_err_t esp_claw_pairing_confirm(const char *code, char *token_out, size_t capacity);
bool esp_claw_pairing_token_valid(const char *token);
/** End a pending code (the device's Cancel or its timeout). Never blocks: it
 *  may run on the UI task. */
void esp_claw_pairing_cancel(void);

/**
 * Handle the bounded portal API. `method` is 0 for GET and 1 for POST. The
 * function owns no request memory and writes only within response.
 *
 * Routes: GET `/claw` sends the browser to the runtime's management server
 * on port 8080; `/api/esp-claw/provider` reads (GET) or, with the pairing
 * token in the JSON body, sets (POST) the provider;
 * `/api/esp-claw/pairing/start` and `/api/esp-claw/pairing/confirm` pair a
 * browser. Anything else is not handled.
 */
bool esp_claw_portal_handle(int method, const char *uri,
                            const uint8_t *body, size_t body_size,
                            char *response, size_t response_capacity,
                            size_t *response_size, uint16_t *status_code,
                            char *content_type, size_t content_type_capacity);

#ifdef __cplusplus
}
#endif
