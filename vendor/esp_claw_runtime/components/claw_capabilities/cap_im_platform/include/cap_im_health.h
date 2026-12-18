/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

typedef enum { IM_WECHAT, IM_FEISHU, IM_QQ, IM_TELEGRAM, IM_COUNT } im_channel_t;
typedef enum {
    IM_STARTING, IM_CONNECTED, IM_AUTH_ERROR, IM_NETWORK_ERROR, IM_SERVICE_ERROR,
} im_health_t;

void cap_im_health_set(im_channel_t channel, im_health_t health);
im_health_t cap_im_health_get(im_channel_t channel);
