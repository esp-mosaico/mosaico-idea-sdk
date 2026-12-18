/* Host implementation of the framework expansion-board service. */
#include "mosaico_board_subboard_sim.h"

#include <ctype.h>
#include <pthread.h>
#include <string.h>

#define SIM_SUBBOARD_EEPROM_BYTES 256u

typedef struct {
    bool present;
    uint8_t offset;
    uint8_t data[SIM_SUBBOARD_EEPROM_BYTES];
} sim_eeprom_t;

typedef struct {
    pthread_mutex_t lock;
    bool started;
    mosaico_board_subboard_board_variant_t variant;
    sim_eeprom_t eeprom[MOSAICO_BOARD_SUBBOARD_SLOT_COUNT];
    mosaico_board_subboard_slot_info_t slots[MOSAICO_BOARD_SUBBOARD_SLOT_COUNT];
    mosaico_board_subboard_bus_t bus;
    mosaico_board_subboard_instance_t instances[MOSAICO_BOARD_SUBBOARD_SLOT_COUNT];
    const mosaico_board_subboard_driver_t *drivers[MOSAICO_BOARD_SUBBOARD_SLOT_COUNT];
} sim_subboard_t;

static sim_subboard_t s_sim = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .variant = MOSAICO_BOARD_SUBBOARD_BOARD_VARIANT_V1_2,
};

static bool valid_slot(mosaico_board_subboard_slot_t slot)
{
    return slot >= MOSAICO_BOARD_SUBBOARD_SLOT_LEFT &&
           slot < MOSAICO_BOARD_SUBBOARD_SLOT_LIMIT;
}

static bool valid_id(const char *id)
{
    if (id == NULL || id[0] == '\0') return false;
    for (const unsigned char *cursor = (const unsigned char *)id;
         *cursor != '\0'; ++cursor) {
        if (!isalnum(*cursor) && *cursor != '_' && *cursor != '-' &&
            *cursor != '.') return false;
    }
    return true;
}

static bool validate_config(const mosaico_board_subboard_config_t *config)
{
    if (config == NULL || config->abi_version != MOSAICO_BOARD_SUBBOARD_ABI_VERSION ||
        config->struct_size < offsetof(mosaico_board_subboard_config_t, driver_count) +
                               sizeof(config->driver_count) ||
        (config->driver_count > 0 && config->drivers == NULL)) return false;
    for (size_t i = 0; i < config->driver_count; ++i) {
        if (!valid_id(config->drivers[i].id) ||
            config->drivers[i].probe == NULL ||
            config->drivers[i].start == NULL) return false;
    }
    return true;
}

static esp_err_t sim_transfer(void *context, uint8_t address,
                              const uint8_t *write_data, size_t write_size,
                              uint8_t *read_data, size_t read_size,
                              uint32_t timeout_ms)
{
    (void)timeout_ms;
    sim_subboard_t *state = (sim_subboard_t *)context;
    if (state == NULL || (write_size == 0 && read_size == 0) ||
        (write_size > 0 && write_data == NULL) ||
        (read_size > 0 && read_data == NULL)) return ESP_ERR_INVALID_ARG;
    pthread_mutex_lock(&state->lock);
    size_t index = SIZE_MAX;
    for (size_t i = 0; i < MOSAICO_BOARD_SUBBOARD_SLOT_COUNT; ++i) {
        if (state->slots[i].eeprom_address == address) {
            index = i;
            break;
        }
    }
    if (index == SIZE_MAX || !state->eeprom[index].present) {
        pthread_mutex_unlock(&state->lock);
        return ESP_ERR_NOT_FOUND;
    }
    sim_eeprom_t *eeprom = &state->eeprom[index];
    if (write_size > 0) {
        const uint8_t offset = write_data[0];
        if (write_size > 1) {
            if ((size_t)offset + write_size - 1 > SIM_SUBBOARD_EEPROM_BYTES) {
                pthread_mutex_unlock(&state->lock);
                return ESP_ERR_INVALID_SIZE;
            }
            memcpy(eeprom->data + offset, write_data + 1, write_size - 1);
        }
        eeprom->offset = (uint8_t)(offset + (write_size - 1));
    }
    if (read_size > 0) {
        if ((size_t)eeprom->offset + read_size > SIM_SUBBOARD_EEPROM_BYTES) {
            pthread_mutex_unlock(&state->lock);
            return ESP_ERR_INVALID_SIZE;
        }
        memcpy(read_data, eeprom->data + eeprom->offset, read_size);
        eeprom->offset = (uint8_t)(eeprom->offset + read_size);
    }
    pthread_mutex_unlock(&state->lock);
    return ESP_OK;
}

