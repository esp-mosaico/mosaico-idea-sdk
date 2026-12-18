/* Per-channel mutations never route through the Wi-Fi or LLM configuration APIs. */
#include "claw_channels.h"

#include <string.h>

static const char *const names[IM_COUNT] = {
    [IM_WECHAT] = "wechat", [IM_FEISHU] = "feishu",
    [IM_QQ] = "qq", [IM_TELEGRAM] = "telegram",
};

static const char *field(const cJSON *request, const char *name)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, name));
    return value ? value : "";
}

static bool credential(const char *s, size_t limit)
{
    return *s && strlen(s) < limit && !strpbrk(s, " \r\n\t") && strcmp(s, "********");
}

void claw_channels_preserve(app_config_t *next, const app_config_t *current)
{
#define KEEP(member) memcpy(next->member, current->member, sizeof(next->member))
    KEEP(feishu_app_id);
    KEEP(feishu_app_secret);
    KEEP(qq_app_id);
    KEEP(qq_app_secret);
    KEEP(qq_msg_type);
    KEEP(tg_bot_token);
    KEEP(wechat_token);
    KEEP(wechat_account_id);
    KEEP(wechat_base_url);
    KEEP(wechat_cdn_base_url);
#undef KEEP
}

int claw_channel_update(app_config_t *next, const cJSON *request,
                        const cap_im_wechat_qr_login_status_t *login)
{
    const char *channel = field(request, "channel");
    const char *action = field(request, "action");
    const bool clear = !strcmp(action, "unbind");
    if (!clear && strcmp(action, "save")) return -1;
    const char *id = clear ? "" : field(request, "id");
    const char *secret = clear ? "" : field(request, "secret");
    if (!strcmp(channel, names[IM_FEISHU])) {
        if (!clear && (!credential(id, sizeof(next->feishu_app_id)) ||
                       !credential(secret, 256))) return -1;
        strlcpy(next->feishu_app_id, id, sizeof(next->feishu_app_id));
        strlcpy(next->feishu_app_secret, secret, sizeof(next->feishu_app_secret));
        return IM_FEISHU;
    }
    if (!strcmp(channel, names[IM_QQ])) {
        const char *type = field(request, "type");
        if (!clear && (!credential(id, sizeof(next->qq_app_id)) || !credential(secret, 128) ||
                       (*type && strcmp(type, "0") && strcmp(type, "2")))) return -1;
        strlcpy(next->qq_app_id, id, sizeof(next->qq_app_id));
        strlcpy(next->qq_app_secret, secret, sizeof(next->qq_app_secret));
        if (!clear && *type) strlcpy(next->qq_msg_type, type, sizeof(next->qq_msg_type));
        return IM_QQ;
    }
    if (!strcmp(channel, names[IM_TELEGRAM])) {
        if (!clear && (!credential(secret, 192) || !strchr(secret, ':'))) return -1;
        strlcpy(next->tg_bot_token, secret, sizeof(next->tg_bot_token));
        return IM_TELEGRAM;
    }
    if (!strcmp(channel, names[IM_WECHAT])) {
        const char *session = field(request, "session_key");
        if (!clear && (!login || !login->completed || !*session || strcmp(session, login->session_key) ||
            !credential(login->account_id, sizeof(next->wechat_account_id)) ||
            !credential(login->token, sizeof(next->wechat_token)) ||
            strncmp(login->base_url, "https://", 8))) return -1;
        strlcpy(next->wechat_token, clear ? "" : login->token, sizeof(next->wechat_token));
        strlcpy(next->wechat_account_id, clear ? "" : login->account_id, sizeof(next->wechat_account_id));
        strlcpy(next->wechat_base_url, clear ? "" : login->base_url, sizeof(next->wechat_base_url));
        if (!next->wechat_cdn_base_url[0])
            strlcpy(next->wechat_cdn_base_url, "https://novac2c.cdn.weixin.qq.com/c2c",
                    sizeof(next->wechat_cdn_base_url));
        return IM_WECHAT;
    }
    return -1;
}

static const char *channel_state(im_channel_t channel)
{
    switch (cap_im_health_get(channel)) {
    case IM_CONNECTED: return "connected";
    case IM_NETWORK_ERROR: return "network_error";
    case IM_AUTH_ERROR: return "auth_error";
    case IM_SERVICE_ERROR: return "service_error";
    default: return "starting";
    }
}

bool claw_channel_snapshot(cJSON *out, const app_config_t *config,
                           unsigned pending, unsigned unavailable, const char *agent)
{
    const char *ids[IM_COUNT] = {config->wechat_account_id, config->feishu_app_id, config->qq_app_id, ""};
    const bool configured[IM_COUNT] = {
        config->wechat_token[0] && config->wechat_base_url[0],
        config->feishu_app_id[0] && config->feishu_app_secret[0],
        config->qq_app_id[0] && config->qq_app_secret[0],
        config->tg_bot_token[0],
    };
    cJSON *channels = cJSON_AddObjectToObject(out, "channels");
    if (!channels || !cJSON_AddStringToObject(out, "agent", agent) ||
        !cJSON_AddBoolToObject(out, "restart_required", pending != 0)) return false;
    bool running = !strcmp(agent, "running") || !strcmp(agent, "webim_error");
    for (int i = 0; i < IM_COUNT; ++i) {
        const char *state = (pending & (1U << i)) ? "restart_required" :
            (unavailable & (1U << i)) ? "storage_error" :
            !configured[i] ? "unconfigured" : !running ? "inactive" : channel_state(i);
        cJSON *row = cJSON_AddObjectToObject(channels, names[i]);
        if (!row || !cJSON_AddBoolToObject(row, "configured", configured[i]) ||
            !cJSON_AddStringToObject(row, "id", ids[i]) ||
            !cJSON_AddStringToObject(row, "state", state)) return false;
        if (i == IM_QQ && !cJSON_AddStringToObject(row, "type", config->qq_msg_type)) return false;
    }
    return true;
}
