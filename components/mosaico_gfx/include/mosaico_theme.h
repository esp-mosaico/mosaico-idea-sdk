// SPDX-License-Identifier: Apache-2.0
/**
 * Official 480x480 ESP-Mosaico visual design tokens: display geometry, corner
 * radii, touch & gesture thresholds, and OLED RGB888 / RGB565 color palette.
 */
#pragma once

#include "mosaico_gfx.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Physical display geometry */
#define MOSAICO_LCD_W                480
#define MOSAICO_LCD_H                480
#define MOSAICO_RADIUS_SCREEN        60
#define MOSAICO_RADIUS_PAGE          40
#define MOSAICO_RADIUS_CARD_L        24
#define MOSAICO_RADIUS_CARD_S        16
#define MOSAICO_RADIUS_BTN           12
#define MOSAICO_RADIUS_ICON          8
#define MOSAICO_RADIUS_PILL          999

/* Layout geometry */
#define MOSAICO_STATUS_BAR_H         48
#define MOSAICO_NAV_BAR_H            64
#define MOSAICO_NAV_BACK_W           96
#define MOSAICO_NAV_ACTION_X         340
#define MOSAICO_NAV_RIGHT_INSET      32
#define MOSAICO_TAB_BAR_X            20
#define MOSAICO_TAB_BAR_Y            394
#define MOSAICO_TAB_BAR_W            440
#define MOSAICO_TAB_BAR_H            66
#define MOSAICO_ROW_H                100
#define MOSAICO_TOUCH_MIN            88
#define MOSAICO_SPACE_UNIT           4
#define MOSAICO_INSET                20
#define MOSAICO_MOTION_MS            190u
#define MOSAICO_TOAST_MS             1700u
#define MOSAICO_TOUCH_DANGER_MIN     96
#define MOSAICO_TOUCH_GAP            12

/* Interaction thresholds */
#define MOSAICO_GESTURE_EDGE_LEFT    60
#define MOSAICO_GESTURE_EDGE_TOP     56
#define MOSAICO_GESTURE_EDGE_BOTTOM  32
#define MOSAICO_GESTURE_AXIS_LOCK    8
#define MOSAICO_GESTURE_COMMIT_PX    110
#define MOSAICO_GESTURE_SWIPE_MIN    60
#define MOSAICO_GESTURE_COMMIT_VEL   0.45f
#define MOSAICO_KEY_HOLD_MS          600u
#define MOSAICO_KEY_DBL_WINDOW_MS    320u

/* RGB888 OLED palette tokens */
#define MOSAICO_RGB_SCREEN           0x000000u
#define MOSAICO_RGB_PAGE             0x0D0D0Du
#define MOSAICO_RGB_GRAY7            0x0D0D0Du
#define MOSAICO_RGB_GRAY6            0x181819u
#define MOSAICO_RGB_HERO             0x242425u
#define MOSAICO_RGB_CC_BG            0x272727u
#define MOSAICO_RGB_GRAY5            0x3B3C3Du
#define MOSAICO_RGB_GRAY4            0x909295u
#define MOSAICO_RGB_GRAY3            0xB4B6BAu
#define MOSAICO_RGB_GRAY2            0xE1E4E9u
#define MOSAICO_RGB_GRAY1            0xEDEFF2u
#define MOSAICO_RGB_GRAY0            0xF9FAFBu
#define MOSAICO_RGB_WHITE            0xFFFFFFu

#define MOSAICO_RGB_TEXT_PRIMARY     0xFCFCFFu
#define MOSAICO_RGB_TEXT_SECONDARY   0x91919Bu
#define MOSAICO_RGB_TEXT_TERTIARY    0xD6D6DEu

#define MOSAICO_RGB_ORANGE           0xFF4C01u
#define MOSAICO_RGB_ORANGE_ACTIVE    0xE64501u
#define MOSAICO_RGB_ORANGE_DISABLED  0x892C07u
#define MOSAICO_RGB_BRAND_RED        0xE8362Du
#define MOSAICO_RGB_STOP             0xB10000u

