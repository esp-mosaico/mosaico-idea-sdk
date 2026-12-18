#pragma once

#include "app_config.h"
#include "cap_im_health.h"
#include "cap_im_wechat.h"
#include "cJSON.h"

esp_err_t claw_channel_store(im_channel_t channel, const app_config_t *config);
esp_err_t claw_channels_restore(app_config_t *config, unsigned *unavailable);

/* Call with a private snapshot. Only a validated snapshot may be persisted. */
int claw_channel_update(app_config_t *next, const cJSON *request,
                        const cap_im_wechat_qr_login_status_t *login);
bool claw_channel_snapshot(cJSON *out, const app_config_t *config,
                           unsigned pending, unsigned unavailable, const char *agent);
void claw_channels_preserve(app_config_t *next, const app_config_t *current);
int esp_claw_channel_request(const cJSON *request, cJSON *out);
