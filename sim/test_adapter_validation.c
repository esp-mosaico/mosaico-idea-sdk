#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "mosaico_content_adapter.h"
#include "mosaico_product.h"
#include "mosaico_product_contract.h"

static const mosaico_theme_t THEME = {
    .key = "test",
    .zh = "测试",
    .en = "Test",
};

static mosaico_mode_t s_mode = {
    .zh = "主页",
    .en = "Home",
    .styles = 1,
};

static bool scene_event(void *context, const mosaico_ctx_t *ctx,
                         const struct esp_gsp_event *event)
{
    (void)context; (void)ctx; (void)event;
    return true;
}

static mosaico_content_adapter_t valid_adapter(void)
{
    return (mosaico_content_adapter_t) {
        .id = "adapter-test",
        .version = "1.0.0",
        .themes = &THEME,
        .theme_count = 1,
        .default_theme = 0,
        .modes = &s_mode,
        .mode_count = 1,
    };
}

static const mosaico_mode_t NAV_MODES[] = {
    { .zh = "主页", .en = "Home", .styles = 3 },
    { .zh = "行情", .en = "Market", .styles = 2 },
    { .zh = "自选", .en = "Watchlist", .styles = 1 },
};

static mosaico_content_adapter_t navigation_adapter(void)
{
    mosaico_content_adapter_t adapter = valid_adapter();
    adapter.id = "navigation-policy-test";
    adapter.modes = NAV_MODES;
    adapter.mode_count = 3;
    return adapter;
}

static void on_event(void *context, const mosaico_product_event_t *event)
{
    (void)context;
    (void)event;
}

static void on_frame(void *context, const mosaico_ctx_t *ctx,
                     uint32_t now_ms, uint32_t elapsed_ms)
{
    (void)context;
    (void)ctx;
    (void)now_ms;
    (void)elapsed_ms;
}

static void on_voice(void *context, const mosaico_product_voice_event_t *voice)
{
    (void)context;
    (void)voice;
}

static bool voice_allowed_all(void *context,
                              mosaico_product_voice_source_t source)
{
    (void)context;
    (void)source;
    return true;
}

