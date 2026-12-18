/* Owns: the device's start-up of the GSP UI (mosaico_gsp_ui_start()).
 * Tested by: the firmware build; the board-frame check
 * (tools/gsp_device_test) on hardware; no host test. */
/* Device start-up of the framework UI on ESP-GSP: the embedded system scene
 * on the display the board describes. The bundle is the substituted one of
 * cmake/mosaico_gsp_bundle.cmake, embedded in flash rodata by the package's
 * gsp_embed.S.in; GSP checks its container CRCs and resource bounds.
 *
 * The conversation font's 3.7 MB pack is not in the bundle: it is the `font`
 * partition's catalog, mapped and borrowed rather than copied (decision O13,
 * components/mosaico_fonts/src/mosaico_gsp_conversation_font.c). GSP resolves
 * the toast's external font through esp_gsp_config_t.font_catalog. */
#include "mosaico_gsp_ui.h"

#include "esp_check.h"
#include "esp_log.h"
#include "mosaico_gsp_conversation_font.h"
#include "mosaico_spec.h"
#include "mosaico_system_gsp.h"
#if MOSAICO_GSP_DEVICE_TEST
#include "mosaico_devtest_gsp.h"
#endif
#if MOSAICO_GSP_COMPRESSED_BUNDLE
#include <string.h>

#include "mosaico_zlib.h"

#define MOSAICO_GSPZ_HEADER_BYTES 12U
#define MOSAICO_GSPZ_MIN_RAW_BYTES 32U
#define MOSAICO_GSPZ_MAX_RAW_BYTES (8U * 1024U * 1024U)
#define MOSAICO_GSPZ_ALIGN_BYTES 64U

