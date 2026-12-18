#include <assert.h>
#include <string.h>

#include "mosaico_board_subboard_sim.h"

typedef struct {
    int probes;
    int starts;
    int stops;
    mosaico_board_subboard_slot_t started_slot;
} driver_fixture_t;

static esp_err_t probe_magic(const mosaico_board_subboard_probe_request_t *request,
                             void *context)
{
    driver_fixture_t *fixture = (driver_fixture_t *)context;
    fixture->probes++;
    uint8_t offset = 0;
    uint8_t magic[4] = {0};
    esp_err_t error = request->bus->transfer(
            request->bus->context, request->slot_info->eeprom_address,
            &offset, 1, magic, sizeof(magic), 0);
    if (error != ESP_OK || memcmp(magic, "CAM1", 4) != 0) return ESP_ERR_NOT_FOUND;
    return ESP_OK;
}

static esp_err_t start_driver(const mosaico_board_subboard_instance_t *instance,
                              void *context)
{
    driver_fixture_t *fixture = (driver_fixture_t *)context;
    fixture->starts++;
    fixture->started_slot = instance->slot;
    return ESP_OK;
}

static void stop_driver(const mosaico_board_subboard_instance_t *instance,
                        void *context)
{
    (void)instance;
    driver_fixture_t *fixture = (driver_fixture_t *)context;
    fixture->stops++;
}

static void test_probe_and_lifecycle(void)
{
    mosaico_board_sim_subboard_reset();
    const uint8_t eeprom[] = {'C', 'A', 'M', '1'};
    assert(mosaico_board_sim_subboard_set_slot(
            MOSAICO_BOARD_SUBBOARD_SLOT_LEFT, true, eeprom, sizeof(eeprom)));

    driver_fixture_t fixture = {0};
    const mosaico_board_subboard_driver_t driver = {
        .id = "camera",
        .probe = probe_magic,
        .start = start_driver,
        .stop = stop_driver,
        .user_context = &fixture,
    };
    const mosaico_board_subboard_config_t config =
        MOSAICO_BOARD_SUBBOARD_CONFIG_INIT(&driver, 1);
    assert(mosaico_board_subboard_start(&config) == ESP_OK);
    assert(mosaico_board_subboard_is_started());
    assert(mosaico_board_subboard_board_variant() ==
           MOSAICO_BOARD_SUBBOARD_BOARD_VARIANT_V1_2);
    assert(fixture.probes == 2);
    assert(fixture.starts == 1);
    assert(fixture.started_slot == MOSAICO_BOARD_SUBBOARD_SLOT_LEFT);

    mosaico_board_subboard_slot_info_t right = {0};
    assert(mosaico_board_subboard_get_slot_info(
            MOSAICO_BOARD_SUBBOARD_SLOT_RIGHT, &right) == ESP_OK);
    assert(right.eeprom_address == 0x51);
    assert(right.connector_gpio[0] == 46);
    assert(right.rotated_180);

    mosaico_board_subboard_instance_t instance = {0};
    assert(mosaico_board_subboard_get_instance(
            MOSAICO_BOARD_SUBBOARD_SLOT_LEFT, &instance) == ESP_OK);
    assert(strcmp(instance.driver_id, "camera") == 0);
    assert(mosaico_board_subboard_get_instance(
            MOSAICO_BOARD_SUBBOARD_SLOT_RIGHT, &instance) == ESP_ERR_NOT_FOUND);

    mosaico_board_subboard_stop();
    assert(fixture.stops == 1);
    assert(!mosaico_board_subboard_is_started());
}

static void test_driver_order_and_validation(void)
{
    mosaico_board_sim_subboard_reset();
    driver_fixture_t first = {0};
    driver_fixture_t second = {0};
    const mosaico_board_subboard_driver_t drivers[] = {
        {.id = "first", .probe = probe_magic, .start = start_driver,
         .stop = stop_driver, .user_context = &first},
        {.id = "second", .probe = probe_magic, .start = start_driver,
         .stop = stop_driver, .user_context = &second},
    };
    const mosaico_board_subboard_config_t config =
        MOSAICO_BOARD_SUBBOARD_CONFIG_INIT(drivers, 2);
    assert(mosaico_board_subboard_start(&config) == ESP_OK);
    assert(first.probes == 2);
    assert(first.starts == 0);
    assert(second.probes == 2);
    assert(second.starts == 0);
    mosaico_board_subboard_stop();

    const mosaico_board_subboard_config_t invalid = {
        .abi_version = MOSAICO_BOARD_SUBBOARD_ABI_VERSION,
        .struct_size = sizeof(invalid),
        .drivers = &(mosaico_board_subboard_driver_t) {
            .id = "bad id", .probe = probe_magic, .start = start_driver,
        },
        .driver_count = 1,
    };
    const char *reason = NULL;
    assert(!mosaico_board_subboard_config_validate(&invalid, &reason));
    assert(reason != NULL);
}