bool mosaico_board_subboard_config_validate(
        const mosaico_board_subboard_config_t *config,
        const char **reason)
{
    if (reason != NULL) *reason = NULL;
    if (validate_config(config)) return true;
    if (reason != NULL) *reason = "invalid subboard configuration";
    return false;
}

static void fill_slot_info(sim_subboard_t *state)
{
    state->slots[0] = (mosaico_board_subboard_slot_info_t) {
        .slot = MOSAICO_BOARD_SUBBOARD_SLOT_LEFT,
        .eeprom_address = 0x50,
        .address_select_gpio = 14,
        .address_select_level = 0,
        .connector_gpio = {53, 48, 13, 12, 14, 4},
        .rotated_180 = false,
    };
    state->slots[1] = (mosaico_board_subboard_slot_info_t) {
        .slot = MOSAICO_BOARD_SUBBOARD_SLOT_RIGHT,
        .eeprom_address = 0x51,
        .address_select_gpio = 39,
        .address_select_level = 1,
        .connector_gpio = {46, 47, 11, 10, 39, 5},
        .rotated_180 = true,
    };
}

void mosaico_board_sim_subboard_reset(void)
{
    mosaico_board_subboard_stop();
    pthread_mutex_lock(&s_sim.lock);
    memset(s_sim.eeprom, 0, sizeof(s_sim.eeprom));
    memset(s_sim.instances, 0, sizeof(s_sim.instances));
    memset(s_sim.drivers, 0, sizeof(s_sim.drivers));
    fill_slot_info(&s_sim);
    s_sim.bus = (mosaico_board_subboard_bus_t) {
        .transfer = sim_transfer,
        .context = &s_sim,
    };
    s_sim.started = false;
    s_sim.variant = MOSAICO_BOARD_SUBBOARD_BOARD_VARIANT_V1_2;
    pthread_mutex_unlock(&s_sim.lock);
}

void mosaico_board_sim_subboard_set_variant(
        mosaico_board_subboard_board_variant_t variant)
{
    pthread_mutex_lock(&s_sim.lock);
    s_sim.variant = variant;
    pthread_mutex_unlock(&s_sim.lock);
}

bool mosaico_board_sim_subboard_set_slot(
        mosaico_board_subboard_slot_t slot,
        bool present,
        const void *eeprom_data,
        size_t eeprom_size)
{
    if (!valid_slot(slot) || eeprom_size > SIM_SUBBOARD_EEPROM_BYTES ||
        (eeprom_size > 0 && eeprom_data == NULL)) return false;
    pthread_mutex_lock(&s_sim.lock);
    s_sim.eeprom[slot].present = present;
    s_sim.eeprom[slot].offset = 0;
    memset(s_sim.eeprom[slot].data, 0, SIM_SUBBOARD_EEPROM_BYTES);
    if (eeprom_size > 0) memcpy(s_sim.eeprom[slot].data, eeprom_data, eeprom_size);
    pthread_mutex_unlock(&s_sim.lock);
    return true;
}

