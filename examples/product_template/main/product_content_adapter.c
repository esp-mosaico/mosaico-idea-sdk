/** Product-owned scene and behavior; shared chrome and hardware stay in the framework. */
#include "product_content_adapter.h"

#include <string.h>

#include "mosaico_runtime.h"
#include "mosaico_touch.h"
#include "mosaico_product_manifest.h"
#ifdef MOSAICO_PRODUCT_SCENE
#include "mosaico_product_scene.h"
#include "mosaico_system_product.h"
#endif

static bool s_lang_en;

typedef struct {
    bool started;
    bool action_complete;
    uint16_t last_event_type;
    /* The action key (key 1) reaches the product as raw edges; the shared
     * decoder turns them into clicks. Without on_frame() there is no tick,
     * so the double-click window and the hold are switched off and every
     * release is a click. A product that adds on_frame() can restore the
     * spec timings by passing 0 for both. */
    mosaico_key_detector_t action_key;
} product_context_t;

static product_context_t s_product;

typedef struct {
    uint8_t action_complete;
    uint8_t reserved[3];
} product_persistent_state_t;

static product_persistent_state_t s_persistent_state;

static bool product_state_validate(const void *data, size_t size, void *context)
{
    (void)context;
    if (data == NULL || size != sizeof(product_persistent_state_t)) return false;
    product_persistent_state_t value;
    memcpy(&value, data, sizeof(value));
    return value.action_complete <= 1u && value.reserved[0] == 0u &&
           value.reserved[1] == 0u && value.reserved[2] == 0u;
}

const mosaico_board_product_state_t *product_state_descriptor_get(void)
{
    static const mosaico_board_product_state_t state = {
        .schema_version = 1u,
        .data = &s_persistent_state,
        .size = sizeof(s_persistent_state),
        .validate = product_state_validate,
    };
    return &state;
}

static mosaico_theme_t THEMES[] = {
    {
        .key = "product",
        .zh = NULL,
        .en = NULL,
        .acc = { .red = 0xC9, .green = 0xA9, .blue = 0x6A },
        .tag_zh = NULL,
        .tag_en = NULL,
    },
};

static mosaico_mode_t s_modes[MOSAICO_SPEC_MAX_MODES];
static mosaico_guide_line_t s_guide[1];

static void product_scene_update(bool complete)
{
#ifdef MOSAICO_PRODUCT_SCENE
    esp_gsp_handle_t ui = mosaico_gsp_product_ui();
    if (ui != NULL) {
        (void)mosaico_product_template_set_action_text(
            ui, complete ? "1" : "0");
    }
#else
    (void)complete;
#endif
}

static void content_update(const mosaico_ctx_t *ctx)
{
    s_lang_en = ctx->lang_en;
}

static void on_center_tap(const mosaico_ctx_t *ctx)
{
    const mosaico_product_contract_style_t *style =
        mosaico_product_contract_style_at(&mosaico_product_manifest_contract,
                                        ctx->mode, ctx->style);
    const char *style_name = style ? (ctx->lang_en ? style->en : style->zh)
                                   : NULL;
    const char *product_name = ctx->lang_en
        ? mosaico_product_manifest_contract.product_name_en
        : mosaico_product_manifest_contract.product_name_zh;
    mosaico_rt_toast(style_name ? style_name : product_name);
}

static void product_start(void *context)
{
    product_context_t *product = (product_context_t *)context;
    product->started = true;
    product->action_complete = s_persistent_state.action_complete != 0u;
    product_scene_update(product->action_complete);
    product->last_event_type = MOSAICO_PRODUCT_EVENT_NONE;
    mosaico_key_detector_init(&product->action_key,
                              MOSAICO_KEY_DETECTOR_DISABLED,
                              MOSAICO_KEY_DETECTOR_DISABLED);
}

static void product_stop(void *context)
{
    product_context_t *product = (product_context_t *)context;
    product->started = false;
    mosaico_key_detector_cancel(&product->action_key);
}

