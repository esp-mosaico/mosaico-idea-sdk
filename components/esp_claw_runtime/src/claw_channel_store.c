/* Keep a credential pair in one NVS entry. Legacy strings remain readable
 * until a successful change supersedes them. A cleared entry is a tombstone. */
#include "claw_channels.h"
#include "nvs.h"
#include <stddef.h>
#include <string.h>

#define MEMBER(field, key) { offsetof(app_config_t, field), sizeof(((app_config_t *)0)->field), key }
typedef struct {
    size_t offset, capacity;
    const char *legacy;
} member_t;

static const struct {
    const char *key;
    member_t fields[4];
} records[IM_COUNT] = {
    [IM_FEISHU] = {"im_feishu_v1", {MEMBER(feishu_app_id, "feishu_app_id"),
                                   MEMBER(feishu_app_secret, "feishu_secret")}},
    [IM_QQ] = {"im_qq_v1", {MEMBER(qq_app_id, "qq_app_id"), MEMBER(qq_app_secret, "qq_app_secret"),
                            MEMBER(qq_msg_type, "qq_msg_type")}},
    [IM_TELEGRAM] = {"im_telegram_v1", {MEMBER(tg_bot_token, "tg_bot_token")}},
    [IM_WECHAT] = {"im_wechat_v1", {MEMBER(wechat_account_id, "wechat_acct_id"),
                                   MEMBER(wechat_token, "wechat_token"),
                                   MEMBER(wechat_base_url, "wechat_base_url"),
                                   MEMBER(wechat_cdn_base_url, "wechat_cdn_url")}},
};
#undef MEMBER

esp_err_t claw_channel_store(im_channel_t channel, const app_config_t *config)
{
    if ((unsigned)channel >= IM_COUNT || !config) return ESP_ERR_INVALID_ARG;
    char data[4 * APP_CONFIG_STR_LEN];
    size_t size = 0;
    const member_t *fields = records[channel].fields;
    for (unsigned i = 0; i < 4 && fields[i].capacity; ++i) {
        const char *text = (const char *)config + fields[i].offset;
        const size_t length = strnlen(text, fields[i].capacity);
        if (length == fields[i].capacity || size + length + 1 > sizeof(data)) return ESP_ERR_INVALID_SIZE;
        memcpy(data + size, text, length + 1);
        size += length + 1;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open("claw_app", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, records[channel].key, data, size);
        if (err == ESP_OK) err = nvs_commit(h);
        if (err == ESP_OK) {
            /* Only discard stale copies once the whole replacement is durable. */
            for (unsigned i = 0; i < 4 && fields[i].capacity; ++i)
                (void)nvs_erase_key(h, fields[i].legacy);
            (void)nvs_commit(h);
        }
        nvs_close(h);
    }
    memset(data, 0, sizeof(data));
    return err;
}

static bool restore_record(app_config_t *config, const member_t *fields,
                           const char *data, size_t size)
{
    size_t offset = 0;
    for (unsigned i = 0; i < 4 && fields[i].capacity; ++i) {
        if (offset >= size) return false;
        const size_t length = strnlen(data + offset, size - offset);
        if (length >= fields[i].capacity || length >= size - offset) return false;
        memcpy((char *)config + fields[i].offset, data + offset, length + 1);
        offset += length + 1;
    }
    return offset == size;
}

esp_err_t claw_channels_restore(app_config_t *config, unsigned *unavailable)
{
    if (!config || !unavailable) return ESP_ERR_INVALID_ARG;
    *unavailable = 0;
    nvs_handle_t h;
    esp_err_t err = nvs_open("claw_app", NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    for (int channel = 0; channel < IM_COUNT; ++channel) {
        char data[4 * APP_CONFIG_STR_LEN];
        size_t size = sizeof(data);
        err = nvs_get_blob(h, records[channel].key, data, &size);
        if (err == ESP_ERR_NVS_NOT_FOUND) continue;
        const member_t *fields = records[channel].fields;
        if (err != ESP_OK || !restore_record(config, fields, data, size)) {
            /* Never mix a partial read with stale legacy credentials. */
            for (unsigned i = 0; i < 4 && fields[i].capacity; ++i)
                memset((char *)config + fields[i].offset, 0, fields[i].capacity);
            *unavailable |= 1U << channel;
        }
        memset(data, 0, sizeof(data));
    }
    nvs_close(h);
    return ESP_OK;
}