static esp_err_t probe_io_error(const mosaico_board_subboard_probe_request_t *request,
                                void *context)
{
    (void)request;
    ((driver_fixture_t *)context)->probes++;
    return ESP_ERR_TIMEOUT;
}

static esp_err_t start_fails(const mosaico_board_subboard_instance_t *instance,
                             void *context)
{
    (void)instance;
    ((driver_fixture_t *)context)->starts++;
    return ESP_ERR_NO_MEM;
}

static void test_probe_error_is_not_degraded(void)
{
    mosaico_board_sim_subboard_reset();
    const uint8_t eeprom[] = {'C', 'A', 'M', '1'};
    assert(mosaico_board_sim_subboard_set_slot(
            MOSAICO_BOARD_SUBBOARD_SLOT_LEFT, true, eeprom, sizeof(eeprom)));
    driver_fixture_t failing = {0};
    driver_fixture_t camera = {0};
    const mosaico_board_subboard_driver_t drivers[] = {
        {.id = "flaky", .probe = probe_io_error, .start = start_driver,
         .user_context = &failing},
        {.id = "camera", .probe = probe_magic, .start = start_driver,
         .stop = stop_driver, .user_context = &camera},
    };
    const mosaico_board_subboard_config_t config =
        MOSAICO_BOARD_SUBBOARD_CONFIG_INIT(drivers, 2);
    /* A failed probe falls through to the next driver, as on the device. */
    assert(mosaico_board_subboard_start(&config) == ESP_OK);
    assert(failing.probes == 2);
    assert(failing.starts == 0);
    assert(camera.starts == 1);
    mosaico_board_subboard_stop();
}

static void test_start_failure_degrades_one_slot(void)
{
    mosaico_board_sim_subboard_reset();
    const uint8_t eeprom[] = {'C', 'A', 'M', '1'};
    assert(mosaico_board_sim_subboard_set_slot(
            MOSAICO_BOARD_SUBBOARD_SLOT_LEFT, true, eeprom, sizeof(eeprom)));
    driver_fixture_t fixture = {0};
    const mosaico_board_subboard_driver_t driver = {
        .id = "camera", .probe = probe_magic, .start = start_fails,
        .stop = stop_driver, .user_context = &fixture,
    };
    const mosaico_board_subboard_config_t config =
        MOSAICO_BOARD_SUBBOARD_CONFIG_INIT(&driver, 1);
    assert(mosaico_board_subboard_start(&config) == ESP_ERR_NO_MEM);
    /* Degraded, not stopped: slot metadata and the bus stay available. */
    assert(mosaico_board_subboard_is_started());
    assert(mosaico_board_subboard_bus() != NULL);
    mosaico_board_subboard_instance_t instance = {0};
    assert(mosaico_board_subboard_get_instance(
            MOSAICO_BOARD_SUBBOARD_SLOT_LEFT, &instance) == ESP_ERR_NOT_FOUND);
    mosaico_board_subboard_stop();
    /* A driver whose start failed is never stopped. */
    assert(fixture.stops == 0);
}