int main(void)
{
    assert(sizeof(mosaico_product_navigation_policy_t) == 8u);
    assert(MOSAICO_PRODUCT_DESCRIPTOR_V2_NAVIGATION_BASE_SIZE >=
           MOSAICO_PRODUCT_DESCRIPTOR_V2_INPUT_SIZE);
    assert(MOSAICO_PRODUCT_DESCRIPTOR_V2_NAVIGATION_SIZE ==
           MOSAICO_PRODUCT_DESCRIPTOR_V2_NAVIGATION_BASE_SIZE + 8u);
    const char *reason = NULL;
    mosaico_content_adapter_t adapter = valid_adapter();
    assert(mosaico_content_adapter_validate(&adapter, &reason));
    assert(reason == NULL);

    adapter.mode_count = MOSAICO_SPEC_MAX_MODES + 1;
    assert(!mosaico_content_adapter_validate(&adapter, &reason));

    adapter = valid_adapter();
    s_mode.styles = MOSAICO_SPEC_MAX_STYLES + 1;
    assert(!mosaico_content_adapter_validate(&adapter, &reason));
    s_mode.styles = 1;

    adapter = valid_adapter();
    adapter.style_accent_count = 1;
    assert(!mosaico_content_adapter_validate(&adapter, &reason));

    adapter = valid_adapter();
    adapter.guide_line_count = 1;
    assert(!mosaico_content_adapter_validate(&adapter, &reason));

    adapter = valid_adapter();
    mosaico_product_descriptor_t product;
    mosaico_product_descriptor_from_legacy(&product, &adapter);
    assert(mosaico_product_validate(&product, &reason));
    assert(reason == NULL);

    product.abi_version = 2u;
    assert(!mosaico_product_validate(&product, &reason));
    assert(strstr(reason, "ABI") != NULL);
    product.abi_version = MOSAICO_PRODUCT_ABI_VERSION;
    mosaico_product_ops_t scene_ops = { .on_scene_event = scene_event };
    product.ops = &scene_ops;
    assert(!mosaico_product_validate(&product, &reason));
    assert(strstr(reason, "scene capability") != NULL);
    product.capabilities = MOSAICO_PRODUCT_CAP_SCENE;
    assert(mosaico_product_validate(&product, &reason));
    scene_ops.on_scene_event = NULL;
    assert(!mosaico_product_validate(&product, &reason));
    assert(strstr(reason, "on_scene_event") != NULL);
    mosaico_product_descriptor_from_legacy(&product, &adapter);

    product.abi_version++;
    assert(!mosaico_product_validate(&product, &reason));

    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.struct_size = MOSAICO_PRODUCT_DESCRIPTOR_V2_BASE_SIZE - 1;
    assert(!mosaico_product_validate(&product, &reason));

    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.policy.frame_interval_ms = MOSAICO_PRODUCT_FRAME_INTERVAL_MIN_MS - 1;
    assert(!mosaico_product_validate(&product, &reason));

    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.policy.manual_ptt_policy =
        MOSAICO_PRODUCT_MANUAL_PTT_PRESS_TO_TALK + 1;
    assert(!mosaico_product_validate(&product, &reason));

    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.policy.manual_ptt_policy =
        MOSAICO_PRODUCT_MANUAL_PTT_PRESS_TO_TALK;
    assert(mosaico_product_validate(&product, &reason));

    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.struct_size = MOSAICO_PRODUCT_DESCRIPTOR_V2_BASE_SIZE;
    assert(mosaico_product_validate(&product, &reason));

    product.struct_size = MOSAICO_PRODUCT_DESCRIPTOR_V2_BASE_SIZE + 1;
    assert(!mosaico_product_validate(&product, &reason));

    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.power.idle_sleep_policy = MOSAICO_PRODUCT_IDLE_SLEEP_DISABLED;
    assert(mosaico_product_validate(&product, &reason));

    product.power.idle_sleep_policy = MOSAICO_PRODUCT_IDLE_SLEEP_ALWAYS;
    assert(mosaico_product_validate(&product, &reason));

    product.power.idle_sleep_policy = MOSAICO_PRODUCT_IDLE_SLEEP_NEVER;
    assert(mosaico_product_validate(&product, &reason));

    product.power.idle_sleep_policy = MOSAICO_PRODUCT_IDLE_SLEEP_NEVER + 1;
    assert(!mosaico_product_validate(&product, &reason));

    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.struct_size = MOSAICO_PRODUCT_DESCRIPTOR_V2_INPUT_BASE_SIZE;
    assert(mosaico_product_validate(&product, &reason));
    product.struct_size = MOSAICO_PRODUCT_DESCRIPTOR_V2_INPUT_BASE_SIZE + 1;
    assert(!mosaico_product_validate(&product, &reason));

    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.struct_size = MOSAICO_PRODUCT_DESCRIPTOR_V2_POWER_SIZE;
    assert(mosaico_product_validate(&product, &reason));
    product.struct_size = MOSAICO_PRODUCT_DESCRIPTOR_V2_INPUT_SIZE;
    assert(mosaico_product_validate(&product, &reason));
    product.navigation.default_style[0] = 0xff;
    product.navigation.product_owned_style_mode_mask = 0xff;
    product.navigation.reserved[0] = 0xff;
    product.struct_size = MOSAICO_PRODUCT_DESCRIPTOR_V2_NAVIGATION_BASE_SIZE;
    assert(mosaico_product_validate(&product, &reason));
    product.struct_size = MOSAICO_PRODUCT_DESCRIPTOR_V2_NAVIGATION_BASE_SIZE + 1;
    assert(!mosaico_product_validate(&product, &reason));

    adapter = navigation_adapter();
    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.navigation.default_style[0] = 2;
    product.navigation.default_style[1] = 1;
    product.navigation.default_style[2] = 0;
    product.navigation.product_owned_style_mode_mask = 0x07;
    assert(mosaico_product_validate(&product, &reason));
    assert(reason == NULL);
    product.navigation.default_style[0] = 3;
    assert(!mosaico_product_validate(&product, &reason));
    product.navigation.default_style[0] = 2;
    product.navigation.product_owned_style_mode_mask = 0x0f;
    assert(!mosaico_product_validate(&product, &reason));
    product.navigation.product_owned_style_mode_mask = 0x07;
    product.navigation.reserved[0] = 1;
    assert(!mosaico_product_validate(&product, &reason));
    product.navigation.reserved[0] = 0;
    assert(mosaico_product_validate(&product, &reason));

    adapter = valid_adapter();

    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.input.key_policy = MOSAICO_PRODUCT_KEY_CONTENT_CHORD_PTT + 1;
    assert(!mosaico_product_validate(&product, &reason));

    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.input.key_policy = MOSAICO_PRODUCT_KEY_CONTENT_EXCLUSIVE;
    assert(!mosaico_product_validate(&product, &reason));

    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.capabilities = MOSAICO_PRODUCT_CAP_EVENTS;
    assert(!mosaico_product_validate(&product, &reason));

    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.capabilities = MOSAICO_PRODUCT_CAP_MODAL;
    assert(mosaico_product_validate(&product, &reason));

    /* Surfaces handed to the product need callbacks that serve them, also on
     * the ops-less legacy path. */
    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.policy.receive_system_gestures = 1;
    assert(!mosaico_product_validate(&product, &reason));
    assert(strstr(reason, "on_gesture") != NULL);
    mosaico_product_descriptor_from_legacy(&product, &adapter);
    product.policy.owns_voice_ui = 1;
    assert(!mosaico_product_validate(&product, &reason));
    assert(strstr(reason, "voice UI") != NULL);
    {
        static const mosaico_product_ops_t allowed_only = {
            .voice_allowed = voice_allowed_all,
        };
        static const mosaico_product_ops_t voice_ops = {
            .on_voice = on_voice,
            .voice_allowed = voice_allowed_all,
        };
        mosaico_product_descriptor_from_legacy(&product, &adapter);
        product.policy.owns_voice_ui = 1;
        product.capabilities = MOSAICO_PRODUCT_CAP_VOICE;
        product.ops = &allowed_only;
        assert(!mosaico_product_validate(&product, &reason));
        product.ops = &voice_ops;
        assert(mosaico_product_validate(&product, &reason));
    }
    mosaico_product_descriptor_from_legacy(&product, &adapter);

    static const mosaico_product_ops_t event_ops = {
        .on_event = on_event,
    };
    product.capabilities = MOSAICO_PRODUCT_CAP_EVENTS;
    product.ops = &event_ops;
    assert(mosaico_product_validate(&product, &reason));
    product.input.key_policy = MOSAICO_PRODUCT_KEY_CONTENT_EXCLUSIVE;
    assert(mosaico_product_validate(&product, &reason));
    product.input.key_policy = MOSAICO_PRODUCT_KEY_CONTENT_CHORD_PTT;
    assert(mosaico_product_validate(&product, &reason));

    static const mosaico_product_ops_t frame_ops = {
        .on_frame = on_frame,
    };
    product.ops = &frame_ops;
    product.capabilities = MOSAICO_PRODUCT_CAP_FRAME;
    product.input.key_policy = MOSAICO_PRODUCT_KEY_SYSTEM_DEFAULT;
    product.policy.frame_interval_ms = 33;
    assert(mosaico_product_validate(&product, &reason));

    mosaico_product_event_t event;
    mosaico_product_event_init(&event, MOSAICO_PRODUCT_EVENT_NETWORK, 1234);
    assert(event.type == MOSAICO_PRODUCT_EVENT_NETWORK);
    assert(event.timestamp_ms == 1234);
    assert(event.payload_size == 0);

    uint8_t payload[MOSAICO_PRODUCT_EVENT_PAYLOAD_CAPACITY];
    memset(payload, 0xa5, sizeof(payload));
    assert(mosaico_product_event_set_payload(&event, payload, sizeof(payload)));
    assert(event.payload_size == sizeof(payload));
    assert(memcmp(event.payload, payload, sizeof(payload)) == 0);
    assert(!mosaico_product_event_set_payload(&event, payload,
                                             sizeof(payload) + 1));
    assert(event.payload_size == 0);

    assert(mosaico_product_event_set_text(&event, "online"));
    assert(strcmp((const char *)event.payload, "online") == 0);
    char long_text[MOSAICO_PRODUCT_EVENT_PAYLOAD_CAPACITY + 10];
    memset(long_text, 'x', sizeof(long_text));
    long_text[sizeof(long_text) - 1] = '\0';
    assert(!mosaico_product_event_set_text(&event, long_text));
    assert(event.payload[MOSAICO_PRODUCT_EVENT_PAYLOAD_CAPACITY - 1] == '\0');

    char utf8_boundary[100];
    memset(utf8_boundary, 'x', 94);
    memcpy(utf8_boundary + 94, "\xe4\xb8\xad", 4);
    assert(!mosaico_product_event_set_text(&event, utf8_boundary));
    assert(event.payload[94] == '\0');

    static const mosaico_product_contract_mode_t contract_modes[] = {
        { "home", "主页", "Home", 1, { 0, 0, 0 } },
    };
    static const mosaico_product_contract_copy_t contract_copy[] = {
        { "home.title", "产品内容", "Product content" },
    };
    static const mosaico_product_contract_style_t contract_styles[] = {
        { "default", "默认", "Default", 0, 0, { 0, 0 } },
    };
    static const mosaico_product_contract_region_t contract_regions[] = {
        { "content", 24, 72, 312, 216 },
    };
    mosaico_product_contract_t contract = {
        .abi_version = MOSAICO_PRODUCT_CONTRACT_ABI_VERSION,
        .struct_size = sizeof(mosaico_product_contract_t),
        .product_id = "adapter-test",
        .product_version = "1.0.0",
        .product_name_zh = "测试产品",
        .product_name_en = "Test product",
        .screen_width = 360,
        .screen_height = 360,
        .mode_count = 1,
        .copy_count = 1,
        .region_count = 1,
        .style_count = 1,
        .modes = contract_modes,
        .styles = contract_styles,
        .copy = contract_copy,
        .regions = contract_regions,
    };
    adapter = valid_adapter();
    mosaico_product_descriptor_from_legacy(&product, &adapter);
    assert(mosaico_product_contract_validate(&contract, &product, &reason));
    assert(reason == NULL);
    assert(strcmp(mosaico_product_contract_text(&contract, "home.title", false),
                  "产品内容") == 0);
    assert(mosaico_product_contract_text(&contract, "missing", true) == NULL);
    assert(mosaico_product_contract_region_find(&contract, "content") ==
           &contract_regions[0]);
    assert(mosaico_product_contract_style_find(&contract, 0, "default") ==
           &contract_styles[0]);
    assert(mosaico_product_contract_style_at(&contract, 0, 0) ==
           &contract_styles[0]);
    assert(mosaico_product_contract_style_at(&contract, 0, 1) == NULL);

    contract.product_version = "2.0.0";
    assert(!mosaico_product_contract_validate(&contract, &product, &reason));
    assert(strstr(reason, "version") != NULL);
    contract.product_version = "1.0.0";
    contract.capabilities = MOSAICO_PRODUCT_CAP_MODAL;
    assert(!mosaico_product_contract_validate(&contract, &product, &reason));
    assert(strstr(reason, "capabilities") != NULL);
    contract.capabilities = 0;
    s_mode.styles = 2;
    assert(!mosaico_product_contract_validate(&contract, &product, &reason));
    assert(strstr(reason, "style count") != NULL);
    s_mode.styles = 1;

    puts("adapter and product validation PASS");
    return 0;
}
