/* Owns: the expansion-board (subboard) service.
 * Tested by: the firmware builds and real slot EEPROMs; board_subboard_services
 * tests its host twin (sim/mosaico_board_subboard_sim.c), not this file. */
/* Framework boundary for application-owned ESP-Mosaico expansion boards. */
#include "mosaico_board_subboard.h"

#include <ctype.h>
#include <string.h>

#include "bsp/esp_mosaico.h"
#include "bsp/subboard.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

static const char *TAG = "mosaico_subboard";

typedef struct {
    i2c_master_dev_handle_t device[MOSAICO_BOARD_SUBBOARD_SLOT_COUNT];
} bus_context_t;

typedef struct {
    bool started;
    mosaico_board_subboard_board_variant_t variant;
    bus_context_t bus_context;
    mosaico_board_subboard_bus_t bus;
    mosaico_board_subboard_slot_info_t slots[MOSAICO_BOARD_SUBBOARD_SLOT_COUNT];
    mosaico_board_subboard_instance_t instances[MOSAICO_BOARD_SUBBOARD_SLOT_COUNT];
    const mosaico_board_subboard_driver_t *drivers[MOSAICO_BOARD_SUBBOARD_SLOT_COUNT];
} subboard_state_t;

static subboard_state_t s_state;

static bool string_is_valid_id(const char *id)
{
    if (id == NULL || id[0] == '\0') return false;
    for (const unsigned char *cursor = (const unsigned char *)id;
         *cursor != '\0'; ++cursor) {
        if (!isalnum(*cursor) && *cursor != '_' && *cursor != '-' &&
            *cursor != '.') {
            return false;
        }
    }
    return true;
}

bool mosaico_board_subboard_config_validate(
        const mosaico_board_subboard_config_t *config,
        const char **reason)
{
    if (reason != NULL) *reason = NULL;
    if (config == NULL) {
        if (reason != NULL) *reason = "subboard configuration is null";
        return false;
    }
    const size_t base_size = offsetof(mosaico_board_subboard_config_t, driver_count) +
                             sizeof(config->driver_count);
    if (config->abi_version != MOSAICO_BOARD_SUBBOARD_ABI_VERSION ||
        config->struct_size < base_size) {
        if (reason != NULL) *reason = "unsupported subboard configuration ABI";
        return false;
    }
    if (config->driver_count > 0 && config->drivers == NULL) {
        if (reason != NULL) *reason = "subboard driver array is null";
        return false;
    }
    for (size_t i = 0; i < config->driver_count; ++i) {
        const mosaico_board_subboard_driver_t *driver = &config->drivers[i];
        if (!string_is_valid_id(driver->id)) {
            if (reason != NULL) *reason = "subboard driver id is invalid";
            return false;
        }
        if (driver->probe == NULL || driver->start == NULL) {
            if (reason != NULL) *reason = "subboard driver probe/start is missing";
            return false;
        }
    }
    return true;
}