#define MOSAICO_RGB_OK               0x63C270u
#define MOSAICO_RGB_WARN             0xFDA711u
#define MOSAICO_RGB_ERR              0xFF0000u

#define MOSAICO_RGB_CLASSIC_DIAL     0xE8E8E3u
#define MOSAICO_RGB_CLASSIC_INK      0x202124u
#define MOSAICO_RGB_ORANGE_DIAL      0x161618u
#define MOSAICO_RGB_ORANGE_CREAM     0xF4F1E8u

/* Constant-expression RGB565 palette tokens */
#define MOSAICO_C_BG                 MOSAICO_COLOR565(MOSAICO_RGB_SCREEN)
#define MOSAICO_C_PAGE               MOSAICO_COLOR565(MOSAICO_RGB_PAGE)
#define MOSAICO_C_CARD               MOSAICO_COLOR565(MOSAICO_RGB_GRAY6)
#define MOSAICO_C_HERO               MOSAICO_COLOR565(MOSAICO_RGB_HERO)
#define MOSAICO_C_CC_BG              MOSAICO_COLOR565(MOSAICO_RGB_CC_BG)
#define MOSAICO_C_GRAY5              MOSAICO_COLOR565(MOSAICO_RGB_GRAY5)
#define MOSAICO_C_GRAY4              MOSAICO_COLOR565(MOSAICO_RGB_GRAY4)
#define MOSAICO_C_GRAY3              MOSAICO_COLOR565(MOSAICO_RGB_GRAY3)
#define MOSAICO_C_GRAY2              MOSAICO_COLOR565(MOSAICO_RGB_GRAY2)
#define MOSAICO_C_LIGHT              MOSAICO_COLOR565(MOSAICO_RGB_GRAY1)
#define MOSAICO_C_WHITE              MOSAICO_COLOR565(MOSAICO_RGB_WHITE)
#define MOSAICO_C_TEXT               MOSAICO_COLOR565(MOSAICO_RGB_TEXT_PRIMARY)
#define MOSAICO_C_TEXT_SEC           MOSAICO_COLOR565(MOSAICO_RGB_TEXT_SECONDARY)
#define MOSAICO_C_TEXT_TER           MOSAICO_COLOR565(MOSAICO_RGB_TEXT_TERTIARY)
#define MOSAICO_C_ORANGE             MOSAICO_COLOR565(MOSAICO_RGB_ORANGE)
#define MOSAICO_C_ORANGE_ACT         MOSAICO_COLOR565(MOSAICO_RGB_ORANGE_ACTIVE)
#define MOSAICO_C_ORANGE_DIS         MOSAICO_COLOR565(MOSAICO_RGB_ORANGE_DISABLED)
#define MOSAICO_C_OK                 MOSAICO_COLOR565(MOSAICO_RGB_OK)
#define MOSAICO_C_WARN               MOSAICO_COLOR565(MOSAICO_RGB_WARN)
#define MOSAICO_C_ERR                MOSAICO_COLOR565(MOSAICO_RGB_ERR)
#define MOSAICO_C_STOP               MOSAICO_COLOR565(MOSAICO_RGB_STOP)
#define MOSAICO_C_DANGER_TEXT        MOSAICO_COLOR565(0xFF645Cu)
#define MOSAICO_C_ACCENT_LOW         MOSAICO_COLOR565(0x331D12u)
#define MOSAICO_C_OK_LOW             MOSAICO_COLOR565(0x14291Cu)

/* Unified OLED hairline elevation alphas (1px MOSAICO_C_GRAY5 on pure #000000) */
#define MOSAICO_BORDER_CARD_A        115u
#define MOSAICO_BORDER_FLOAT_A       165u

#ifdef __cplusplus
}
#endif
