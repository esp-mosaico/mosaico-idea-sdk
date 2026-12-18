#pragma once

#include <stddef.h>

#include "gsp/gsp_font_catalog.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Return the conversation font's GSP catalog, mapped from the `font` partition.
 *
 * The catalog borrows the flash-mapped bytes: no atlas is copied into RAM
 * (decision O13). It is opened on the first call and kept for the life of the
 * process; pass it to `esp_gsp_config_t.font_catalog` before GSP starts.
 * Returns NULL when the partition holds no catalog, which leaves conversation
 * text without its pack - the UI still runs, and the board reports it.
 */
const gsp_font_catalog_t *mosaico_gsp_conversation_font_catalog(void);

/**
 * Return the raw flash-mapped `font` partition pointer and its validated SFNT
 * (OTF/TTF) byte length when `MOSAICO_GSP_DYNAMIC_FONT` is active.
 *
 * Shares the single `esp_partition_mmap` handle with no RAM copy. Returns NULL
 * if the partition is missing or does not contain a valid SFNT container.
 */
const void *mosaico_gsp_conversation_font_ttf(size_t *out_size);

/**
 * Return the raw flash-mapped `font` partition pointer and its partition byte
 * size, sharing the single `esp_partition_mmap` handle with zero extra MMU
 * pages and zero RAM copies. Products using custom Canvas renderers can pass
 * this buffer directly to `mosaico_gfb_open()` or FreeType.
 */
const void *mosaico_gsp_font_partition_mmap(size_t *out_size);

#ifdef __cplusplus
}
#endif
