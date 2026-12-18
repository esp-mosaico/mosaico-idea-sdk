#include "product_tools.h"
#include "mosaico_runtime.h"
#include <stdio.h>
#include <string.h>

typedef enum { FACE, RAIN, TIDES, ALBUM, MOTION, QUIET } operation_t;
typedef struct { operation_t op; int value; } command_t;
static const product_voice_hooks_t *hooks;

static bool apply(const void *data, size_t size, char *text, size_t capacity)
{
    command_t cmd;
    if (size != sizeof cmd) return false;
    memcpy(&cmd, data, size);
    bool ok = false;
    switch (cmd.op) {
    case FACE:
        ok = mosaico_rt_set_home_style((mosaico_rt_state()->style[0] + 1u) % hooks->home_styles);
        break;
    case RAIN:
        ok = hooks->queue_rain(cmd.value);
        break;
    case TIDES:
        if (hooks->cached_tides(text, capacity)) return true;
        break;
    case ALBUM:
        if (hooks->request_album_confirmation()) {
            snprintf(text, capacity, "请在设备上确认拍摄并保存。");
            return true;
        }
        break;
    case MOTION: {
        mosaico_board_motion_snapshot_t motion;
        if (mosaico_board_motion_snapshot(&motion) && motion.valid) {
            snprintf(text, capacity, "加速度 X %.2f g, Y %.2f g, Z %.2f g",
                     motion.acceleration_x_g, motion.acceleration_y_g, motion.acceleration_z_g);
            return true;
        }
        break;
    }
    case QUIET:
        ok = mosaico_rt_set_haptic_feedback(true);
        if (ok) mosaico_rt_set_ui_sounds(false);
        break;
    }
    snprintf(text, capacity, "%s", ok ? "已接受请求。" : "当前不可用。");
    return ok;
}

static esp_err_t rain(const esp_mcp_property_list_t *p, esp_mcp_tool_result_t *r)
{
    command_t cmd = {RAIN, esp_mcp_property_list_get_property_int(p, "minutes")};
    if (cmd.value < 1 || cmd.value > 180) return mosaico_board_mcp_answer(r, false, "时长范围为 1 至 180 分钟。");
    return mosaico_board_mcp_dispatch(r, apply, &cmd, sizeof cmd);
}

#define SIMPLE(name, op) \
static esp_err_t name(const esp_mcp_property_list_t *p, esp_mcp_tool_result_t *r) \
{ (void)p; const command_t cmd = {op, 0}; return mosaico_board_mcp_dispatch(r, apply, &cmd, sizeof cmd); }
SIMPLE(face, FACE)
SIMPLE(tides, TIDES)
SIMPLE(album, ALBUM)
SIMPLE(motion, MOTION)
SIMPLE(quiet, QUIET)

esp_err_t product_register_voice_tools(struct esp_mcp_s *engine, void *user_context)
{
    if (!engine || !user_context) return ESP_ERR_INVALID_ARG;
    hooks = user_context;
    const struct {
        bool available;
        const char *name, *description;
        esp_mcp_tool_callback_ex_t callback;
    } tools[] = {
        {hooks->home_styles > 1, "self.clock.next_face", "切换到下一个表盘。", face},
        {hooks->cached_tides != NULL, "self.tide.today", "读取今日缓存的潮汐时间。", tides},
        {hooks->request_album_confirmation != NULL, "self.album.request_photo", "请求拍照存入相册，需在设备上确认。", album},
        {hooks->motion, "self.sensor.pose", "读取三轴加速度，判断静止设备姿态。", motion},
        {hooks->settings, "self.settings.quiet", "关闭提示音并开启震动。", quiet},
    };
    for (size_t i = 0; i < sizeof tools / sizeof *tools; ++i) {
        if (!tools[i].available) continue;
        esp_err_t err = mosaico_board_mcp_add(engine, tools[i].name, tools[i].description, tools[i].callback, NULL, 0);
        if (err != ESP_OK) return err;
    }
    if (!hooks->queue_rain) return ESP_OK;
    esp_mcp_property_t *duration = esp_mcp_property_create_with_int_and_range("minutes", 30, 1, 180);
    return mosaico_board_mcp_add(engine, "self.sleep.rain", "播放雨声，指定分钟后停止。", rain, &duration, 1);
}