esp_err_t mosaico_board_subboard_start(
        const mosaico_board_subboard_config_t *config)
{
    const char *reason = NULL;
    if (!mosaico_board_subboard_config_validate(config, &reason)) return ESP_ERR_INVALID_ARG;
    pthread_mutex_lock(&s_sim.lock);
    if (s_sim.started) {
        pthread_mutex_unlock(&s_sim.lock);
        return ESP_ERR_INVALID_STATE;
    }
    fill_slot_info(&s_sim);
    s_sim.bus = (mosaico_board_subboard_bus_t) {
        .transfer = sim_transfer,
        .context = &s_sim,
    };
    s_sim.started = true;
    pthread_mutex_unlock(&s_sim.lock);

    esp_err_t first_error = ESP_OK;
    for (size_t slot = 0; slot < MOSAICO_BOARD_SUBBOARD_SLOT_COUNT; ++slot) {
        const mosaico_board_subboard_probe_request_t request = {
            .slot = (mosaico_board_subboard_slot_t)slot,
            .slot_info = &s_sim.slots[slot],
            .bus = &s_sim.bus,
        };
        for (size_t i = 0; i < config->driver_count; ++i) {
            const mosaico_board_subboard_driver_t *driver = &config->drivers[i];
            esp_err_t error = driver->probe(&request, driver->user_context);
            /* Like the device service, a failed probe only moves on to the
             * next driver; only a failed start reports a degraded service. */
            if (error != ESP_OK) continue;
            s_sim.instances[slot] = (mosaico_board_subboard_instance_t) {
                .slot = (mosaico_board_subboard_slot_t)slot,
                .slot_info = &s_sim.slots[slot],
                .bus = &s_sim.bus,
                .driver_id = driver->id,
            };
            error = driver->start(&s_sim.instances[slot], driver->user_context);
            if (error == ESP_OK) s_sim.drivers[slot] = driver;
            else {
                if (first_error == ESP_OK) first_error = error;
                memset(&s_sim.instances[slot], 0, sizeof(s_sim.instances[slot]));
            }
            break;
        }
    }
    return first_error;
}

void mosaico_board_subboard_stop(void)
{
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.started) {
        pthread_mutex_unlock(&s_sim.lock);
        return;
    }
    pthread_mutex_unlock(&s_sim.lock);
    for (size_t i = 0; i < MOSAICO_BOARD_SUBBOARD_SLOT_COUNT; ++i) {
        const mosaico_board_subboard_driver_t *driver = s_sim.drivers[i];
        if (driver != NULL && driver->stop != NULL) {
            driver->stop(&s_sim.instances[i], driver->user_context);
        }
    }
    pthread_mutex_lock(&s_sim.lock);
    memset(s_sim.drivers, 0, sizeof(s_sim.drivers));
    memset(s_sim.instances, 0, sizeof(s_sim.instances));
    s_sim.started = false;
    pthread_mutex_unlock(&s_sim.lock);
}

bool mosaico_board_subboard_is_started(void)
{
    pthread_mutex_lock(&s_sim.lock);
    bool started = s_sim.started;
    pthread_mutex_unlock(&s_sim.lock);
    return started;
}

mosaico_board_subboard_board_variant_t mosaico_board_subboard_board_variant(void)
{
    pthread_mutex_lock(&s_sim.lock);
    const mosaico_board_subboard_board_variant_t variant = s_sim.variant;
    pthread_mutex_unlock(&s_sim.lock);
    return variant;
}

const mosaico_board_subboard_bus_t *mosaico_board_subboard_bus(void)
{
    return mosaico_board_subboard_is_started() ? &s_sim.bus : NULL;
}

esp_err_t mosaico_board_subboard_get_slot_info(
        mosaico_board_subboard_slot_t slot,
        mosaico_board_subboard_slot_info_t *out_info)
{
    if (!valid_slot(slot) || out_info == NULL) return ESP_ERR_INVALID_ARG;
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.started) {
        pthread_mutex_unlock(&s_sim.lock);
        return ESP_ERR_INVALID_STATE;
    }
    *out_info = s_sim.slots[slot];
    pthread_mutex_unlock(&s_sim.lock);
    return ESP_OK;
}

esp_err_t mosaico_board_subboard_get_instance(
        mosaico_board_subboard_slot_t slot,
        mosaico_board_subboard_instance_t *out_instance)
{
    if (!valid_slot(slot) || out_instance == NULL) return ESP_ERR_INVALID_ARG;
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.started) {
        pthread_mutex_unlock(&s_sim.lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (s_sim.drivers[slot] == NULL) {
        pthread_mutex_unlock(&s_sim.lock);
        return ESP_ERR_NOT_FOUND;
    }
    *out_instance = s_sim.instances[slot];
    pthread_mutex_unlock(&s_sim.lock);
    return ESP_OK;
}
