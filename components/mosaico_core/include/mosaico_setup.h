#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Host unit tests use the full reference profile. Device and GSP builds
 * propagate explicit feature definitions from mosaico_setup.cmake. */
#ifndef MOSAICO_WITH_WIFI_SETUP_UI
#define MOSAICO_WITH_WIFI_SETUP_UI 1
#endif
#ifndef MOSAICO_WITH_XIAOZHI_SETUP_UI
#define MOSAICO_WITH_XIAOZHI_SETUP_UI 1
#endif
#ifndef MOSAICO_WITH_ONBOARDING_UI
#define MOSAICO_WITH_ONBOARDING_UI 1
#endif
#ifndef MOSAICO_WITH_CLAW_WEB
#define MOSAICO_WITH_CLAW_WEB 1
#endif

typedef enum {
  MOSAICO_SETUP_WIFI = 1,
  MOSAICO_SETUP_XIAOZHI = 2,
  MOSAICO_SETUP_HELP = 4,
  MOSAICO_SETUP_CLAW_PAIRING = 8,
} mosaico_setup_page_t;

/* Call on the render owner. Register during product on_start. A product
 * presenter owns its modal lifetime through mosaico_rt_set_product_modal. */
typedef bool (*mosaico_setup_present_fn)(mosaico_setup_page_t page, void *context);
bool mosaico_rt_setup_register(mosaico_setup_page_t page, mosaico_setup_present_fn present,
                               void *context);
bool mosaico_rt_setup_available(mosaico_setup_page_t page);
bool mosaico_rt_setup_open(mosaico_setup_page_t page);

#ifdef __cplusplus
}
#endif
