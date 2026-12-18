/**
 * Framework-owned expansion-board service for ESP-Mosaico.
 *
 * The BSP owns physical pins and board-revision differences. This service
 * owns the application boundary: it exposes stable slot metadata, a bounded
 * I2C transaction function for the slot identification EEPROMs, and driver
 * lifecycle/slot arbitration.
 *
 * The bus is deliberately limited to the two identification EEPROMs. Drivers
 * reach the subboard's own peripherals (ADC, buttons, camera) through the
 * connector GPIOs in mosaico_board_subboard_slot_info_t.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_BOARD_SUBBOARD_ABI_VERSION 1u
#define MOSAICO_BOARD_SUBBOARD_SLOT_COUNT 2u
#define MOSAICO_BOARD_SUBBOARD_CONNECTOR_PIN_COUNT 6u
#define MOSAICO_BOARD_SUBBOARD_I2C_TIMEOUT_MS 100u
/** Longer requests are clamped so a transfer can never block indefinitely. */
#define MOSAICO_BOARD_SUBBOARD_I2C_TIMEOUT_MAX_MS 1000u

typedef enum {
    MOSAICO_BOARD_SUBBOARD_SLOT_LEFT = 0,
    MOSAICO_BOARD_SUBBOARD_SLOT_RIGHT,
    MOSAICO_BOARD_SUBBOARD_SLOT_LIMIT,
} mosaico_board_subboard_slot_t;

typedef enum {
    MOSAICO_BOARD_SUBBOARD_BOARD_VARIANT_UNKNOWN = 0,
    /* v1.0 and v1.1 share the same subboard wiring. */
    MOSAICO_BOARD_SUBBOARD_BOARD_VARIANT_V1_0,
    MOSAICO_BOARD_SUBBOARD_BOARD_VARIANT_V1_2,
} mosaico_board_subboard_board_variant_t;

/** Stable, read-only description of one physical connector. */
typedef struct {
    mosaico_board_subboard_slot_t slot;
    uint8_t eeprom_address;
    int16_t address_select_gpio;
    uint8_t address_select_level;
    int16_t connector_gpio[MOSAICO_BOARD_SUBBOARD_CONNECTOR_PIN_COUNT];
    bool rotated_180;
} mosaico_board_subboard_slot_info_t;

/**
 * Transfer one transaction to a slot identification EEPROM.
 *
 * device_address must be one slot's eeprom_address; any other address
 * returns ESP_ERR_NOT_FOUND. The callback is serialized by the ESP-IDF I2C
 * driver. Product drivers must still serialize multi-transaction protocols
 * when a transaction sequence has to be atomic. A zero timeout selects
 * MOSAICO_BOARD_SUBBOARD_I2C_TIMEOUT_MS; longer requests are clamped to
 * MOSAICO_BOARD_SUBBOARD_I2C_TIMEOUT_MAX_MS.
 */
typedef esp_err_t (*mosaico_board_subboard_i2c_transfer_fn)(
        void *context,
        uint8_t device_address,
        const uint8_t *write_data,
        size_t write_size,
        uint8_t *read_data,
        size_t read_size,
        uint32_t timeout_ms);

typedef struct {
    mosaico_board_subboard_i2c_transfer_fn transfer;
    void *context;
} mosaico_board_subboard_bus_t;

typedef struct {
    mosaico_board_subboard_slot_t slot;
    const mosaico_board_subboard_slot_info_t *slot_info;
    const mosaico_board_subboard_bus_t *bus;
} mosaico_board_subboard_probe_request_t;

typedef struct {
    mosaico_board_subboard_slot_t slot;
    const mosaico_board_subboard_slot_info_t *slot_info;
    const mosaico_board_subboard_bus_t *bus;
    const char *driver_id;
} mosaico_board_subboard_instance_t;

typedef esp_err_t (*mosaico_board_subboard_probe_fn)(
        const mosaico_board_subboard_probe_request_t *request,
        void *user_context);
typedef esp_err_t (*mosaico_board_subboard_start_fn)(
        const mosaico_board_subboard_instance_t *instance,
        void *user_context);
typedef void (*mosaico_board_subboard_stop_fn)(
        const mosaico_board_subboard_instance_t *instance,
        void *user_context);

/** One product-owned subboard driver. Drivers are tried in declaration order. */
typedef struct {
    const char *id; /* Stable diagnostic/configuration identifier. */
    mosaico_board_subboard_probe_fn probe;
    mosaico_board_subboard_start_fn start;
    mosaico_board_subboard_stop_fn stop;
    void *user_context;
} mosaico_board_subboard_driver_t;

typedef struct {
    uint32_t abi_version;
    uint32_t struct_size;
    const mosaico_board_subboard_driver_t *drivers;
    size_t driver_count;
} mosaico_board_subboard_config_t;

#define MOSAICO_BOARD_SUBBOARD_CONFIG_INIT(driver_array, driver_count_value) \
    { \
        .abi_version = MOSAICO_BOARD_SUBBOARD_ABI_VERSION, \
        .struct_size = sizeof(mosaico_board_subboard_config_t), \
        .drivers = (driver_array), \
        .driver_count = (driver_count_value), \
    }

bool mosaico_board_subboard_config_validate(
        const mosaico_board_subboard_config_t *config,
        const char **reason);

/** Initialize the BSP expansion resources and probe declared drivers. */
esp_err_t mosaico_board_subboard_start(
        const mosaico_board_subboard_config_t *config);

/**
 * Stop active drivers and release the slot EEPROM devices. The BSP bus remains
 * initialized for the device lifetime, so the service may be started again.
 */
void mosaico_board_subboard_stop(void);

bool mosaico_board_subboard_is_started(void);
mosaico_board_subboard_board_variant_t mosaico_board_subboard_board_variant(void);
const mosaico_board_subboard_bus_t *mosaico_board_subboard_bus(void);

/* Both getters return ESP_ERR_INVALID_STATE before start and after stop. */
esp_err_t mosaico_board_subboard_get_slot_info(
        mosaico_board_subboard_slot_t slot,
        mosaico_board_subboard_slot_info_t *out_info);
esp_err_t mosaico_board_subboard_get_instance(
        mosaico_board_subboard_slot_t slot,
        mosaico_board_subboard_instance_t *out_instance);

#ifdef __cplusplus
}
#endif
