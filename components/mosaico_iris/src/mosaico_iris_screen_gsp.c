/* ESP-Iris screen capture with the ESP-GSP UI backend.
 *
 * GSP renders in partitions and hands each to esp_display_present. A linker
 * wrapper around esp_display_presenter_submit_buffer() copies every partition
 * into a PSRAM shadow of the screen before the presenter converts it for the
 * panel, so a capture is the documented little-endian RGB565 frame the panel
 * receives. mosaico_iris_prepare_screen() must run before GSP's first frame:
 * GSP repaints only what changes, so the shadow is complete only once every
 * pixel has been presented at least once; a capture waits for that.
 *
 * Adapted from esp-mosaico-vibe's projects/hello_world/main/iris_screen_mirror.c
 * (Apache-2.0), the same mirror the esp-mosaico-utils Recovery uses. */
#include "mosaico_iris.h"
#include "mosaico_iris_screen.h"
#include "sdkconfig.h"

#if !CONFIG_MOSAICO_IRIS_DEV_PUSH_VERIFY
__attribute__((weak)) bool mosaico_te_snap_ready(void)
{
    return false;
}
__attribute__((weak)) bool mosaico_te_snap_copy_rgb565_le(uint8_t *dst_le, size_t pixel_count,
                                                          uint16_t width, uint16_t height)
{
    (void)dst_le; (void)pixel_count; (void)width; (void)height;
    return false;
}
#endif

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "bsp/display.h"
#include "esp_display_present.h"
#include "esp_heap_caps.h"
#include "esp_iris.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define SCREEN_BYTES_PER_PIXEL 2U
#define SCREEN_STRIDE ((size_t)BSP_LCD_H_RES * SCREEN_BYTES_PER_PIXEL)
#define SCREEN_FRAME_BYTES (SCREEN_STRIDE * BSP_LCD_V_RES)
#define SCREEN_PIXELS ((size_t)BSP_LCD_H_RES * BSP_LCD_V_RES)
#define COVERAGE_WORD_BITS 32U
#define COVERAGE_WORDS_PER_ROW \
    (((size_t)BSP_LCD_H_RES + COVERAGE_WORD_BITS - 1U) / COVERAGE_WORD_BITS)
#define COVERAGE_BYTES (COVERAGE_WORDS_PER_ROW * BSP_LCD_V_RES * sizeof(uint32_t))
#define FULL_FRAME_TIMEOUT_MS 2000U

typedef struct {
    uint8_t *shadow;
    uint8_t *capture;
    uint32_t *coverage;
    size_t covered_pixels;
    SemaphoreHandle_t lock;
    StaticSemaphore_t lock_storage;
    SemaphoreHandle_t frame_ready;
    StaticSemaphore_t frame_ready_storage;
    bool capture_ready;
    bool warming;
    bool registered;
} screen_mirror_t;

static const char *TAG = "mosaico_iris";
static screen_mirror_t s_mirror;

static void release_capture(screen_mirror_t *mirror)
{
    uint8_t *capture = NULL;
    if (xSemaphoreTake(mirror->lock, portMAX_DELAY) == pdTRUE) {
        capture = mirror->capture;
        mirror->capture = NULL;
        mirror->capture_ready = false;
        xSemaphoreGive(mirror->lock);
    }
    heap_caps_free(capture);
}

static uint32_t coverage_mask(unsigned first, unsigned last)
{
    const uint32_t lower = UINT32_MAX << first;
    const uint32_t upper = last == 31U ? UINT32_MAX : (UINT32_C(1) << (last + 1U)) - 1U;
    return lower & upper;
}

/* Called with the lock held; true once every pixel has been presented. */
static bool mark_coverage(screen_mirror_t *mirror, const esp_display_present_area_t *area)
{
    const size_t first_word = (size_t)area->x1 / COVERAGE_WORD_BITS;
    const size_t last_word = (size_t)area->x2 / COVERAGE_WORD_BITS;
    for (int32_t y = area->y1; y <= area->y2; ++y) {
        uint32_t *row = mirror->coverage + (size_t)y * COVERAGE_WORDS_PER_ROW;
        for (size_t word = first_word; word <= last_word; ++word) {
            const unsigned first = word == first_word ? (unsigned)area->x1 % COVERAGE_WORD_BITS : 0U;
            const unsigned last = word == last_word ? (unsigned)area->x2 % COVERAGE_WORD_BITS
                                                    : COVERAGE_WORD_BITS - 1U;
            const uint32_t mask = coverage_mask(first, last);
            mirror->covered_pixels += (size_t)__builtin_popcount(mask & ~row[word]);
            row[word] |= mask;
        }
    }
    if (mirror->covered_pixels < SCREEN_PIXELS) {
        return false;
    }
    mirror->warming = false;
    return true;
}

