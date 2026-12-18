/* The PC lifecycle of the framework's GSP UI. sim_bridge's default main
 * connects to the GSP simulator, which runs the bundle, and calls
 * gsp_bridge_app_init() with the running UI; the start-up is the device's
 * (mosaico_gsp_ui_init). Afterwards the backend waits for callbacks until the
 * runner stops it.
 *
 * MOSAICO_GSP_READY_FILE, when set, names a file written once the start-up's
 * writes have reached a rendered frame (esp_gsp_flush), so a harness knows
 * when it may capture (tools/gsp_sim_run.py). */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "gsp_sim_bridge.h"
#include "mosaico_gsp_ui.h"

esp_gsp_err_t gsp_bridge_app_init(esp_gsp_handle_t ui)
{
    esp_gsp_err_t err = mosaico_gsp_ui_init(ui);
    if (err != ESP_GSP_OK) {
        fprintf(stderr, "mosaico_gsp_backend: the running bundle is not the system scene (%d)\n",
                err);
        return err;
    }
    err = esp_gsp_flush(ui, 5000);
    if (err != ESP_GSP_OK) {
        fprintf(stderr, "mosaico_gsp_backend: render fence failed (%d)\n", err);
        return err;
    }
    const char *ready = getenv("MOSAICO_GSP_READY_FILE");
    if (ready != NULL && ready[0] != '\0') {
        FILE *file = fopen(ready, "w");
        const bool written = file != NULL && fputs("ready\n", file) >= 0;
        if (file == NULL || fclose(file) != 0 || !written) {
            fprintf(stderr, "mosaico_gsp_backend: cannot write %s\n", ready);
            return ESP_GSP_FAIL;
        }
    }
    fprintf(stderr, "mosaico_gsp_backend: system scene ready\n");
    return ESP_GSP_OK;
}

void gsp_bridge_app_deinit(esp_gsp_handle_t ui)
{
    (void)ui; /* The static scene holds no application state. */
}
