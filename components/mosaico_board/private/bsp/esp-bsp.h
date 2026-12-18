/*
 * [MOSAICO] Compatibility aggregator mapping the ESP-Mosaico BSP
 * (github.com/esp-mosaico/esp-mosaico-bsp, bundled read-only under
 * third_party/esp-mosaico and anchored in cmake/mosaico_baseline.cmake) onto
 * the narrow BSP surface mosaico_board consumes; every naming difference is
 * bridged here instead of patching the BSP.
 */
#pragma once

#include "bsp/esp_mosaico.h"
#include "bsp/display.h"
#include "bsp/audio.h"
#include "bsp/power.h"
#include "bsp/button.h"
#include "bsp/led.h"

/* Physical keys. The BSP owns only the lock key (schematic AI-BUTTON, GPIO7);
 * the action key is the BOOT button, which doubles as the download-mode strap
 * and a user-programmable key at runtime, so the board layer creates it here.
 * Both are active low against a tactile switch to ground. */
#define BSP_KEY_LOCK_INDEX      0
#define BSP_KEY_ACTION_INDEX    1
#define BSP_KEY_COUNT           2
#define BSP_BUTTON_ACTION_GPIO  GPIO_NUM_61

/* I2S pin aliases: mosaico naming -> Mosaico naming. */
#define BSP_I2S_MCLK  BSP_AUDIO_I2S_MCLK
#define BSP_I2S_SCLK  BSP_AUDIO_I2S_SCLK
#define BSP_I2S_LCLK  BSP_AUDIO_I2S_LRCLK
#define BSP_I2S_DOUT  BSP_AUDIO_I2S_SDOUT
#define BSP_I2S_DSIN  BSP_AUDIO_I2S_DSIN

/* The Mosaico BSP keeps the panel/io/bus singletons alive for the process
 * lifetime (no delete path). Failed-start cleanup blanks the panel instead. */
static inline void bsp_display_delete(void)
{
    (void)bsp_display_off();
}
