/* Host stand-ins for the NAND storage owner's ESP-IDF and BSP dependencies. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    const char *base_path;
} mosaico_nand_storage_config_t;

typedef enum {
    MOSAICO_NAND_STORAGE_FORMAT_NOT_NEEDED,
    MOSAICO_NAND_STORAGE_RECOVERABLE_FORMAT,
    MOSAICO_NAND_STORAGE_RETRYABLE_IO,
    MOSAICO_NAND_STORAGE_HARDWARE_OR_UNKNOWN,
} mosaico_nand_storage_recoverability_t;

esp_err_t mosaico_nand_storage_mount(const mosaico_nand_storage_config_t *config);
esp_err_t mosaico_nand_storage_format(const mosaico_nand_storage_config_t *config);
mosaico_nand_storage_recoverability_t mosaico_nand_storage_recoverability(void);
esp_err_t mosaico_nand_storage_reclaim(void);

const char *esp_err_to_name(esp_err_t error);

typedef uint32_t nvs_handle_t;
#define NVS_READWRITE 1
esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle);
esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t *value);
esp_err_t nvs_set_u32(nvs_handle_t handle, const char *key, uint32_t value);
esp_err_t nvs_commit(nvs_handle_t handle);
void nvs_close(nvs_handle_t handle);
