#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build-private patch for esp_driver_spi/src/gpspi/spi_common.c on ESP32-S31.

ESP32-S31 has 3 AXI-GDMA RX channels shared across SPI2, SPI3, CAM0 (DVP),
and async memcpy. On ESP-Mosaico (BSP >=9221601), SPI3_HOST drives the
write-only CO5300 QSPI AMOLED display (never reads over SPI RX), while
SPI2_HOST drives onboard 80 MHz SPI NAND Flash (needs TX+RX DMA) and CAM0
drives the plug-in DVP camera (needs RX DMA). Skipping the unused RX GDMA
channel + RX descriptor ring on SPI3_HOST frees one full AXI-GDMA RX channel
for CAM0 and saves ~1.4 KiB internal SRAM.
"""
from __future__ import annotations

import argparse
from pathlib import Path

OLD_ALLOC = """\
        // Allocate TX and RX channels separately (they don't need to be in the same pair)
        ESP_RETURN_ON_ERROR(SPI_GDMA_NEW_CHANNEL(&alloc_config, &dma_ctx->tx_dma_chan, NULL), SPI_TAG, "alloc gdma tx channel failed");
        ESP_RETURN_ON_ERROR(SPI_GDMA_NEW_CHANNEL(&alloc_config, NULL, &dma_ctx->rx_dma_chan), SPI_TAG, "alloc gdma rx channel failed");

        if (host_id == SPI2_HOST) {
            gdma_connect(dma_ctx->tx_dma_chan, GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_SPI, 2));
            gdma_connect(dma_ctx->rx_dma_chan, GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_SPI, 2));
        }
#if (SOC_SPI_PERIPH_NUM >= 3)
        else if (host_id == SPI3_HOST) {
            gdma_connect(dma_ctx->tx_dma_chan, GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_SPI, 3));
            gdma_connect(dma_ctx->rx_dma_chan, GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_SPI, 3));
        }
#endif
        gdma_transfer_config_t trans_cfg = {
            .max_data_burst_size = burst_size,
#if SOC_PSRAM_DMA_CAPABLE || SOC_DMA_CAN_ACCESS_FLASH
            .access_ext_mem = true, // allow to transfer data from/to external memory directly by DMA
#endif
        };
        ESP_RETURN_ON_ERROR(gdma_config_transfer(dma_ctx->tx_dma_chan, &trans_cfg), SPI_TAG, "config gdma tx transfer failed");
        ESP_RETURN_ON_ERROR(gdma_config_transfer(dma_ctx->rx_dma_chan, &trans_cfg), SPI_TAG, "config gdma rx transfer failed");

        // Get DMA alignment constraints
        gdma_channel_alignment_info_t tx_align_info;
        gdma_get_channel_alignment_constraints(dma_ctx->tx_dma_chan, &tx_align_info);
        dma_ctx->dma_align_tx_int = tx_align_info.int_mem_alignment;
        dma_ctx->dma_align_tx_ext = tx_align_info.ext_enc_mem_alignment;
        gdma_channel_alignment_info_t rx_align_info;
        gdma_get_channel_alignment_constraints(dma_ctx->rx_dma_chan, &rx_align_info);
        dma_ctx->dma_align_rx_int = rx_align_info.int_mem_alignment;
        dma_ctx->dma_align_rx_ext = rx_align_info.ext_enc_mem_alignment;"""

NEW_ALLOC = """\
        // Allocate TX channel; on ESP32-S31 ESP-Mosaico (BSP >=9221601), SPI3_HOST
        // is the write-only CO5300 QSPI LCD, so skip its unused RX AXI-GDMA channel
        // to leave an RX channel free for DVP Camera (CAM0) while SPI2_HOST (native
        // 80 MHz SPI NAND) uses full TX+RX DMA.
        ESP_RETURN_ON_ERROR(SPI_GDMA_NEW_CHANNEL(&alloc_config, &dma_ctx->tx_dma_chan, NULL), SPI_TAG, "alloc gdma tx channel failed");
#if CONFIG_IDF_TARGET_ESP32S31
        bool alloc_rx = (host_id != SPI3_HOST);
#else
        bool alloc_rx = true;
