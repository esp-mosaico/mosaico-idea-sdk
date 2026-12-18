#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build-private ESP32-S31 CO5300 QSPI display throughput patches.

1. esp-mosaico-bsp/onboard/display.c:
   Raise CO5300 QSPI trans_queue_depth from 10 to 16 (non-blocking 15-chunk
   full-frame enqueue), set dma_burst_size = 64 (matches 64B cache line), and
   keep pclk_hz = 48 MHz (exact BBPLL 480/10, within CO5300 50 MHz write spec).
2. esp_lcd/spi/esp_lcd_panel_io_spi.c:
   Align spi_trans_max_bytes down from ESP32-S31's odd 32,767 B hardware limit
   to 30,720 B (32 lines x 960 B, 64-byte aligned, 15 equal bursts).
3. espressif__esp_display_present/src/producer/present_te_render.c:
   For rotation-0 RGB565 byte-swapped tiles, fuse swap + copy directly from
   SRAM drawbuf into PSRAM compose buffer (present_rgb565_swap_copy), skipping
   in-place SRAM swap, 30x DMA2D mutex/ISR/sem roundtrips, 30x C2M + 30x M2C
   cache flushes, and async-copy worker overhead; rely on the single commit
   writeback instead.
4. espressif__esp_display_present/src/producer/stage/present_te_transport.c:
   Write back the compose framebuffer before waiting for prior DMA / TE edge
   (overlapping cache flush with previous DMA and removing it from post-TE
   latency), mark the synced range so SPI2 TX skips 15 redundant chunk msyncs,
   and publish the active display buffer for on-demand Iris screenshots.
5. mosaico_iris/src/mosaico_iris_screen_gsp.c:
   After first-frame warmup, bypass the unconditional per-tile mutex and
   480-row memcpy into the PSRAM shadow mirror (460.8 KiB/frame), reading a
   byte-swapped tear-free snapshot directly from the active TE compose display
   buffer only on demand (disabled when CONFIG_MOSAICO_IRIS_DEV_PUSH_VERIFY).
