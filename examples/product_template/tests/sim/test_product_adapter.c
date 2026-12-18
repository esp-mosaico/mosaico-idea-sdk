/* Exercise the actual template adapter and generated contract on the host. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "product_content_adapter.h"
#include "mosaico_product_contract.h"
#include "mosaico_product_manifest.h"
#include "mosaico_runtime.h"

static mosaico_state_t s_state;
static const char *s_toast;
static unsigned s_cues;
static unsigned s_saves;

bool mosaico_board_product_state_save(void)
{
    ++s_saves;
    const mosaico_board_product_state_t *state = product_state_descriptor_get();
    assert(state->validate(state->data, state->size, state->user_context));
    return true;
}

const mosaico_state_t *mosaico_rt_state(void)
{
    return &s_state;
}

void mosaico_rt_toast(const char *text)
{
    s_toast = text;
}

void mosaico_rt_ui_cue(mosaico_ui_cue_t cue)
{
    assert(cue == MOSAICO_UI_CUE_KEY);
    ++s_cues;
}

static void key_edge(const mosaico_product_descriptor_t *product, bool pressed)
{
    const mosaico_product_activity_payload_t activity = {
        .x = 1,
        .source = MOSAICO_PRODUCT_ACTIVITY_KEY,
        .pressed = pressed,
    };
    mosaico_product_event_t event = {
        .type = MOSAICO_PRODUCT_EVENT_ACTIVITY,
        .timestamp_ms = pressed ? 100u : 150u,
        .payload_size = sizeof(activity),
    };
    memcpy(event.payload, &activity, sizeof(activity));
    product->ops->on_event(product->context, &event);
}

int main(void)
{
    const mosaico_product_descriptor_t *product = product_descriptor_get();
    const mosaico_product_contract_t *contract = &mosaico_product_manifest_contract;
    const char *reason = NULL;
    assert(mosaico_product_validate(product, &reason));
    assert(mosaico_product_contract_validate(contract, product, &reason));
    /* ABI v3 compiles exactly the manifest mode count into the Home flow. */
    assert(contract->mode_count == 1u);
    assert(product->legacy_ui->mode_count == 1u);

    key_edge(product, true);
    key_edge(product, false);
    assert(s_cues == 0u && s_toast == NULL);
    product->ops->on_start(product->context);
    for (unsigned language = 0; language < 2u; ++language) {
        for (uint8_t mode = 0; mode < contract->mode_count; ++mode) {
            mosaico_ctx_t context = {.mode = mode, .lang_en = language != 0u};
            product->legacy_ui->content_update(&context);
            assert(product->ops->on_tap(product->context, &context, 240, 240));
            const mosaico_product_contract_style_t *style =
                mosaico_product_contract_style_at(contract, mode, 0);
            assert(style != NULL);
            assert(strcmp(s_toast, language ? style->en : style->zh) == 0);
        }
        key_edge(product, true);
        key_edge(product, false);
        assert(strcmp(s_toast, language ? contract->product_name_en
                                       : contract->product_name_zh) == 0);
    }
    const mosaico_board_product_state_t *saved = product_board_config_get()->product_state;
    assert(saved != NULL && saved->schema_version == 1u && saved->size == 4u);
    assert(s_saves == 2u);
    uint8_t persisted[4] = {1u, 0u, 0u, 0u};
    assert(saved->validate(persisted, sizeof(persisted), NULL));
    persisted[0] = 2u;
    assert(!saved->validate(persisted, sizeof(persisted), NULL));
    persisted[0] = 1u;
    product->ops->on_stop(product->context);
    memcpy(saved->data, persisted, sizeof(persisted));
    product->ops->on_start(product->context);
    mosaico_ctx_t restored_context = {0};
    assert(product->ops->on_tap(product->context, &restored_context, 240, 300));
    /* Restored 1 must toggle to 0; start must not reset the persisted blob. */
    assert(((uint8_t *)saved->data)[0] == 0u && s_saves == 3u);
    assert(s_cues == 2u);
    product->ops->on_stop(product->context);
    key_edge(product, true);
    key_edge(product, false);
    assert(s_cues == 2u);
    product->ops->on_start(product->context);
    key_edge(product, true);
    key_edge(product, false);
    assert(s_cues == 3u);
    product->ops->on_stop(product->context);

    mosaico_content_adapter_t drifted = *product->legacy_ui;
    drifted.mode_count = 2u;
    mosaico_product_descriptor_t invalid = *product;
    invalid.legacy_ui = &drifted;
    assert(!mosaico_product_contract_validate(contract, &invalid, &reason));
    assert(reason != NULL);
    puts("Product adapter: one scene mode, localized taps, key lifecycle and manifest drift passed");
    return 0;
}