#endif
        if (alloc_rx) {
            ESP_RETURN_ON_ERROR(SPI_GDMA_NEW_CHANNEL(&alloc_config, NULL, &dma_ctx->rx_dma_chan), SPI_TAG, "alloc gdma rx channel failed");
        } else {
            dma_ctx->rx_dma_chan = NULL;
        }

        if (host_id == SPI2_HOST) {
            gdma_connect(dma_ctx->tx_dma_chan, GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_SPI, 2));
            if (dma_ctx->rx_dma_chan) {
                gdma_connect(dma_ctx->rx_dma_chan, GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_SPI, 2));
            }
        }
#if (SOC_SPI_PERIPH_NUM >= 3)
        else if (host_id == SPI3_HOST) {
            gdma_connect(dma_ctx->tx_dma_chan, GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_SPI, 3));
            if (dma_ctx->rx_dma_chan) {
                gdma_connect(dma_ctx->rx_dma_chan, GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_SPI, 3));
            }
        }
#endif
        gdma_transfer_config_t trans_cfg = {
            .max_data_burst_size = burst_size,
#if SOC_PSRAM_DMA_CAPABLE || SOC_DMA_CAN_ACCESS_FLASH
            .access_ext_mem = true, // allow to transfer data from/to external memory directly by DMA
#endif
        };
        ESP_RETURN_ON_ERROR(gdma_config_transfer(dma_ctx->tx_dma_chan, &trans_cfg), SPI_TAG, "config gdma tx transfer failed");
        if (dma_ctx->rx_dma_chan) {
            ESP_RETURN_ON_ERROR(gdma_config_transfer(dma_ctx->rx_dma_chan, &trans_cfg), SPI_TAG, "config gdma rx transfer failed");
        }

        // Get DMA alignment constraints
        gdma_channel_alignment_info_t tx_align_info;
        gdma_get_channel_alignment_constraints(dma_ctx->tx_dma_chan, &tx_align_info);
        dma_ctx->dma_align_tx_int = tx_align_info.int_mem_alignment;
        dma_ctx->dma_align_tx_ext = tx_align_info.ext_enc_mem_alignment;
        if (dma_ctx->rx_dma_chan) {
            gdma_channel_alignment_info_t rx_align_info;
            gdma_get_channel_alignment_constraints(dma_ctx->rx_dma_chan, &rx_align_info);
            dma_ctx->dma_align_rx_int = rx_align_info.int_mem_alignment;
            dma_ctx->dma_align_rx_ext = rx_align_info.ext_enc_mem_alignment;
        } else {
            dma_ctx->dma_align_rx_int = dma_ctx->dma_align_tx_int;
            dma_ctx->dma_align_rx_ext = dma_ctx->dma_align_tx_ext;
        }"""

OLD_DESC = """\
    ESP_RETURN_ON_ERROR(gdma_new_link_list(&link_cfg, &dma_ctx->tx_link_handle), SPI_TAG, "failed to allocate tx dma link");
    ESP_GOTO_ON_ERROR(gdma_new_link_list(&link_cfg, &dma_ctx->rx_link_handle), cleanup, SPI_TAG, "failed to allocate rx dma link");

    // save link info
    dma_ctx->dma_desc_num = link_cfg.num_items;
    dma_ctx->dmadesc_tx = (spi_dma_desc_t *)gdma_link_get_head_addr(dma_ctx->tx_link_handle);
    dma_ctx->dmadesc_rx = (spi_dma_desc_t *)gdma_link_get_head_addr(dma_ctx->rx_link_handle);"""

NEW_DESC = """\
    ESP_RETURN_ON_ERROR(gdma_new_link_list(&link_cfg, &dma_ctx->tx_link_handle), SPI_TAG, "failed to allocate tx dma link");
    if (dma_ctx->rx_dma_chan) {
        ESP_GOTO_ON_ERROR(gdma_new_link_list(&link_cfg, &dma_ctx->rx_link_handle), cleanup, SPI_TAG, "failed to allocate rx dma link");
    } else {
        dma_ctx->rx_link_handle = NULL;
    }

    // save link info
    dma_ctx->dma_desc_num = link_cfg.num_items;
    dma_ctx->dmadesc_tx = (spi_dma_desc_t *)gdma_link_get_head_addr(dma_ctx->tx_link_handle);
    dma_ctx->dmadesc_rx = dma_ctx->rx_link_handle ? (spi_dma_desc_t *)gdma_link_get_head_addr(dma_ctx->rx_link_handle) : NULL;"""

OLD_INC = '#include <stdatomic.h>'
NEW_INC = '#include <stdatomic.h>\n#include <stdint.h>'

OLD_TAG = 'static const char *SPI_TAG = "spi_common";'
NEW_TAG = """\
static const char *SPI_TAG = "spi_common";

