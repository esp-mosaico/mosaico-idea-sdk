/* Default system tools. Workers only post copied commands to the runtime. */
#include "mosaico_board_product.h"
#include "mosaico_scheduler.h"
#include "mosaico_board_mcp.h"
#include "esp_mcp_property.h"
#include "esp_mcp_tool.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>

esp_err_t mosaico_board_mcp_answer(esp_mcp_tool_result_t *result, bool ok, const char *text)
{
    esp_err_t err = esp_mcp_tool_result_add_text(result, text);
    return err == ESP_OK ? esp_mcp_tool_result_set_is_error(result, !ok) : err;
}

static esp_err_t request(esp_mcp_tool_result_t *result, const mosaico_schedule_request_t *command)
{
    uint32_t token = mosaico_rt_schedule_submit(command);
    if (!token) return mosaico_board_mcp_answer(result, false, "系统计时服务正忙或尚未就绪，请稍后重试。");
    const int64_t deadline = esp_timer_get_time() + 1000000;
    mosaico_schedule_result_t reply;
    const TickType_t poll = pdMS_TO_TICKS(5) ? pdMS_TO_TICKS(5) : 1;
    do {
        if (mosaico_rt_schedule_poll(token, &reply))
            return mosaico_board_mcp_answer(result, reply.applied, reply.text);
        vTaskDelay(poll);
    } while (esp_timer_get_time() < deadline);
    bool cancelled = mosaico_rt_schedule_abandon(token);
    return mosaico_board_mcp_answer(result, false, cancelled ? "服务响应超时，本次请求已取消，没有应用。" :
        "请求的执行结果暂时不明；请查询提醒列表或倒计时状态，不要直接重复创建。");
}

static esp_err_t schedule(const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    mosaico_schedule_request_t command = { .operation = MOSAICO_SCHEDULE_ADD, .count = 1 };
    mosaico_reminder_spec_t *spec = &command.entries[0];
    const char *text = esp_mcp_property_list_get_property_string(properties, "text");
    const char *at = esp_mcp_property_list_get_property_string(properties, "at");
    if (!text || !at || strlen(text) > MOSAICO_REMINDER_TEXT_BYTES || strlen(at) >= sizeof spec->at)
        return mosaico_board_mcp_answer(result, false, "内容最多120字节，时间格式为HH:MM或YYYY-MM-DD HH:MM。");
    memcpy(spec->text, text, strlen(text) + 1);
    memcpy(spec->at, at, strlen(at) + 1);
    spec->delay_seconds = esp_mcp_property_list_get_property_int(properties, "delay_seconds");
    spec->daily = esp_mcp_property_list_get_property_bool(properties, "daily");
    spec->execute = esp_mcp_property_list_get_property_bool(properties, "execute");
    return request(result, &command);
}

#define SIMPLE_CALLBACK(name, code) \
static esp_err_t name(const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result) \
{ (void)properties; const mosaico_schedule_request_t command = {.operation = code}; \
  return request(result, &command); }
SIMPLE_CALLBACK(list, MOSAICO_SCHEDULE_LIST)
SIMPLE_CALLBACK(due, MOSAICO_SCHEDULE_DUE)
SIMPLE_CALLBACK(pause_timer, MOSAICO_SCHEDULE_TIMER_PAUSE)
SIMPLE_CALLBACK(resume_timer, MOSAICO_SCHEDULE_TIMER_RESUME)
SIMPLE_CALLBACK(stop_timer, MOSAICO_SCHEDULE_TIMER_STOP)

static esp_err_t cancel(const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    const mosaico_schedule_request_t command = { .operation = MOSAICO_SCHEDULE_CANCEL,
        .id = (uint32_t)esp_mcp_property_list_get_property_int(properties, "id") };
    return request(result, &command);
}
static esp_err_t start_timer(const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    mosaico_schedule_request_t command = { .operation = MOSAICO_SCHEDULE_TIMER_START };
    const char *text = esp_mcp_property_list_get_property_string(properties, "text");
    if (!text || strlen(text) > MOSAICO_REMINDER_TEXT_BYTES)
        return mosaico_board_mcp_answer(result, false, "倒计时内容最多120字节。");
    command.duration_ms = (uint32_t)esp_mcp_property_list_get_property_int(properties, "seconds") * 1000u;
    memcpy(command.entries[0].text, text, strlen(text) + 1);
    return request(result, &command);
}