static void *s_inflated_bundle;

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static esp_err_t inflate_gspz_buffer(const void *in_buf, size_t in_size, const char *label,
                                     const char *tag, const void **out_buf, size_t *out_size,
                                     void **out_owned)
{
    *out_buf = in_buf;
    *out_size = in_size;
    *out_owned = NULL;
    if (in_buf == NULL || in_size < MOSAICO_GSPZ_HEADER_BYTES) {
        return ESP_OK;
    }
    const uint8_t *src = (const uint8_t *)in_buf;
    if (memcmp(src, "GSPZ", 4) != 0) {
        return ESP_OK;
    }
    const uint32_t raw_size = read_le32(src + 4);
    const uint32_t expected_adler = read_le32(src + 8);
    const size_t comp_size = in_size - MOSAICO_GSPZ_HEADER_BYTES;
    if (raw_size < MOSAICO_GSPZ_MIN_RAW_BYTES || raw_size > MOSAICO_GSPZ_MAX_RAW_BYTES ||
        comp_size == 0U) {
        ESP_LOGE(tag, "invalid %s GSPZ header (raw=%u comp=%u)",
                 label, (unsigned)raw_size, (unsigned)comp_size);
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t *dst = mosaico_psram_aligned_alloc(MOSAICO_GSPZ_ALIGN_BYTES, raw_size);
    if (dst == NULL) {
        ESP_LOGE(tag, "PSRAM alloc failed for %u-byte %s", (unsigned)raw_size, label);
        return ESP_ERR_NO_MEM;
    }
    if (!mosaico_zlib_inflate(src + MOSAICO_GSPZ_HEADER_BYTES, comp_size,
                              dst, raw_size, expected_adler)) {
        mosaico_psram_free(dst);
        ESP_LOGE(tag, "%s GSPZ inflate or Adler-32 check failed (exp=0x%08x)",
                 label, (unsigned)expected_adler);
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (memcmp(dst, "GSPB", 4) != 0) {
        mosaico_psram_free(dst);
        ESP_LOGE(tag, "%s GSPZ payload magic mismatch", label);
        return ESP_ERR_INVALID_CRC;
    }
    ESP_LOGI(tag, "inflated %s %u -> %u bytes in PSRAM",
             label, (unsigned)in_size, (unsigned)raw_size);
    *out_buf = dst;
    *out_size = raw_size;
    *out_owned = dst;
    return ESP_OK;
}

static esp_err_t inflate_bundle_if_compressed(esp_gsp_config_t *config, const char *tag,
                                              void **out_owned)
{
    *out_owned = NULL;
    if (config->bundle != NULL && config->bundle_size >= 4U &&
        memcmp(config->bundle, "GSPZ", 4) == 0 && s_inflated_bundle != NULL) {
        ESP_LOGE(tag, "GSP bundle already inflated");
        return ESP_ERR_INVALID_STATE;
    }
    return inflate_gspz_buffer(config->bundle, config->bundle_size, "GSP bundle", tag,
                               &config->bundle, &config->bundle_size, out_owned);
}
#endif

#if MOSAICO_GSP_DYNAMIC_FONT
extern const uint8_t mosaico_system_font_fallback_start[];
extern const uint8_t mosaico_system_font_fallback_end[];

static const void *s_font_fallback_data;
static size_t s_font_fallback_size;
static gsp_font_catalog_t *s_font_fallback_catalog;

static const gsp_font_catalog_t *open_dynamic_font_fallback(const char *tag)
{
    if (s_font_fallback_catalog != NULL) {
        return s_font_fallback_catalog;
    }
    const void *raw = mosaico_system_font_fallback_start;
    const size_t raw_size =
        (size_t)(mosaico_system_font_fallback_end - mosaico_system_font_fallback_start);
    const void *data = raw;
    size_t data_size = raw_size;
    void *owned = NULL;
#if MOSAICO_GSP_COMPRESSED_BUNDLE
    if (inflate_gspz_buffer(raw, raw_size, "font fallback catalog", tag,
                            &data, &data_size, &owned) != ESP_OK) {
        return NULL;
    }
#endif
    const gsp_err_t err = gsp_font_catalog_create(data, data_size, false, &s_font_fallback_catalog);
    if (err != GSP_OK) {
        ESP_LOGE(tag, "opening fallback font catalog failed (0x%x)", (unsigned)err);
#if MOSAICO_GSP_COMPRESSED_BUNDLE
        mosaico_psram_free(owned);
#endif
        s_font_fallback_catalog = NULL;
        return NULL;
    }
    (void)owned;
    s_font_fallback_data = data;
    s_font_fallback_size = data_size;
    return s_font_fallback_catalog;
}

const void *mosaico_gsp_dynamic_font_fallback(size_t *out_size);

const void *mosaico_gsp_dynamic_font_fallback(size_t *out_size)
{
    if (out_size != NULL) {
        *out_size = s_font_fallback_size;
    }
    return s_font_fallback_data;
}
#endif

static const char *TAG = "mosaico_gsp";

typedef struct {
    esp_gsp_esp_lcd_prepare_cb_t prepare;
    void *prepare_ctx;
    esp_gsp_err_t ui_err;
    bool called;
} mosaico_gsp_prepare_ctx_t;

#if !MOSAICO_GSP_DEVICE_TEST
static void mosaico_gsp_ui_prepare_cb(esp_gsp_handle_t ui, void *ctx)
{
    mosaico_gsp_prepare_ctx_t *p = (mosaico_gsp_prepare_ctx_t *)ctx;
    p->called = true;
    p->ui_err = mosaico_gsp_ui_init(ui);
    if (p->ui_err == ESP_GSP_OK && p->prepare != NULL) {
        p->prepare(ui, p->prepare_ctx);
    }
}
#endif

esp_err_t mosaico_gsp_ui_start_prepared(const esp_gsp_esp_lcd_config_t *lcd,
                                        esp_gsp_esp_lcd_prepare_cb_t prepare,
                                        void *prepare_ctx,
                                        esp_gsp_handle_t *out_ui)
{
    ESP_RETURN_ON_FALSE(lcd != NULL && out_ui != NULL, ESP_ERR_INVALID_ARG, TAG,
                        "display configuration missing");
#if MOSAICO_GSP_DEVICE_TEST
    /* A device check (tools/gsp_device_test): a static test scene only. Its
     * conversation text reads the system scene's catalog, which `font` holds. */
    esp_gsp_config_t config = gsp_mosaico_devtest_config();
#else
    esp_gsp_config_t config = gsp_mosaico_system_config();
#endif
    /* GSP refuses a bundle whose external font pack it cannot find ("Missing
     * font asset"), so without the catalog the system scene does not start at
     * all. A System Update always carries `font` on this backend
     * (cmake/mosaico_system_update.cmake). */
#if MOSAICO_GSP_DYNAMIC_FONT
    config.font_catalog = open_dynamic_font_fallback(TAG);
    config.ttf = mosaico_gsp_conversation_font_ttf(&config.ttf_size);
#else
    config.font_catalog = mosaico_gsp_conversation_font_catalog();
#endif
    /* Both `ota_0` and `font` are SHA256-verified at install time (and `ota_0`
     * at boot). Keep structural/bounds checks and skip redundant per-boot CRC32. */
    config.disable_bundle_crc = true;
    /* A closed drawer (the control centre) starts its pull anywhere in the
     * spec's edge-origin band, as the gesture policy does, not only in GSP's
     * default 24 px. The PC simulator's GSP keeps its own default: it takes
     * no instance configuration. */
    ESP_RETURN_ON_FALSE(esp_gsp_config_set(&config, ESP_GSP_FIELD_DRAWER_EDGE_SLOP_PX,
                                           MOSAICO_SPEC_EDGE_ORIGIN_PX) == ESP_GSP_CONFIG_SET_OK,
                        ESP_ERR_INVALID_ARG, TAG, "drawer edge slop");
    esp_gsp_handle_t ui = NULL;
#if MOSAICO_GSP_COMPRESSED_BUNDLE
    void *owned_bundle = NULL;
    ESP_RETURN_ON_ERROR(inflate_bundle_if_compressed(&config, TAG, &owned_bundle), TAG,
                        "GSP bundle decompression failed");
#endif
#if MOSAICO_GSP_DEVICE_TEST
    const esp_err_t start_err = esp_gsp_esp_lcd_start_prepared(&config, lcd, prepare, prepare_ctx, &ui);
    if (start_err != ESP_OK) {
#if MOSAICO_GSP_COMPRESSED_BUNDLE
        mosaico_psram_free(owned_bundle);
#endif
        ESP_LOGE(TAG, "GSP start (%u-byte bundle%s): %s", (unsigned)config.bundle_size,
                 config.font_catalog == NULL
                     ? "; the `font` partition holds no conversation font catalog"
                     : "",
                 esp_err_to_name(start_err));
        return start_err;
    }
#if MOSAICO_GSP_COMPRESSED_BUNDLE
    if (owned_bundle != NULL) {
        s_inflated_bundle = owned_bundle;
    }
#endif
    ESP_LOGW(TAG, "device-test scene up (%u-byte bundle); the system scene is not shown",
             (unsigned)config.bundle_size);
    *out_ui = ui;
    return ESP_OK;
#else
    mosaico_gsp_prepare_ctx_t prep = {
        .prepare = prepare,
        .prepare_ctx = prepare_ctx,
        .ui_err = ESP_GSP_ERR_INVALID_STATE,
        .called = false,
    };
    const esp_err_t start_err = esp_gsp_esp_lcd_start_prepared(&config, lcd, mosaico_gsp_ui_prepare_cb, &prep, &ui);
    if (start_err != ESP_OK) {
#if MOSAICO_GSP_COMPRESSED_BUNDLE
        mosaico_psram_free(owned_bundle);
#endif
        ESP_LOGE(TAG, "GSP start (%u-byte bundle%s): %s", (unsigned)config.bundle_size,
                 config.font_catalog == NULL
                     ? "; the `font` partition holds no conversation font catalog"
                     : "",
                 esp_err_to_name(start_err));
        return start_err;
    }
#if MOSAICO_GSP_COMPRESSED_BUNDLE
    if (owned_bundle != NULL) {
        s_inflated_bundle = owned_bundle;
    }
#endif
    /* The header and the bundle come from one build, so a refusal here is a
     * build defect. The UI keeps running; the board reports the failure. */
    ESP_RETURN_ON_FALSE(prep.called && prep.ui_err == ESP_GSP_OK, ESP_ERR_INVALID_STATE, TAG,
                        "the embedded bundle is not the system scene (0x%x)", (unsigned)prep.ui_err);
    ESP_LOGI(TAG, "system scene up (%u-byte bundle)", (unsigned)config.bundle_size);
    *out_ui = ui;
    return ESP_OK;
#endif
}

esp_err_t mosaico_gsp_ui_start(const esp_gsp_esp_lcd_config_t *lcd, esp_gsp_handle_t *out_ui)
{
    return mosaico_gsp_ui_start_prepared(lcd, NULL, NULL, out_ui);
}