static void test_restart_and_state_errors(void)
{
    mosaico_board_sim_subboard_reset();
    mosaico_board_subboard_slot_info_t info = {0};
    mosaico_board_subboard_instance_t instance = {0};
    assert(mosaico_board_subboard_bus() == NULL);
    assert(mosaico_board_subboard_get_slot_info(
            MOSAICO_BOARD_SUBBOARD_SLOT_LEFT, &info) == ESP_ERR_INVALID_STATE);
    assert(mosaico_board_subboard_get_instance(
            MOSAICO_BOARD_SUBBOARD_SLOT_LEFT, &instance) == ESP_ERR_INVALID_STATE);
    assert(mosaico_board_subboard_get_slot_info(
            MOSAICO_BOARD_SUBBOARD_SLOT_LIMIT, &info) == ESP_ERR_INVALID_ARG);
    assert(mosaico_board_subboard_get_slot_info(
            MOSAICO_BOARD_SUBBOARD_SLOT_LEFT, NULL) == ESP_ERR_INVALID_ARG);

    const uint8_t eeprom[] = {'C', 'A', 'M', '1'};
    assert(mosaico_board_sim_subboard_set_slot(
            MOSAICO_BOARD_SUBBOARD_SLOT_RIGHT, true, eeprom, sizeof(eeprom)));
    driver_fixture_t fixture = {0};
    const mosaico_board_subboard_driver_t driver = {
        .id = "camera", .probe = probe_magic, .start = start_driver,
        .stop = stop_driver, .user_context = &fixture,
    };
    const mosaico_board_subboard_config_t config =
        MOSAICO_BOARD_SUBBOARD_CONFIG_INIT(&driver, 1);
    for (int cycle = 1; cycle <= 2; ++cycle) {
        assert(mosaico_board_subboard_start(&config) == ESP_OK);
        assert(mosaico_board_subboard_start(&config) == ESP_ERR_INVALID_STATE);
        assert(fixture.starts == cycle);
        assert(fixture.started_slot == MOSAICO_BOARD_SUBBOARD_SLOT_RIGHT);
        mosaico_board_subboard_stop();
        assert(fixture.stops == cycle);
        assert(mosaico_board_subboard_get_slot_info(
                MOSAICO_BOARD_SUBBOARD_SLOT_RIGHT, &info) == ESP_ERR_INVALID_STATE);
    }
}

static void test_bus_reaches_only_slot_eeproms(void)
{
    mosaico_board_sim_subboard_reset();
    const uint8_t eeprom[] = {'C', 'A', 'M', '1'};
    assert(mosaico_board_sim_subboard_set_slot(
            MOSAICO_BOARD_SUBBOARD_SLOT_LEFT, true, eeprom, sizeof(eeprom)));
    const mosaico_board_subboard_config_t config =
        MOSAICO_BOARD_SUBBOARD_CONFIG_INIT(NULL, 0);
    assert(mosaico_board_subboard_start(&config) == ESP_OK);
    const mosaico_board_subboard_bus_t *bus = mosaico_board_subboard_bus();
    assert(bus != NULL);
    uint8_t offset = 0;
    uint8_t data[4] = {0};
    assert(bus->transfer(bus->context, 0x50, &offset, 1, data, sizeof(data), 0) ==
           ESP_OK);
    assert(memcmp(data, "CAM1", 4) == 0);
    /* An empty slot and any non-EEPROM address are both absent. */
    assert(bus->transfer(bus->context, 0x51, &offset, 1, data, sizeof(data), 0) ==
           ESP_ERR_NOT_FOUND);
    assert(bus->transfer(bus->context, 0x3C, &offset, 1, data, sizeof(data), 0) ==
           ESP_ERR_NOT_FOUND);
    assert(bus->transfer(bus->context, 0x50, NULL, 0, NULL, 0, 0) ==
           ESP_ERR_INVALID_ARG);
    mosaico_board_subboard_stop();
}

static void test_variant_is_reported(void)
{
    mosaico_board_sim_subboard_reset();
    assert(mosaico_board_subboard_board_variant() ==
           MOSAICO_BOARD_SUBBOARD_BOARD_VARIANT_V1_2);
    mosaico_board_sim_subboard_set_variant(MOSAICO_BOARD_SUBBOARD_BOARD_VARIANT_V1_0);
    assert(mosaico_board_subboard_board_variant() ==
           MOSAICO_BOARD_SUBBOARD_BOARD_VARIANT_V1_0);
    mosaico_board_sim_subboard_reset();
    assert(mosaico_board_subboard_board_variant() ==
           MOSAICO_BOARD_SUBBOARD_BOARD_VARIANT_V1_2);
}

int main(void)
{
    test_probe_and_lifecycle();
    test_driver_order_and_validation();
    test_probe_error_is_not_degraded();
    test_start_failure_degrades_one_slot();
    test_restart_and_state_errors();
    test_bus_reaches_only_slot_eeproms();
    test_variant_is_reported();
    return 0;
}
