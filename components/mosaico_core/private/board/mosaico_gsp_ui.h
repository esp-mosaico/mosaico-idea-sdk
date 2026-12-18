/**
 * Framework-private board UI startup and input on ESP-GSP.
 *
 * The framework draws its precompiled system scene: the fragments in components/mosaico_core/ui, linked, compiled
 * and embedded by cmake/mosaico_gsp_bundle.cmake. The device starts it with
 * mosaico_gsp_ui_start(). The PC backend (sim/gsp) gets the same bundle
 * running in the GSP simulator and calls mosaico_gsp_ui_init() on it, the
 * start-up both share.
 *
 * The runtime then runs on the started UI (mosaico_gsp_runtime_start()): its
 * tick on a GSP timer, its touch input from GSP's pointer observer, and the
 * scene's reports through GSP's event callback, all on GSP's render task. The
 * product callbacks run on this thread. ABI v3 composes product-owned Home
 * fragments under the framework chrome.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_gsp.h"
#include "mosaico_product.h"
#include "mosaico_product_scene.h"
#ifdef ESP_PLATFORM
#include "esp_gsp_esp_lcd.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The UI start-up shared by the device and the PC backend. Call it once with
 * the handle of the started UI, before any other GSP call. It refuses a
 * bundle that is not the framework's system scene (a stale or foreign bundle).
 */
esp_gsp_err_t mosaico_gsp_ui_init(esp_gsp_handle_t ui);

#ifdef ESP_PLATFORM
/**
 * Start GSP on the board's display with the embedded system scene, then run
 * mosaico_gsp_ui_init(). `lcd` holds the board's hardware facts: the present
 * target (panel, IO, byte order, TE), touch, the render alignment and the
 * render task. GSP creates and validates the UI on the caller's stack, which
 * needs about 20 KiB (esp_gsp_esp_lcd.h); the board calls this from a task
 * sized for it.
 */
esp_err_t mosaico_gsp_ui_start(const esp_gsp_esp_lcd_config_t *lcd, esp_gsp_handle_t *out_ui);
/**
 * Like mosaico_gsp_ui_start(), but executes `mosaico_gsp_ui_init()` and an
 * optional `prepare` callback on the GSP render task before the first frame
 * is presented, eliminating the post-boot blank-screen flash.
 */
esp_err_t mosaico_gsp_ui_start_prepared(const esp_gsp_esp_lcd_config_t *lcd,
                                        esp_gsp_esp_lcd_prepare_cb_t prepare,
                                        void *prepare_ctx,
                                        esp_gsp_handle_t *out_ui);
#endif

/**
 * Check a descriptor against the compiled system scene before starting board
 * services. NULL selects the reference firmware's placeholder product.
 */
bool mosaico_gsp_runtime_validate_product(
    const mosaico_product_descriptor_t *product, const char **reason);

/**
 * The runtime's entry point. Validates and copies the descriptor, then
 * registers the GSP event callback, pointer observer and 10 ms tick timer.
 * The first tick builds the runtime's surfaces and starts the product on the
 * render task before dispatching queued input. One-shot. `product` NULL runs
 * mosaico_gsp_placeholder_product(); a product must match the compiled
 * Home scene's mode count. Call it
 * after mosaico_gsp_ui_init(), before the runtime's first tick.
 */
esp_gsp_err_t mosaico_gsp_runtime_start(esp_gsp_handle_t ui,
                                        const mosaico_product_descriptor_t *product,
                                        const char **reason);
/**
 * Start the runtime and execute product `on_start()` synchronously inside
 * GSP's pre-first-frame prepare callback on the render task.
 */
esp_gsp_err_t mosaico_gsp_runtime_start_prepared(esp_gsp_handle_t ui,
                                                 const mosaico_product_descriptor_t *product,
                                                 const char **reason);

/** Thread-safe startup status. False with no reason means the first render
 * tick has not completed; false with a reason means initialization failed.
 * The device waits for readiness before starting audio and voice services. */
bool mosaico_gsp_runtime_ready(const char **reason);

/** Begin the boot flow (mosaico_rt_boot_begin()) at the runtime's next tick. */
void mosaico_gsp_runtime_boot(bool provisioned);

/**
 * Post one key edge (key 0 the lock key, 1 the action key) for the runtime's
 * next tick. One producer (the board's button task); false when the queue of
 * 16 edges is full.
 */
bool mosaico_gsp_runtime_post_key(uint8_t key, bool pressed);

/**
 * Queue one remote pointer sample (screen pixels) for the device: the tick
 * replays one per 10 ms, hands it to the runtime as GSP's pointer observer
 * would and injects it into GSP, so a remote stroke drives the UI as a finger
 * does. One producer (the board's RPC task); false when the 64 queued samples
 * are full, before the start, or on the PC backend.
 */
bool mosaico_gsp_runtime_post_pointer(int16_t x, int16_t y, bool pressed);

/**
 * The board's pump around the runtime's tick, on GSP's render task: `before`
 * runs ahead of mosaico_rt_tick() (the board's queued keys, provisioning,
 * voice and product events, external power), `after` behind it (the board's
 * own renderers: the indicator, haptics). Register it before
 * mosaico_gsp_runtime_start(); either may be NULL.
 */
typedef void (*mosaico_gsp_board_pump_t)(uint32_t now);
void mosaico_gsp_runtime_set_board_pump(mosaico_gsp_board_pump_t before,
                                        mosaico_gsp_board_pump_t after);

/** The NULL-descriptor product matches the compiled Home page count. */
const mosaico_product_descriptor_t *mosaico_gsp_placeholder_product(void);

#ifdef __cplusplus
}
#endif