esp_err_t mosaico_board_mcp_add(struct esp_mcp_s *engine, const char *name, const char *description,
                     esp_mcp_tool_callback_ex_t callback, esp_mcp_property_t **properties, size_t count)
{
    esp_mcp_tool_t *tool = esp_mcp_tool_create_ex(name, NULL, description, callback);
    esp_err_t err = tool ? ESP_OK : ESP_ERR_NO_MEM;
    for (size_t i = 0; i < count; ++i) {
        if (err == ESP_OK) err = properties[i] ? esp_mcp_tool_add_property(tool, properties[i]) : ESP_ERR_NO_MEM;
        if (err != ESP_OK) {
            for (size_t j = i; j < count; ++j) if (properties[j]) esp_mcp_property_destroy(properties[j]);
            if (tool) esp_mcp_tool_destroy(tool);
            return err;
        }
    }
    if (err == ESP_OK) err = esp_mcp_add_tool(engine, tool);
    if (err != ESP_OK && tool) esp_mcp_tool_destroy(tool);
    return err;
}

esp_err_t board_schedule_mcp_register(struct esp_mcp_s *engine)
{
    esp_mcp_property_t *fields[] = {
        esp_mcp_property_create("text", ESP_MCP_PROPERTY_TYPE_STRING),
        esp_mcp_property_create_with_int_and_range("delay_seconds", 0, 0, 604800),
        esp_mcp_property_create_with_string("at", ""),
        esp_mcp_property_create_with_bool("daily", false),
        esp_mcp_property_create_with_bool("execute", false),
    };
    esp_err_t err = mosaico_board_mcp_add(engine, "self.reminder.schedule",
        "闹钟/提醒最多6条，逐条创建。周期联动用automation.add。text含设备和操作≤120字节。"
        "delay_seconds>0或本地at=HH:MM(下次,daily可重复)/YYYY-MM-DD HH:MM，二选一。"
        "默认播报，execute=true先执行。时间不明先查，勿用sleep_timer。", schedule, fields, 5);
    if (err != ESP_OK) return err;
    err = mosaico_board_mcp_add(engine, "self.reminder.list", "查本地时间、提醒ID和状态、倒计时。", list, NULL, 0);
    if (err != ESP_OK) return err;
    err = mosaico_board_mcp_add(engine, "self.reminder.get_due",
        "收到“播报到点提醒”或“执行到点任务”先查本工具再播报或执行，勿重建或复述旧任务。", due, NULL, 0);
    if (err != ESP_OK) return err;
    esp_mcp_property_t *id[] = {esp_mcp_property_create_with_range("id", 0, INT32_MAX)};
    err = mosaico_board_mcp_add(engine, "self.reminder.cancel", "取消提醒，用户明确取消全部才传id=0。", cancel, id, 1);
    if (err != ESP_OK) return err;
    esp_mcp_property_t *timer[] = {
        esp_mcp_property_create_with_range("seconds", 1, 604800),
        esp_mcp_property_create_with_string("text", "倒计时结束了"),
    };
    err = mosaico_board_mcp_add(engine, "self.timer.start",
        "启动或替换唯一倒计时，到点播报text。多项请逐条用self.reminder.schedule。", start_timer, timer, 2);
    if (err != ESP_OK) return err;
    err = mosaico_board_mcp_add(engine, "self.timer.pause", "暂停倒计时", pause_timer, NULL, 0);
    if (err != ESP_OK) return err;
    err = mosaico_board_mcp_add(engine, "self.timer.resume", "继续倒计时", resume_timer, NULL, 0);
    if (err != ESP_OK) return err;
    err = mosaico_board_mcp_add(engine, "self.timer.cancel", "取消倒计时", stop_timer, NULL, 0);
    if (err != ESP_OK) return err;
    return mosaico_board_mcp_add(engine, "self.timer.status", "查倒计时状态和剩余秒数", list, NULL, 0);
}
