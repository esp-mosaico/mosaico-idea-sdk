/** Minimal product entry point. System interaction stays in the baseline. */
#include "esp_log.h"
#include "esp_iris.h"
#include "nvs_flash.h"
#include "mosaico_board_product.h"
#include "mosaico_iris.h"
#include "mosaico_product_manifest.h"

#ifndef MOSAICO_PRODUCT_DESCRIPTOR_GETTER
#error "MOSAICO_PRODUCT_DESCRIPTOR_GETTER must come from product.json"
#endif

#ifdef MOSAICO_PRODUCT_BOARD_CONFIG_GETTER
extern const mosaico_board_config_t *MOSAICO_PRODUCT_BOARD_CONFIG_GETTER(void);
#endif
extern const mosaico_product_descriptor_t *MOSAICO_PRODUCT_DESCRIPTOR_GETTER(void);

static const mosaico_board_config_t *product_board_config_get_default(
    const mosaico_product_descriptor_t *descriptor)
{
#ifdef MOSAICO_PRODUCT_BOARD_CONFIG_GETTER
    (void)descriptor;
    return MOSAICO_PRODUCT_BOARD_CONFIG_GETTER();
#else
    static mosaico_board_config_t config;
    if (!config.abi_version) {
        config = (mosaico_board_config_t)MOSAICO_BOARD_CONFIG_INIT(descriptor);
    }
    return &config;
#endif
}

void app_main(void)
{
    esp_err_t error = nvs_flash_init();
    if (error != ESP_OK) {
        ESP_LOGE("product",
                 "NVS initialization failed; stored data preserved: %s",
                 esp_err_to_name(error));
        return;
    }

    /* Track failures in product initialization before starting the USB link. */
    error = esp_iris_boot_probe();
    if (error != ESP_OK) {
        ESP_LOGE("product", "ESP-Iris boot tracking failed: %s", esp_err_to_name(error));
        return;
    }

    const mosaico_product_descriptor_t *descriptor =
        MOSAICO_PRODUCT_DESCRIPTOR_GETTER();
    const char *contract_error = NULL;
    if (!mosaico_product_contract_validate(&mosaico_product_manifest_contract,
                                         descriptor, &contract_error)) {
        ESP_LOGE("product", "Product manifest mismatch: %s",
                 contract_error ? contract_error : "unknown");
        return;
    }

    const mosaico_board_config_t *config =
        product_board_config_get_default(descriptor);
    if (config == NULL || config->product != descriptor) {
        ESP_LOGE("product", "Board config and manifest select different products");
        return;
    }
#ifdef MOSAICO_FRAMEWORK_ENABLE_IRIS
    error = mosaico_iris_prepare_screen();
    if (error != ESP_OK) {
        ESP_LOGE("product", "Screen capture initialization failed: %s",
                 esp_err_to_name(error));
        return;
    }
#endif

    if (!mosaico_board_start_ex(config)) {
        ESP_LOGE("product", "Mosaico IDEA SDK startup failed");
        return;
    }

    error = mosaico_iris_start();
    if (error != ESP_OK) {
        ESP_LOGE("product", "ESP-Iris startup failed: %s",
                 esp_err_to_name(error));
    }
}