"""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path

BSP_DISPLAY_SHA256 = "85fed07fb47c8ae38f1f457e448097fefd756b6abddff309ceadcdfef126af94"
LCD_IO_SPI_SHA256 = "230e05edb44c095fa1a10dbf8fc67444ac390a48ae3c1950efcb40a8438606db"
PRESENT_TE_RENDER_SHA256 = "6117552afcd2a82ca3b09374a8683e0331295d1232cc0831e36d091f7104ee37"
PRESENT_TE_TRANSPORT_SHA256 = "a2e25209e1127441b5b995706eeb8617264693c9ddc0626c67794dc752d240ae"
MOSAICO_IRIS_SCREEN_SHA256 = "92e63170a21469c6190633053be2d2d60e3fb076c774324157cd6b41c1bb5cb9"


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _replace_once(text: str, old: str, new: str, label: str) -> str:
    count = text.count(old)
    if count != 1:
        raise SystemExit(
            f"patch_display_perf.py: expected exactly 1 match for {label}, found {count}"
        )
    return text.replace(old, new, 1)


def _patch_bsp_display(text: str) -> str:
    old_bus = (
        "    const spi_bus_config_t bus_config = CO5300_PANEL_BUS_QSPI_CONFIG(\n"
        "        lcd_scl, BSP_LCD_DATA0, BSP_LCD_DATA1, BSP_LCD_DATA2, BSP_LCD_DATA3,\n"
        "        BSP_LCD_H_RES * BSP_LCD_DMA_CHUNK_LINES * BSP_LCD_BITS_PER_PIXEL / 8);"
    )
    new_bus = (
        "    spi_bus_config_t bus_config = CO5300_PANEL_BUS_QSPI_CONFIG(\n"
        "        lcd_scl, BSP_LCD_DATA0, BSP_LCD_DATA1, BSP_LCD_DATA2, BSP_LCD_DATA3,\n"
        "        BSP_LCD_H_RES * BSP_LCD_V_RES * BSP_LCD_BITS_PER_PIXEL / 8);\n"
        "    bus_config.dma_burst_size = 64;"
    )
    text = _replace_once(text, old_bus, new_bus, "bsp_display dma_burst_size")
    old = (
        "    esp_lcd_panel_io_spi_config_t io_config = CO5300_PANEL_IO_QSPI_CONFIG(BSP_LCD_CS, NULL, NULL);\n"
        "    io_config.flags.psram_dma_direct = true;"
    )
    new = (
        "    esp_lcd_panel_io_spi_config_t io_config = CO5300_PANEL_IO_QSPI_CONFIG(BSP_LCD_CS, NULL, NULL);\n"
        "    /* 48 MHz = exact BBPLL 480 MHz / 10 (within CO5300 50 MHz write spec), cuts Ttx below TE cliff.\n"
        "     * 480x480 RGB565 = 460,800 B = 15 x 30,720 B chunks; depth 16 queues a full frame non-blocking. */\n"
        "    io_config.pclk_hz = 48 * 1000 * 1000;\n"
        "    io_config.trans_queue_depth = 16;\n"
        "    io_config.flags.psram_dma_direct = true;"
    )
    return _replace_once(text, old, new, "bsp_display trans_queue_depth")


def _patch_lcd_io_spi(text: str) -> str:
    old = "    spi_panel_io->spi_trans_max_bytes = max_trans_bytes;"
    new = (
        "    /* Align odd ESP32-S31 32,767 B max chunk down to 30,720 B (32 lines, 64B aligned) */\n"
        "    spi_panel_io->spi_trans_max_bytes = (max_trans_bytes >= 30720u) ? 30720u : (max_trans_bytes & ~(size_t)63u);"
    )
    return _replace_once(text, old, new, "lcd_io_spi 30720B alignment")


def _patch_present_te_render(text: str) -> str:
    text = _replace_once(
        text,
        'static const char *TAG = "present_te";',
        'static const char *TAG = "present_te";\n\n'
        "extern void mosaico_te_snap_init(void);\n"
        "extern void mosaico_te_snap_clear(const void *owner);",
        "present_te_render snap decls",
    )
    text = _replace_once(
        text,
        "    *out_endpoint = te_compose;\n    return ESP_OK;",
        "    mosaico_te_snap_init();\n    *out_endpoint = te_compose;\n    return ESP_OK;",
        "present_te_render snap init",
    )
    text = _replace_once(
        text,
        "    release_buffers(te_compose);\n    free(te_compose);\n    return ESP_OK;",
        "    mosaico_te_snap_clear(te_compose);\n    release_buffers(te_compose);\n    free(te_compose);\n    return ESP_OK;",
        "present_te_render snap clear",
    )
    old_submit = (
        "    if (present_async_copy_submit(&te_compose->async_copy, ctx->target, &dst,\n"
        "                                  region, te_compose->draw.panel_byte_order) ==\n"
        "            ESP_OK) {\n"
        "        return ESP_OK;\n"
        "    }\n"
        "    /* A queued blit invalidates its row span afterwards, which would drop\n"
        "     * an inline CPU copy into the same rows, so never run both at once. */\n"
        "    ret = present_async_copy_drain(&te_compose->async_copy);\n"
        "    if (ret == ESP_OK) {\n"
        "        if (te_compose->draw.panel_byte_order) {\n"
        "            present_rgb565_swap_in_place(\n"
        "                region->surface.pixels,\n"
        "                (size_t)region->surface.width * region->surface.height);\n"
        "        }\n"
        "        ret = present_target_blit_region(ctx->target, &dst, region);\n"
        "    }"
    )
    new_submit = (
        "    if (dst.rotation == ESP_DISPLAY_PRESENT_ROTATE_0 &&\n"
        "            dst.color_bytes == 2 && te_compose->draw.panel_byte_order) {\n"
        "        /* Fused inline swap+copy directly into PSRAM compose buffer; avoids\n"
        "         * in-place SRAM pass, 30x DMA2D roundtrips, and 30x C2M+M2C syncs.\n"
        "         * Single whole-frame cache writeback runs at commit before TE wait. */\n"
        "        ret = present_async_copy_drain(&te_compose->async_copy);\n"
        "        if (ret == ESP_OK) {\n"
        "            const uint8_t *src_row = (const uint8_t *)region->surface.pixels;\n"
        "            uint8_t *dst_base = (uint8_t *)dst.pixels +\n"
        "                                (size_t)region->origin_y * dst.stride_bytes +\n"
        "                                (size_t)region->origin_x * 2U;\n"
        "            const size_t w = (size_t)region->surface.width;\n"
        "            const size_t h = (size_t)region->surface.height;\n"
        "            if (region->origin_x == 0 && w * 2U == dst.stride_bytes &&\n"
        "                    region->surface.stride_bytes == dst.stride_bytes) {\n"
        "                present_rgb565_swap_copy((uint16_t *)dst_base, (const uint16_t *)src_row, w * h);\n"
        "            } else {\n"
        "                for (size_t r = 0; r < h; ++r) {\n"
        "                    present_rgb565_swap_copy(\n"
        "                        (uint16_t *)(dst_base + r * dst.stride_bytes),\n"
        "                        (const uint16_t *)(src_row + r * region->surface.stride_bytes),\n"
        "                        w);\n"
        "                }\n"
        "            }\n"
        "        }\n"
        "    } else {\n"
        "        if (present_async_copy_submit(&te_compose->async_copy, ctx->target, &dst,\n"
        "                                      region, te_compose->draw.panel_byte_order) ==\n"
        "                ESP_OK) {\n"
        "            return ESP_OK;\n"
        "        }\n"
        "        /* A queued blit invalidates its row span afterwards, which would drop\n"
        "         * an inline CPU copy into the same rows, so never run both at once. */\n"
        "        ret = present_async_copy_drain(&te_compose->async_copy);\n"
        "        if (ret == ESP_OK) {\n"
        "            if (te_compose->draw.panel_byte_order) {\n"
        "                present_rgb565_swap_in_place(\n"
        "                    region->surface.pixels,\n"
        "                    (size_t)region->surface.width * region->surface.height);\n"
        "            }\n"
        "            ret = present_target_blit_region(ctx->target, &dst, region);\n"
        "        }\n"
        "    }"
    )
    return _replace_once(text, old_submit, new_submit, "present_te_render fused swap copy")


def _patch_present_te_transport(text: str) -> str:
    text = _replace_once(
        text,
        '#include "freertos/task.h"\n\nstatic const char *TAG = "present_te_compose";',
        '#include <stdatomic.h>\n'
        '#include <string.h>\n'
        '#include "esp_cache.h"\n'
        '#include "freertos/semphr.h"\n'
        '#include "freertos/task.h"\n'
        '#include "present_rgb565_swap.h"\n\n'
        'static const char *TAG = "present_te_compose";\n\n'
        "extern void mosaico_spi2_set_tx_presynced_range(const void *buf, size_t len);\n\n"
        "static _Atomic int s_mosaico_snap_init;\n"
        "static StaticSemaphore_t s_mosaico_snap_lock_buf;\n"
        "static SemaphoreHandle_t s_mosaico_snap_lock;\n"
        "static const void *s_mosaico_snap_owner;\n"
        "static const uint8_t *s_mosaico_snap_buf;\n"
        "static uint16_t s_mosaico_snap_w;\n"
        "static uint16_t s_mosaico_snap_h;\n"
        "static bool s_mosaico_snap_swap;\n"
        "static _Atomic bool s_mosaico_snap_ready;\n\n"
        "void mosaico_te_snap_init(void)\n"
        "{\n"
        "    int expected = 0;\n"
        "    if (atomic_compare_exchange_strong(&s_mosaico_snap_init, &expected, 1)) {\n"
        "        s_mosaico_snap_lock = xSemaphoreCreateMutexStatic(&s_mosaico_snap_lock_buf);\n"
        "        atomic_store_explicit(&s_mosaico_snap_init, 2, memory_order_release);\n"
        "    } else {\n"
        "        while (atomic_load_explicit(&s_mosaico_snap_init, memory_order_acquire) != 2) {\n"
        "            taskYIELD();\n"
        "        }\n"
        "    }\n"
        "}\n\n"
        "void mosaico_te_snap_clear(const void *owner)\n"
        "{\n"
        "    if (atomic_load_explicit(&s_mosaico_snap_init, memory_order_acquire) != 2 ||\n"
        "            s_mosaico_snap_lock == NULL) {\n"
        "        return;\n"
        "    }\n"
        "    if (xSemaphoreTake(s_mosaico_snap_lock, portMAX_DELAY) == pdTRUE) {\n"
        "        if (s_mosaico_snap_owner == owner) {\n"
        "            atomic_store_explicit(&s_mosaico_snap_ready, false, memory_order_release);\n"
        "            s_mosaico_snap_owner = NULL;\n"
        "            s_mosaico_snap_buf = NULL;\n"
        "        }\n"
        "        xSemaphoreGive(s_mosaico_snap_lock);\n"
        "    }\n"
        "}\n\n"
        "static void mosaico_te_snap_publish(const void *owner, const uint8_t *buf,\n"
        "                                   uint16_t w, uint16_t h, bool swap)\n"
        "{\n"
        "    if (atomic_load_explicit(&s_mosaico_snap_init, memory_order_acquire) != 2 ||\n"
        "            s_mosaico_snap_lock == NULL) {\n"
        "        return;\n"
        "    }\n"
        "    if (xSemaphoreTake(s_mosaico_snap_lock, portMAX_DELAY) == pdTRUE) {\n"
        "        s_mosaico_snap_owner = owner;\n"
        "        s_mosaico_snap_buf = buf;\n"
        "        s_mosaico_snap_w = w;\n"
        "        s_mosaico_snap_h = h;\n"
        "        s_mosaico_snap_swap = swap;\n"
        "        atomic_store_explicit(&s_mosaico_snap_ready, buf != NULL, memory_order_release);\n"
        "        xSemaphoreGive(s_mosaico_snap_lock);\n"
        "    }\n"
        "}\n\n"
        "bool mosaico_te_snap_ready(void)\n"
        "{\n"
        "    return atomic_load_explicit(&s_mosaico_snap_ready, memory_order_acquire);\n"
        "}\n\n"
        "bool mosaico_te_snap_copy_rgb565_le(uint8_t *dst_le, size_t pixel_count,\n"
        "                                   uint16_t width, uint16_t height)\n"
        "{\n"
        "    if (dst_le == NULL || !mosaico_te_snap_ready() || s_mosaico_snap_lock == NULL) {\n"
        "        return false;\n"
        "    }\n"
        "    bool ok = false;\n"
        "    if (xSemaphoreTake(s_mosaico_snap_lock, portMAX_DELAY) == pdTRUE) {\n"
        "        if (s_mosaico_snap_buf != NULL && s_mosaico_snap_w == width &&\n"
        "                s_mosaico_snap_h == height && pixel_count == (size_t)width * height) {\n"
        "            const size_t bytes = pixel_count * 2U;\n"
        "            if (esp_display_present_get_cache_line_size_by_addr(s_mosaico_snap_buf) > 0) {\n"
        "                (void)esp_cache_msync((void *)s_mosaico_snap_buf, bytes,\n"
        "                                      ESP_CACHE_MSYNC_FLAG_DIR_M2C);\n"
        "            }\n"
        "            if (s_mosaico_snap_swap) {\n"
        "                present_rgb565_swap_copy((uint16_t *)dst_le,\n"
        "                                         (const uint16_t *)s_mosaico_snap_buf, pixel_count);\n"
        "            } else {\n"
        "                memcpy(dst_le, s_mosaico_snap_buf, bytes);\n"
        "            }\n"
        "            ok = true;\n"
        "        }\n"
        "        xSemaphoreGive(s_mosaico_snap_lock);\n"
        "    }\n"
        "    return ok;\n"
        "}",
        "present_te_transport snap helpers",
    )
    text = _replace_once(
        text,
        "    te_wait_submit_window(te_compose, frame_bytes);\n"
        "    esp_display_present_cache_msync_framebuffer(pixels, frame_bytes);\n"
        "    esp_err_t ret = esp_display_present_tracker_submit_transfer_ticket(\n"
        "                        &te_compose->tracker);\n"
        "    if (ret == ESP_OK) {\n"
        "        if (!te_compose->te_degraded) {\n"
        "            esp_display_present_te_sync_record_tx_start(te_compose->te_ctx);\n"
        "        }\n"
        "        ret = esp_display_present_blit_area(\n"
        "                  te_compose->panel, 0, 0, te_compose->draw.width,\n"
        "                  te_compose->draw.height, pixels);",
        "    esp_display_present_cache_msync_framebuffer(pixels, frame_bytes);\n"
        "    te_wait_submit_window(te_compose, frame_bytes);\n"
        "    esp_err_t ret = esp_display_present_tracker_submit_transfer_ticket(\n"
        "                        &te_compose->tracker);\n"
        "    if (ret == ESP_OK) {\n"
        "        if (!te_compose->te_degraded) {\n"
        "            esp_display_present_te_sync_record_tx_start(te_compose->te_ctx);\n"
        "        }\n"
        "        mosaico_spi2_set_tx_presynced_range(pixels, frame_bytes);\n"
        "        ret = esp_display_present_blit_area(\n"
        "                  te_compose->panel, 0, 0, te_compose->draw.width,\n"
        "                  te_compose->draw.height, pixels);\n"
        "        mosaico_spi2_set_tx_presynced_range(NULL, 0);",
        "present_te_transport push_frame msync order",
    )
    text = _replace_once(
        text,
        "    *out_submitted_any = false;\n"
        "    if (present_transfer_wait_idle(\n"
        "                &te_compose->tracker,\n"
        "                te_compose->transfer_timeout_ms) != ESP_OK) {\n"
        "        ESP_LOGE(TAG,\n"
        "                 \"TE transfer timed out; retaining in-flight buffer\");\n"
        "        return ESP_ERR_TIMEOUT;\n"
        "    }\n"
        "    te_wait_submit_window(te_compose, frame_bytes);\n"
        "    esp_display_present_cache_msync_framebuffer(pixels, frame_bytes);",
        "    *out_submitted_any = false;\n"
        "    /* Overlap cache writeback of the newly composed buffer with the prior\n"
        "     * frame's remaining QSPI DMA and keep it out of the post-TE window. */\n"
        "    esp_display_present_cache_msync_framebuffer(pixels, frame_bytes);\n"
        "    if (present_transfer_wait_idle(\n"
        "                &te_compose->tracker,\n"
        "                te_compose->transfer_timeout_ms) != ESP_OK) {\n"
        "        ESP_LOGE(TAG,\n"
        "                 \"TE transfer timed out; retaining in-flight buffer\");\n"
        "        return ESP_ERR_TIMEOUT;\n"
        "    }\n"
        "    te_wait_submit_window(te_compose, frame_bytes);",
        "present_te_transport pipeline msync order",
    )
    text = _replace_once(
        text,
        "    ret = esp_display_present_blit_area(\n"
        "              te_compose->panel, 0, 0, te_compose->draw.width,\n"
        "              te_compose->draw.height, pixels);",
        "    mosaico_spi2_set_tx_presynced_range(pixels, frame_bytes);\n"
        "    ret = esp_display_present_blit_area(\n"
        "              te_compose->panel, 0, 0, te_compose->draw.width,\n"
        "              te_compose->draw.height, pixels);\n"
        "    mosaico_spi2_set_tx_presynced_range(NULL, 0);",
        "present_te_transport pipeline presynced range",
    )
    text = _replace_once(
        text,
        "    if (ret != ESP_OK) {\n"
        "        te_compose->draw.pixels = NULL;",
        "    if (te_compose->rotation == ESP_DISPLAY_PRESENT_ROTATE_0 &&\n"
        "            te_compose->draw.color_bytes == 2 &&\n"
        "            te_compose->draw.stride_bytes == (size_t)te_compose->draw.width * 2U) {\n"
        "        mosaico_te_snap_publish(te_compose, pixels, te_compose->draw.width,\n"
        "                               te_compose->draw.height, te_compose->draw.panel_byte_order);\n"
        "    }\n"
        "    if (ret != ESP_OK) {\n"
        "        te_compose->draw.pixels = NULL;",
        "present_te_transport publish snap",
    )
    return text


def _patch_mosaico_iris_screen(text: str) -> str:
    text = _replace_once(
        text,
        '#include "mosaico_iris_screen.h"',
        '#include "mosaico_iris_screen.h"\n#include "sdkconfig.h"\n\n'
        "#if !CONFIG_MOSAICO_IRIS_DEV_PUSH_VERIFY\n"
        "extern bool mosaico_te_snap_ready(void);\n"
        "extern bool mosaico_te_snap_copy_rgb565_le(uint8_t *dst_le, size_t pixel_count,\n"
        "                                          uint16_t width, uint16_t height);\n"
        "#endif",
        "mosaico_iris_screen snap decls",
    )
    text = _replace_once(
        text,
        "    memcpy(mirror->capture, mirror->shadow, SCREEN_FRAME_BYTES);",
        "#if !CONFIG_MOSAICO_IRIS_DEV_PUSH_VERIFY\n"
        "    if (!mosaico_te_snap_copy_rgb565_le(mirror->capture, SCREEN_PIXELS,\n"
        "                                       BSP_LCD_H_RES, BSP_LCD_V_RES))\n"
        "#endif\n"
        "    {\n"
        "        memcpy(mirror->capture, mirror->shadow, SCREEN_FRAME_BYTES);\n"
        "    }",
        "mosaico_iris_screen on-demand snapshot",
    )
    text = _replace_once(
        text,
        "    if (s_mirror.lock != NULL && buffer != NULL && buffer->surface.pixels != NULL && area != NULL &&",
        "#if !CONFIG_MOSAICO_IRIS_DEV_PUSH_VERIFY\n"
        "    if (!s_mirror.warming && mosaico_te_snap_ready()) {\n"
        "        return __real_esp_display_presenter_submit_buffer(presenter, buffer, area, stride_bytes);\n"
        "    }\n"
        "#endif\n"
        "    if (s_mirror.lock != NULL && buffer != NULL && buffer->surface.pixels != NULL && area != NULL &&",
        "mosaico_iris_screen bypass shadow mirror",
    )
    return text


_PATCHERS = {
    "bsp_display": (BSP_DISPLAY_SHA256, _patch_bsp_display),
    "lcd_io_spi": (LCD_IO_SPI_SHA256, _patch_lcd_io_spi),
    "present_te_render": (PRESENT_TE_RENDER_SHA256, _patch_present_te_render),
    "present_te_transport": (PRESENT_TE_TRANSPORT_SHA256, _patch_present_te_transport),
    "mosaico_iris_screen": (MOSAICO_IRIS_SCREEN_SHA256, _patch_mosaico_iris_screen),
}


def main() -> None:
    parser = argparse.ArgumentParser(description="Apply build-private CO5300 QSPI throughput patches.")
    parser.add_argument("--kind", required=True, choices=tuple(_PATCHERS))
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()

    raw = args.source.read_bytes()
    actual_sha = _sha256_bytes(raw)
    expected_sha, patch_fn = _PATCHERS[args.kind]
    if actual_sha != expected_sha:
        raise SystemExit(
            f"patch_display_perf.py: SHA-256 mismatch for {args.source}: "
            f"expected {expected_sha}, got {actual_sha}"
        )

    text = raw.decode("utf-8")
    patched = patch_fn(text)

    args.output.parent.mkdir(parents=True, exist_ok=True)
    out_bytes = patched.encode("utf-8")
    if not args.output.exists() or args.output.read_bytes() != out_bytes:
        args.output.write_bytes(out_bytes)


if __name__ == "__main__":
    main()
