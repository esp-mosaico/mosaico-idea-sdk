/* Owns: mosaico_gsp_ui_init(), the start-up the device and the PC share.
 * Tested by: gsp_system_scene (tools/gsp_sim_run.py --check),
 * tools/gsp_runtime_run.py. */
/* The framework UI start-up on ESP-GSP, shared by the device
 * (mosaico_gsp_device_start.c) and the PC backend (sim/gsp/platform_pc.c):
 * it checks that the started bundle is the system scene. Both run the same
 * bundle: embedded on the board, loaded by the GSP simulator on the PC. Only
 * published esp_gsp.h calls and the bundle's generated helpers are used, so
 * the same source compiles against the device library and the simulator
 * bridge. */
#include "mosaico_gsp_ui.h"

#include <stddef.h>

#include "mosaico_system_gsp.h"

typedef esp_err_t (*info_fn)(esp_gsp_handle_t, esp_gsp_component_info_t *);

/* Objects every system scene holds: the Home page flow and the control
 * centre's drawer, the navigation roots the runtime drives. Their component
 * keys are hashes of their names, stable across scene edits; a bundle without
 * them is not ours. */
static const info_fn k_system_objects[] = {
    gsp_system_home_get_info,
    gsp_system_panel_get_info,
};

esp_gsp_err_t mosaico_gsp_ui_init(esp_gsp_handle_t ui)
{
    if (ui == NULL) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < sizeof(k_system_objects) / sizeof(k_system_objects[0]); ++i) {
        esp_gsp_component_info_t info;
        const esp_gsp_err_t err = (esp_gsp_err_t)k_system_objects[i](ui, &info);
        if (err != ESP_GSP_OK) {
            return err;
        }
    }
    return ESP_GSP_OK;
}