static esp_err_t bus_transfer(void *context, uint8_t device_address,
                              const uint8_t *write_data, size_t write_size,
                              uint8_t *read_data, size_t read_size,
                              uint32_t timeout_ms)
{
    bus_context_t *bus = (bus_context_t *)context;
    if (bus == NULL || (write_size == 0 && read_size == 0) ||
        (write_size > 0 && write_data == NULL) ||
        (read_size > 0 && read_data == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t slot = SIZE_MAX;
    for (size_t i = 0; i < MOSAICO_BOARD_SUBBOARD_SLOT_COUNT; ++i) {
        if (s_state.slots[i].eeprom_address == device_address) {
            slot = i;
            break;
        }
    }
    if (slot == SIZE_MAX || bus->device[slot] == NULL) return ESP_ERR_NOT_FOUND;
    /* The I2C driver takes an int where -1 means "wait forever"; clamp so a
     * large unsigned request can never become an unbounded wait. */
    uint32_t bounded_ms = timeout_ms == 0 ? MOSAICO_BOARD_SUBBOARD_I2C_TIMEOUT_MS
                                          : timeout_ms;
    if (bounded_ms > MOSAICO_BOARD_SUBBOARD_I2C_TIMEOUT_MAX_MS) {
        bounded_ms = MOSAICO_BOARD_SUBBOARD_I2C_TIMEOUT_MAX_MS;
    }
    const int timeout = (int)bounded_ms;
    if (read_size > 0 && write_size > 0) {
        return i2c_master_transmit_receive(bus->device[slot], write_data,
                                           write_size, read_data, read_size,
                                           timeout);
    }
    if (read_size > 0) {
        return i2c_master_receive(bus->device[slot], read_data, read_size,
                                  timeout);
    }
    return i2c_master_transmit(bus->device[slot], write_data, write_size,
                                timeout);
}

static void copy_slot_info(const bsp_subboard_slot_config_t *source,
                           mosaico_board_subboard_slot_info_t *destination)
{
    memset(destination, 0, sizeof(*destination));
    destination->slot = (mosaico_board_subboard_slot_t)source->slot;
    destination->eeprom_address = source->eeprom_addr;
    destination->address_select_gpio = (int16_t)source->address_select_gpio;
    destination->address_select_level = source->address_select_level;
    destination->rotated_180 = source->rotated_180;
    for (size_t i = 0; i < MOSAICO_BOARD_SUBBOARD_CONNECTOR_PIN_COUNT; ++i) {
        destination->connector_gpio[i] = (int16_t)source->connector_gpio[i];
    }
}

static void stop_active_drivers(void)
{
    for (size_t i = 0; i < MOSAICO_BOARD_SUBBOARD_SLOT_COUNT; ++i) {
        const mosaico_board_subboard_driver_t *driver = s_state.drivers[i];
        if (driver != NULL && driver->stop != NULL) {
            driver->stop(&s_state.instances[i], driver->user_context);
        }
        s_state.drivers[i] = NULL;
        memset(&s_state.instances[i], 0, sizeof(s_state.instances[i]));
    }
}

/* The BSP bus outlives the service; the per-slot devices must not, or a
 * stop/start cycle would register them twice. */
static void release_devices(void)
{
    for (size_t i = 0; i < MOSAICO_BOARD_SUBBOARD_SLOT_COUNT; ++i) {
        if (s_state.bus_context.device[i] == NULL) continue;
        const esp_err_t error =
            i2c_master_bus_rm_device(s_state.bus_context.device[i]);
        if (error != ESP_OK) {
            ESP_LOGW(TAG, "Slot %u EEPROM device release failed: %s",
                     (unsigned)i, esp_err_to_name(error));
        }
        s_state.bus_context.device[i] = NULL;
    }
    memset(&s_state.bus, 0, sizeof(s_state.bus));
}

esp_err_t mosaico_board_subboard_start(
        const mosaico_board_subboard_config_t *config)
{
    const char *reason = NULL;
    if (!mosaico_board_subboard_config_validate(config, &reason)) {
        ESP_LOGE(TAG, "Invalid subboard configuration: %s",
                 reason ? reason : "unknown");
        return ESP_ERR_INVALID_ARG;
    }
    if (s_state.started) return ESP_ERR_INVALID_STATE;

    /* subboard_init() selects the correct I2C bus and prepares the
     * address-select GPIOs for the detected board revision. */
    esp_err_t error = bsp_subboard_init();
    if (error != ESP_OK) return error;
    i2c_master_bus_handle_t bus_handle = bsp_subboard_get_i2c_bus();
    if (bus_handle == NULL) return ESP_ERR_INVALID_STATE;
    bsp_board_variant_t board_variant = BSP_BOARD_VARIANT_V1_0;
    error = bsp_board_variant_get(&board_variant);
    if (error != ESP_OK) return error;
    s_state.variant = board_variant == BSP_BOARD_VARIANT_V1_2
        ? MOSAICO_BOARD_SUBBOARD_BOARD_VARIANT_V1_2
        : MOSAICO_BOARD_SUBBOARD_BOARD_VARIANT_V1_0;

    memset(&s_state.bus_context, 0, sizeof(s_state.bus_context));
    memset(s_state.slots, 0, sizeof(s_state.slots));
    for (size_t i = 0; i < MOSAICO_BOARD_SUBBOARD_SLOT_COUNT; ++i) {
        bsp_subboard_slot_config_t slot = {0};
        error = bsp_subboard_get_slot_config((bsp_subboard_slot_t)i, &slot);
        if (error != ESP_OK) {
            release_devices();
            return error;
        }
        copy_slot_info(&slot, &s_state.slots[i]);

        const i2c_device_config_t device_config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = slot.eeprom_addr,
            .scl_speed_hz = 400000,
        };
        error = i2c_master_bus_add_device(bus_handle, &device_config,
                                          &s_state.bus_context.device[i]);
        if (error != ESP_OK) {
            s_state.bus_context.device[i] = NULL;
            release_devices();
            return error;
        }
    }
    s_state.bus.transfer = bus_transfer;
    s_state.bus.context = &s_state.bus_context;
    s_state.started = true;

    esp_err_t first_driver_error = ESP_OK;
    for (size_t slot = 0; slot < MOSAICO_BOARD_SUBBOARD_SLOT_COUNT; ++slot) {
        const mosaico_board_subboard_probe_request_t request = {
            .slot = (mosaico_board_subboard_slot_t)slot,
            .slot_info = &s_state.slots[slot],
            .bus = &s_state.bus,
        };
        for (size_t i = 0; i < config->driver_count; ++i) {
            const mosaico_board_subboard_driver_t *driver = &config->drivers[i];
            error = driver->probe(&request, driver->user_context);
            if (error == ESP_ERR_NOT_FOUND) continue;
            if (error != ESP_OK) {
                ESP_LOGW(TAG, "Driver %s probe failed on slot %u: %s", driver->id,
                         (unsigned)slot, esp_err_to_name(error));
                continue;
            }
            s_state.instances[slot] = (mosaico_board_subboard_instance_t) {
                .slot = (mosaico_board_subboard_slot_t)slot,
                .slot_info = &s_state.slots[slot],
                .bus = &s_state.bus,
                .driver_id = driver->id,
            };
            error = driver->start(&s_state.instances[slot], driver->user_context);
            if (error == ESP_OK) {
                s_state.drivers[slot] = driver;
                ESP_LOGI(TAG, "Driver %s started on slot %u (EEPROM 0x%02X)",
                         driver->id, (unsigned)slot,
                         s_state.slots[slot].eeprom_address);
            } else {
                if (first_driver_error == ESP_OK) first_driver_error = error;
                ESP_LOGW(TAG, "Driver %s start failed on slot %u: %s", driver->id,
                         (unsigned)slot, esp_err_to_name(error));
                memset(&s_state.instances[slot], 0, sizeof(s_state.instances[slot]));
            }
            break;
        }
    }
    return first_driver_error;
}

void mosaico_board_subboard_stop(void)
{
    if (!s_state.started) return;
    stop_active_drivers();
    release_devices();
    s_state.started = false;
}

bool mosaico_board_subboard_is_started(void)
{
    return s_state.started;
}

mosaico_board_subboard_board_variant_t mosaico_board_subboard_board_variant(void)
{
    return s_state.variant;
}

const mosaico_board_subboard_bus_t *mosaico_board_subboard_bus(void)
{
    return s_state.started ? &s_state.bus : NULL;
}

esp_err_t mosaico_board_subboard_get_slot_info(
        mosaico_board_subboard_slot_t slot,
        mosaico_board_subboard_slot_info_t *out_info)
{
    if (out_info == NULL || (unsigned)slot >= MOSAICO_BOARD_SUBBOARD_SLOT_LIMIT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_state.started) return ESP_ERR_INVALID_STATE;
    *out_info = s_state.slots[slot];
    return ESP_OK;
}

esp_err_t mosaico_board_subboard_get_instance(
        mosaico_board_subboard_slot_t slot,
        mosaico_board_subboard_instance_t *out_instance)
{
    if (out_instance == NULL ||
        (unsigned)slot >= MOSAICO_BOARD_SUBBOARD_SLOT_LIMIT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_state.started) return ESP_ERR_INVALID_STATE;
    if (s_state.drivers[slot] == NULL) return ESP_ERR_NOT_FOUND;
    *out_instance = s_state.instances[slot];
    return ESP_OK;
}