#if CONFIG_IDF_TARGET_ESP32S31
static DRAM_ATTR _Atomic uintptr_t s_mosaico_spi2_synced_begin;
static DRAM_ATTR _Atomic uintptr_t s_mosaico_spi2_synced_end;

void mosaico_spi2_set_tx_presynced_range(const void *buf, size_t len)
{
    uintptr_t b = (uintptr_t)buf;
    uintptr_t e = (buf != NULL && len != 0u && b <= UINTPTR_MAX - len) ? (b + len) : 0u;
    atomic_store_explicit(&s_mosaico_spi2_synced_end, 0u, memory_order_release);
    atomic_store_explicit(&s_mosaico_spi2_synced_begin, b, memory_order_relaxed);
    atomic_store_explicit(&s_mosaico_spi2_synced_end, e, memory_order_release);
}
#endif"""

OLD_MSYNC = """\
    uint32_t sync_flags = is_tx ? (ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED) : ESP_CACHE_MSYNC_FLAG_DIR_M2C;
    esp_err_t ret = esp_cache_msync((void *)buffer, need_malloc ? align_len : len, sync_flags);
    // ESP_ERR_NOT_SUPPORTED stands for not cache sync required, it's allowed here
    ESP_RETURN_ON_FALSE_ISR((ret == ESP_OK) || (ret == ESP_ERR_NOT_SUPPORTED), ESP_ERR_INVALID_ARG, SPI_TAG, "sync failed for %s buffer", is_tx ? "TX" : "RX");"""

NEW_MSYNC = """\
    bool skip_sync = false;
#if CONFIG_IDF_TARGET_ESP32S31
    if (host_id == SPI3_HOST && is_tx && !need_malloc) {
        uintptr_t se = atomic_load_explicit(&s_mosaico_spi2_synced_end, memory_order_acquire);
        if (se != 0u) {
            uintptr_t sb = atomic_load_explicit(&s_mosaico_spi2_synced_begin, memory_order_relaxed);
            uintptr_t addr = (uintptr_t)buffer;
            if (addr >= sb && len <= se - addr) {
                skip_sync = true;
            }
        }
    }
#endif
    if (!skip_sync) {
        uint32_t sync_flags = is_tx ? (ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED) : ESP_CACHE_MSYNC_FLAG_DIR_M2C;
        esp_err_t ret = esp_cache_msync((void *)buffer, need_malloc ? align_len : len, sync_flags);
        // ESP_ERR_NOT_SUPPORTED stands for not cache sync required, it's allowed here
        ESP_RETURN_ON_FALSE_ISR((ret == ESP_OK) || (ret == ESP_ERR_NOT_SUPPORTED), ESP_ERR_INVALID_ARG, SPI_TAG, "sync failed for %s buffer", is_tx ? "TX" : "RX");
    }"""


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()

    src = args.source.read_text(encoding="utf-8")
    for label, old_blk in (("OLD_ALLOC", OLD_ALLOC), ("OLD_DESC", OLD_DESC),
                           ("OLD_INC", OLD_INC), ("OLD_TAG", OLD_TAG), ("OLD_MSYNC", OLD_MSYNC)):
        if src.count(old_blk) != 1:
            raise SystemExit(f"patch_spi2_tx_only_dma: expected 1 {label} block, found {src.count(old_blk)}")

    out = (
        src.replace(OLD_ALLOC, NEW_ALLOC, 1)
        .replace(OLD_DESC, NEW_DESC, 1)
        .replace(OLD_INC, NEW_INC, 1)
        .replace(OLD_TAG, NEW_TAG, 1)
        .replace(OLD_MSYNC, NEW_MSYNC, 1)
    )
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if not args.output.exists() or args.output.read_text(encoding="utf-8") != out:
        args.output.write_text(out, encoding="utf-8")


if __name__ == "__main__":
    main()