static void product_event(void *context, const mosaico_product_event_t *event)
{
    product_context_t *product = (product_context_t *)context;
    if (!product->started || event == NULL) return;
    product->last_event_type = event->type;

    if (event->type == MOSAICO_PRODUCT_EVENT_ACTIVITY &&
        event->payload_size == sizeof(mosaico_product_activity_payload_t)) {
        mosaico_product_activity_payload_t activity;
        memcpy(&activity, event->payload, sizeof activity);
        mosaico_key_action_t action = MOSAICO_KEY_NONE;
        if (mosaico_key_detector_activity(&product->action_key, &activity, 1,
                                          event->timestamp_ms, &action) &&
            action == MOSAICO_KEY_CLICK) {
            /* The action key carries no system meaning; the runtime gives
             * it no cue either, so the product acknowledges its own click. */
            mosaico_rt_ui_cue(MOSAICO_UI_CUE_KEY);
            const mosaico_state_t *state = mosaico_rt_state();
            if (state != NULL && state->boot_stage == 0u) {
                const char *name = s_lang_en
                    ? mosaico_product_manifest_contract.product_name_en
                    : mosaico_product_manifest_contract.product_name_zh;
                mosaico_rt_toast(name != NULL ? name : "");
            }
        }
    }
}

static bool product_tap(void *context, const mosaico_ctx_t *ctx,
                        int16_t x, int16_t y)
{
    product_context_t *product = (product_context_t *)context;
    (void)x;
    (void)y;
    if (!product->started) return false;
    product->action_complete = !product->action_complete;
    s_persistent_state.action_complete = product->action_complete ? 1u : 0u;
    (void)mosaico_board_product_state_save();
    product_scene_update(product->action_complete);
    on_center_tap(ctx);
    return true;
}

static const mosaico_product_ops_t PRODUCT_OPS = {
    .on_start = product_start,
    .on_stop = product_stop,
    .on_event = product_event,
    .on_tap = product_tap,
};

const mosaico_content_adapter_t *product_content_adapter_get(void)
{
    static mosaico_content_adapter_t adapter;
    if (!adapter.id) {
        for (uint8_t index = 0;
             index < mosaico_product_manifest_contract.mode_count; ++index) {
            s_modes[index].zh = mosaico_product_manifest_contract.modes[index].zh;
            s_modes[index].en = mosaico_product_manifest_contract.modes[index].en;
            s_modes[index].styles =
                mosaico_product_manifest_contract.modes[index].style_count;
        }
        adapter.id = mosaico_product_manifest_contract.product_id;
        adapter.version = mosaico_product_manifest_contract.product_version;
        THEMES[0].zh = mosaico_product_manifest_contract.product_name_zh;
        THEMES[0].en = mosaico_product_manifest_contract.product_name_en;
        adapter.themes = THEMES;
        adapter.theme_count = 1;
        adapter.default_theme = 0;
        adapter.modes = s_modes;
        adapter.mode_count = mosaico_product_manifest_contract.mode_count;
        adapter.content_update = content_update;
        adapter.on_center_tap = on_center_tap;
        s_guide[0].zh = mosaico_product_contract_text(
            &mosaico_product_manifest_contract, "home.action", false);
        s_guide[0].en = mosaico_product_contract_text(
            &mosaico_product_manifest_contract, "home.action", true);
        adapter.guide_lines = s_guide;
        adapter.guide_line_count = 1;
    }
    return &adapter;
}

const mosaico_product_descriptor_t *product_descriptor_get(void)
{
    static mosaico_product_descriptor_t descriptor;
    if (!descriptor.abi_version) {
        mosaico_product_descriptor_from_legacy(&descriptor,
                                             product_content_adapter_get());
        descriptor.ops = &PRODUCT_OPS;
        descriptor.context = &s_product;
        descriptor.capabilities =
            mosaico_product_manifest_contract.capabilities;
    }
    return &descriptor;
}
