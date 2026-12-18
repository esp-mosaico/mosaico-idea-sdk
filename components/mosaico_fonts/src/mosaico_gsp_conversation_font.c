/* The conversation font as a GSP font catalog, mapped from the `font`
 * partition and never copied.
 *
 * The pack holds the glyph store's conversation font, all 6,651 drawable
 * codepoints of glyphs/font_noto_common_24_4.mgf, plus the two its fallback
 * `mosaico_body_24` draws. GSP atlases are 8-bit and GSP has no font
 * compression, so it is 3.7 MB: it cannot live in the application image, and it
 * is built with the system scene and written to `font` instead
 * (cmake/mosaico_gsp_bundle.cmake, tools/mosaico_font_catalog.py).
 *
 * `gsp_font_catalog_create()` opens a *borrowed* GSPB: it keeps the pointer and
 * reads glyphs from it, so the partition is `esp_partition_mmap`ed and the
 * atlas stays in flash, behind the MMU and the data cache. Nothing is copied
 * into internal RAM or PSRAM; the catalog handle itself is the only allocation.
 *
 * `verify_crc` is left off: GSP checks the container's bounds when it opens the
 * catalog, and a CRC over 3.7 MB of flash would be read at every boot. The
 * bytes are proven at install time instead - a System Update verifies each
 * component, and mosaico_font_catalog.py pins the pack's digest.
 */
#include "mosaico_gsp_conversation_font.h"

#include <inttypes.h>
#include <string.h>

#include "esp_log.h"
#include "esp_partition.h"

static const char *TAG = "mosaico_font";

static gsp_font_catalog_t *s_catalog;
static esp_partition_mmap_handle_t s_mmap;
static const void *s_font_mapped;
static size_t s_font_part_size;
static size_t s_font_ttf_size;

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static const void *map_font_partition(size_t *out_size)
{
    if (s_font_mapped == NULL) {
        const esp_partition_t *partition = esp_partition_find_first(
            ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "font");
        if (partition == NULL) {
            ESP_LOGE(TAG, "no 'font' partition: conversation text would draw no glyphs");
            return NULL;
        }
        const void *mapped = NULL;
        const esp_err_t err = esp_partition_mmap(partition, 0, partition->size,
                                                 ESP_PARTITION_MMAP_DATA, &mapped, &s_mmap);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "mapping 'font' (%" PRIu32 " bytes) failed: %s",
                     partition->size, esp_err_to_name(err));
            return NULL;
        }
        s_font_mapped = mapped;
        s_font_part_size = (size_t)partition->size;
    }
    if (out_size != NULL) {
        *out_size = s_font_part_size;
    }
    return s_font_mapped;
}

const void *mosaico_gsp_font_partition_mmap(size_t *out_size)
{
    return map_font_partition(out_size);
}

const gsp_font_catalog_t *mosaico_gsp_conversation_font_catalog(void)
{
    if (s_catalog != NULL) {
        return s_catalog;
    }
    size_t part_size = 0U;
    const void *mapped = map_font_partition(&part_size);
    if (mapped == NULL) {
        return NULL;
    }
    const gsp_err_t gsp_err = gsp_font_catalog_create(mapped, part_size, false, &s_catalog);
    if (gsp_err != GSP_OK) {
        ESP_LOGE(TAG, "the 'font' partition holds no GSP font catalog (0x%x); install one with "
                      "`mosaico.py iris system-update`", (unsigned)gsp_err);
        s_catalog = NULL;
        return NULL;
    }
    ESP_LOGI(TAG, "conversation font catalog mapped from 'font': %u bytes, not copied",
             (unsigned)part_size);
    return s_catalog;
}

const void *mosaico_gsp_conversation_font_ttf(size_t *out_size)
{
    if (out_size != NULL) {
        *out_size = 0U;
    }
    size_t part_size = 0U;
    const uint8_t *mapped = (const uint8_t *)map_font_partition(&part_size);
    if (mapped == NULL || part_size < 12U) {
        return NULL;
    }
    if (s_font_ttf_size != 0U) {
        if (out_size != NULL) {
            *out_size = s_font_ttf_size;
        }
        return mapped;
    }
    const uint32_t tag = read_be32(mapped);
    if (tag != 0x4F54544FU && tag != 0x00010000U && tag != 0x74727565U) {
        ESP_LOGE(TAG, "the 'font' partition holds no SFNT font (tag=0x%08" PRIx32 ")", tag);
        return NULL;
    }
    const uint16_t num_tables = read_be16(mapped + 4);
    const size_t dir_end = 12U + (size_t)num_tables * 16U;
    if (num_tables == 0U || dir_end > part_size) {
        ESP_LOGE(TAG, "invalid SFNT table directory (%u tables)", (unsigned)num_tables);
        return NULL;
    }
    size_t max_end = (dir_end + 3U) & ~3U;
    for (uint16_t i = 0U; i < num_tables; ++i) {
        const uint8_t *rec = mapped + 12U + (size_t)i * 16U;
        const uint32_t off = read_be32(rec + 8);
        const uint32_t len = read_be32(rec + 12);
        if ((size_t)off > part_size || (size_t)len > part_size - (size_t)off) {
            ESP_LOGE(TAG, "SFNT table %u out of partition bounds", (unsigned)i);
            return NULL;
        }
        const size_t end = (size_t)off + (size_t)len;
        if (end > max_end) {
            max_end = end;
        }
    }
    s_font_ttf_size = max_end;
    if (out_size != NULL) {
        *out_size = s_font_ttf_size;
    }
    ESP_LOGI(TAG, "conversation SFNT font mapped from 'font': %u bytes, not copied",
             (unsigned)s_font_ttf_size);
    return mapped;
}