static esp_err_t snapshot_frame(screen_mirror_t *mirror)
{
    if (xSemaphoreTake(mirror->lock, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (mirror->capture == NULL || mirror->shadow == NULL) {
        xSemaphoreGive(mirror->lock);
        return ESP_ERR_INVALID_STATE;
    }
#if !CONFIG_MOSAICO_IRIS_DEV_PUSH_VERIFY
    if (!mosaico_te_snap_copy_rgb565_le(mirror->capture, SCREEN_PIXELS,
                                        BSP_LCD_H_RES, BSP_LCD_V_RES))
#endif
    {
        memcpy(mirror->capture, mirror->shadow, SCREEN_FRAME_BYTES);
    }
    mirror->capture_ready = true;
    xSemaphoreGive(mirror->lock);
    return ESP_OK;
}

static esp_err_t screen_begin(const esp_iris_media_desc_t *requested,
                              esp_iris_media_desc_t *actual,
                              uint32_t *total_size, void *user_ctx)
{
    (void)requested;
    screen_mirror_t *mirror = user_ctx;
    if (mirror == NULL || actual == NULL || total_size == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t *capture = heap_caps_malloc(SCREEN_FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (capture == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(mirror->lock, portMAX_DELAY) != pdTRUE) {
        heap_caps_free(capture);
        return ESP_ERR_TIMEOUT;
    }
    if (mirror->shadow == NULL || mirror->capture != NULL) {
        xSemaphoreGive(mirror->lock);
        heap_caps_free(capture);
        return ESP_ERR_INVALID_STATE;
    }
    mirror->capture = capture;
    mirror->capture_ready = false;
    const bool warming = mirror->warming;
    xSemaphoreGive(mirror->lock);
    /* Never expose pixels that have not been presented yet. */
    if (warming && xSemaphoreTake(mirror->frame_ready, pdMS_TO_TICKS(FULL_FRAME_TIMEOUT_MS)) != pdTRUE) {
        release_capture(mirror);
        return ESP_ERR_TIMEOUT;
    }
    const esp_err_t err = snapshot_frame(mirror);
    if (err != ESP_OK) {
        release_capture(mirror);
        return err;
    }
    *actual = (esp_iris_media_desc_t){
        .x = 0,
        .y = 0,
        .width = BSP_LCD_H_RES,
        .height = BSP_LCD_V_RES,
        .stride = SCREEN_STRIDE,
        .format = ESP_IRIS_PIXEL_FORMAT_RGB565,
        .quality = 0,
    };
    *total_size = SCREEN_FRAME_BYTES;
    return ESP_OK;
}

static esp_err_t screen_read(uint32_t offset, uint8_t *out, size_t capacity,
                             size_t *out_size, void *user_ctx)
{
    screen_mirror_t *mirror = user_ctx;
    if (mirror == NULL || mirror->capture == NULL || out == NULL || out_size == NULL ||
        capacity == 0 || offset >= SCREEN_FRAME_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    if (offset == 0 && !mirror->capture_ready) {
        const esp_err_t err = snapshot_frame(mirror);
        if (err != ESP_OK) {
            return err;
        }
    } else if (!mirror->capture_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t size = SCREEN_FRAME_BYTES - offset;
    if (size > capacity) {
        size = capacity;
    }
    memcpy(out, mirror->capture + offset, size);
    *out_size = size;
    if (offset + size == SCREEN_FRAME_BYTES) {
        mirror->capture_ready = false;
    }
    return ESP_OK;
}

static void screen_end(void *user_ctx)
{
    screen_mirror_t *mirror = user_ctx;
    if (mirror != NULL) {
        release_capture(mirror);
    }
}

esp_err_t mosaico_iris_prepare_screen(void)
{
    if (s_mirror.lock != NULL) {
        return ESP_OK;
    }
    SemaphoreHandle_t lock = xSemaphoreCreateMutexStatic(&s_mirror.lock_storage);
    SemaphoreHandle_t frame_ready = xSemaphoreCreateBinaryStatic(&s_mirror.frame_ready_storage);
    uint8_t *shadow = heap_caps_calloc(1, SCREEN_FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint32_t *coverage = heap_caps_calloc(1, COVERAGE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (lock == NULL || frame_ready == NULL || shadow == NULL || coverage == NULL) {
        heap_caps_free(coverage);
        heap_caps_free(shadow);
        return ESP_ERR_NO_MEM;
    }
    s_mirror.shadow = shadow;
    s_mirror.coverage = coverage;
    s_mirror.frame_ready = frame_ready;
    s_mirror.warming = true;
    /* Publishing the lock last arms the presenter wrapper. */
    s_mirror.lock = lock;
    return ESP_OK;
}

esp_err_t mosaico_iris_screen_register(void)
{
    if (s_mirror.registered) {
        return ESP_OK;
    }
    const esp_err_t prepared = mosaico_iris_prepare_screen();
    if (prepared != ESP_OK) {
        return prepared;
    }
    const esp_iris_screen_backend_t backend = {
        .begin = screen_begin,
        .read = screen_read,
        .end = screen_end,
        .user_ctx = &s_mirror,
    };
    const esp_err_t err = esp_iris_screen_register(&backend);
    if (err == ESP_OK) {
        s_mirror.registered = true;
        ESP_LOGI(TAG, "registered %dx%d RGB565 screen backend (GSP presenter mirror)",
                 BSP_LCD_H_RES, BSP_LCD_V_RES);
    }
    return err;
}

esp_err_t mosaico_iris_screen_unregister(void)
{
    if (!s_mirror.registered) {
        return ESP_OK;
    }
    const esp_err_t err = esp_iris_screen_unregister(&s_mirror);
    if (err == ESP_OK || err == ESP_ERR_NOT_FOUND) {
        s_mirror.registered = false;
        release_capture(&s_mirror);
        return ESP_OK;
    }
    return err;
}

/* esp_display_present swaps the RGB565 bytes in place for this panel; the
 * wrapper sees each partition before that, in the documented byte order. */
esp_err_t __real_esp_display_presenter_submit_buffer(esp_display_presenter_t *presenter,
                                                     const esp_display_presenter_buffer_t *buffer,
                                                     const esp_display_present_area_t *area,
                                                     size_t stride_bytes);

esp_err_t __wrap_esp_display_presenter_submit_buffer(esp_display_presenter_t *presenter,
                                                     const esp_display_presenter_buffer_t *buffer,
                                                     const esp_display_present_area_t *area,
                                                     size_t stride_bytes)
{
#if !CONFIG_MOSAICO_IRIS_DEV_PUSH_VERIFY
    if (!s_mirror.warming && mosaico_te_snap_ready()) {
        return __real_esp_display_presenter_submit_buffer(presenter, buffer, area, stride_bytes);
    }
#endif
    if (s_mirror.lock != NULL && buffer != NULL && buffer->surface.pixels != NULL && area != NULL &&
        area->x1 >= 0 && area->y1 >= 0 && area->x2 >= area->x1 && area->y2 >= area->y1 &&
        area->x2 < BSP_LCD_H_RES && area->y2 < BSP_LCD_V_RES) {
        const size_t width = (size_t)(area->x2 - area->x1 + 1);
        const size_t height = (size_t)(area->y2 - area->y1 + 1);
        const size_t row_bytes = width * SCREEN_BYTES_PER_PIXEL;
        if (buffer->surface.pixel_format == ESP_DISPLAY_PRESENT_PIXEL_FORMAT_RGB565 &&
            stride_bytes >= row_bytes && height <= buffer->capacity_bytes / stride_bytes &&
            xSemaphoreTake(s_mirror.lock, portMAX_DELAY) == pdTRUE) {
            bool frame_ready = false;
            const uint8_t *source = buffer->surface.pixels;
            uint8_t *destination = s_mirror.shadow + (size_t)area->y1 * SCREEN_STRIDE +
                                   (size_t)area->x1 * SCREEN_BYTES_PER_PIXEL;
            for (size_t row = 0; row < height; ++row) {
                memcpy(destination + row * SCREEN_STRIDE, source + row * stride_bytes, row_bytes);
            }
            if (s_mirror.warming) {
                frame_ready = mark_coverage(&s_mirror, area);
            }
            xSemaphoreGive(s_mirror.lock);
            if (frame_ready) {
                xSemaphoreGive(s_mirror.frame_ready);
            }
        }
    }
    return __real_esp_display_presenter_submit_buffer(presenter, buffer, area, stride_bytes);
}

#if CONFIG_MOSAICO_IRIS_DEV_PUSH_VERIFY
/* Development verify build: every panel push against the mirror. The mirror
 * holds every partition GSP submitted in one persistent frame - the
 * single-buffer composition - so a push must carry exactly those pixels, in
 * the panel's byte order, whatever the presenter composed them in. The first
 * checked push also runs the comparison against a mirror pixel inverted on
 * purpose (control=1 proves the comparator can see a difference). */
#include "esp_lcd_panel_ops.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#define VERIFY_LOG_PERIOD_US 5000000
#define VERIFY_CONTROL_PIXEL 12345U

esp_err_t __real_esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel, int x_start,
                                           int y_start, int x_end, int y_end,
                                           const void *color_data);

static struct {
    uint32_t pushes, checked, partial, bad_frames, first_bad_index;
    uint64_t bad_pixels;
    int control;   /* -1 not run yet, else the mismatches the poisoned compare found */
    int64_t next_log_us;
} s_verify = {.control = -1};

static uint32_t verify_compare(const uint16_t *pushed, const uint16_t *mirror,
                               size_t poisoned, uint32_t *first_bad)
{
    uint32_t bad = 0;
    for (size_t i = 0; i < SCREEN_PIXELS; ++i) {
        const uint16_t expected = i == poisoned ? (uint16_t)~mirror[i] : mirror[i];
        if ((uint16_t)__builtin_bswap16(pushed[i]) != expected) {
            if (bad == 0 && first_bad != NULL) {
                *first_bad = (uint32_t)i;
            }
            bad++;
        }
    }
    return bad;
}

esp_err_t __wrap_esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel, int x_start,
                                           int y_start, int x_end, int y_end,
                                           const void *color_data)
{
    const bool full = x_start == 0 && y_start == 0 && x_end == BSP_LCD_H_RES &&
                      y_end == BSP_LCD_V_RES;
    s_verify.pushes++;
    if (!full) {
        s_verify.partial++;
    } else if (color_data != NULL && s_mirror.lock != NULL && !s_mirror.warming &&
               xSemaphoreTake(s_mirror.lock, portMAX_DELAY) == pdTRUE) {
        const uint16_t *mirror = (const uint16_t *)s_mirror.shadow;
        if (s_verify.control < 0) {
            s_verify.control = (int)verify_compare(color_data, mirror, VERIFY_CONTROL_PIXEL, NULL);
        }
        uint32_t first = 0;
        const uint32_t bad = verify_compare(color_data, mirror, SIZE_MAX, &first);
        xSemaphoreGive(s_mirror.lock);
        s_verify.checked++;
        if (bad != 0) {
            if (s_verify.bad_frames == 0) {
                s_verify.first_bad_index = first;
            }
            s_verify.bad_frames++;
            s_verify.bad_pixels += bad;
        }
    }
    const int64_t now = esp_timer_get_time();
    if (now >= s_verify.next_log_us) {
        s_verify.next_log_us = now + VERIFY_LOG_PERIOD_US;
        ESP_LOGI(TAG, "PUSH_VERIFY pushes=%lu checked=%lu partial=%lu bad_frames=%lu "
                 "bad_px=%llu first_bad=%lu control=%d",
                 (unsigned long)s_verify.pushes, (unsigned long)s_verify.checked,
                 (unsigned long)s_verify.partial, (unsigned long)s_verify.bad_frames,
                 (unsigned long long)s_verify.bad_pixels,
                 (unsigned long)s_verify.first_bad_index, s_verify.control);
    }
    return __real_esp_lcd_panel_draw_bitmap(panel, x_start, y_start, x_end, y_end, color_data);
}
#endif
