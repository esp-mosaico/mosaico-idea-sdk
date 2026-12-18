/* Owns: the defensive validation of a product's content adapter.
 * Tested by: adapter_validation and board_product_sim_services (compile
 * it). */
#include "mosaico_content_adapter.h"

#include <stddef.h>

static bool fail(const char **reason, const char *message)
{
    if (reason) *reason = message;
    return false;
}

static bool nonempty(const char *text)
{
    return text && text[0] != '\0';
}

bool mosaico_content_adapter_validate(const mosaico_content_adapter_t *adapter,
                                    const char **reason)
{
    if (reason) *reason = NULL;
    if (!adapter) return fail(reason, "adapter is NULL");
    if (!nonempty(adapter->id)) return fail(reason, "adapter.id is required");
    if (!nonempty(adapter->version)) return fail(reason, "adapter.version is required");

    if (!adapter->themes || adapter->theme_count == 0) {
        return fail(reason, "at least one theme is required");
    }
    if (adapter->default_theme >= adapter->theme_count) {
        return fail(reason, "default_theme is out of range");
    }
    for (uint8_t i = 0; i < adapter->theme_count; ++i) {
        const mosaico_theme_t *theme = &adapter->themes[i];
        if (!nonempty(theme->key)) return fail(reason, "theme.key is required");
        if (!nonempty(theme->zh) || !nonempty(theme->en)) {
            return fail(reason, "theme zh/en names are required");
        }
    }

    if (!adapter->modes || adapter->mode_count == 0 || adapter->mode_count > MOSAICO_SPEC_MAX_MODES) {
        return fail(reason, "mode_count must be within 1..MOSAICO_SPEC_MAX_MODES");
    }
    for (uint8_t i = 0; i < adapter->mode_count; ++i) {
        const mosaico_mode_t *mode = &adapter->modes[i];
        if (!nonempty(mode->zh) || !nonempty(mode->en)) {
            return fail(reason, "mode zh/en names are required");
        }
        if (mode->styles == 0 || mode->styles > MOSAICO_SPEC_MAX_STYLES) {
            return fail(reason, "mode styles must be within 1..MOSAICO_SPEC_MAX_STYLES");
        }
    }

    if ((adapter->style_accents == NULL) != (adapter->style_accent_count == 0)) {
        return fail(reason, "style accents pointer/count mismatch");
    }
    if (adapter->guide_line_count > MOSAICO_SPEC_MAX_GUIDE_LINES) {
        return fail(reason, "guide_line_count exceeds MOSAICO_SPEC_MAX_GUIDE_LINES");
    }
    if ((adapter->guide_lines == NULL) != (adapter->guide_line_count == 0)) {
        return fail(reason, "guide lines pointer/count mismatch");
    }
    for (uint8_t i = 0; i < adapter->guide_line_count; ++i) {
        if (!nonempty(adapter->guide_lines[i].zh) || !nonempty(adapter->guide_lines[i].en)) {
            return fail(reason, "guide line zh/en text is required");
        }
    }

    return true;
}
