#include "host.h"
#include "board_mcp_test.h"
#include "board_automation.h"
#include "board_rules.h"
#include "product_automation.h"
#include "esp_mcp_engine.h"
#include "mosaico_scheduler.h"
#include "cJSON.h"

static int64_t now;
static unsigned controls, reminders;
static mosaico_state_t state;
static esp_mcp_t *engine;
static size_t wire_bytes;
static bool expect_tool_error;
static rule_book_t saved_book;
static unsigned saves;
static enum {COMMIT, REFUSE, FAIL, DELAY} storage;

bool board_power_get_snapshot(board_power_snapshot_t *p) {(void)p; return false;}
bool mosaico_board_clock_snapshot(mosaico_board_clock_snapshot_t *p) {(void)p; return false;}
bool board_network_is_online(void) {return false;}
uint32_t mosaico_rt_now_ms(void) {return now / 1000;}
uint32_t mosaico_rt_timer_completions(void) {return 0;}
bool mosaico_rt_set_speaker_muted(bool v) {state.speaker_muted = v; return true;}
bool mosaico_rt_set_haptic_feedback(bool v) {state.haptic_feedback = v; return true;}
void mosaico_rt_set_ui_sounds(bool v) {(void)v;}
void mosaico_rt_haptic(int v) {(void)v;}
void mosaico_rt_toast(const char *v) {(void)v;}

int board_store_rules_restore(void *p, size_t cap, size_t *size)
{
    (void)p;
    assert(cap >= sizeof saved_book);
    *size = 0;
    return 0;
}
bool board_store_rules_save(const void *p, size_t size)
{
    assert(size <= sizeof saved_book);
    if (storage == REFUSE) return false;
    if (storage == FAIL) {
        board_automation_saved(false);
        return true;
    }
    ++saves;
    memcpy(&saved_book, p, size);
    if (storage != DELAY) board_automation_saved(true);
    return true;
}

int64_t esp_timer_get_time(void) {return now;}
void vTaskDelay(unsigned ticks) {now += 1000 * ticks; board_device_mcp_pump();}
const mosaico_state_t *mosaico_rt_state(void) {return &state;}
bool mosaico_board_get_battery_percent(int *p) {*p = 72; return true;}
bool mosaico_rt_set_brightness(uint8_t value) {++controls; state.bri = value; return true;}
bool mosaico_rt_set_volume(uint8_t value) {++controls; state.vol = value; return true;}
uint32_t mosaico_rt_schedule_submit(const mosaico_schedule_request_t *r)
{
    assert(r->operation == MOSAICO_SCHEDULE_ADD);
    return ++reminders;
}
bool mosaico_rt_schedule_poll(uint32_t token, mosaico_schedule_result_t *r)
{
    assert(token == reminders);
    memset(r, 0, sizeof *r);
    r->applied = true;
    strcpy(r->text, "ok");
    return true;
}
bool mosaico_rt_schedule_abandon(uint32_t token) {(void)token; abort();}

#define META "\"_meta\":{\"io.modelcontextprotocol/protocolVersion\":\"2026-07-28\"," \
             "\"io.modelcontextprotocol/clientCapabilities\":{}}"
#define ITEM(obj,name) cJSON_GetObjectItemCaseSensitive((obj),(name))
#define STRING(obj,name) cJSON_GetStringValue(ITEM((obj),(name)))

static cJSON *request(const char *method, const char *id, const char *params, bool error)
{
    char body[1500];
    int n = snprintf(body, sizeof body, "{\"jsonrpc\":\"2.0\",\"id\":%s,"
                     "\"method\":\"%s\",\"params\":{%s}}", id, method, params);
    assert(n > 0 && (size_t)n < sizeof body);
    uint8_t *output = NULL;
    uint16_t len = 0;
    esp_err_t rc = esp_mcp_handle_message(engine, (const uint8_t *)body, n, &output, &len);
    assert(output && len > 0);
    wire_bytes = strnlen((const char *)output, len);
    if (!strcmp(method, "tools/list")) assert(len <= CONFIG_MCP_TOOLLIST_MAX_SIZE + 1);
    cJSON *reply = cJSON_ParseWithLength((const char *)output, len);
    if (!reply || !!ITEM(reply, "error") != error || (!error && rc != ESP_OK))
        fprintf(stderr, "Unexpected reply to %s (%d): %.*s\n", method, rc, len, output);
    esp_mcp_free_response(engine, output);
    assert(reply && !!ITEM(reply, "error") == error && (error || rc == ESP_OK));
    assert(STRING(reply,"jsonrpc") && !strcmp(STRING(reply,"jsonrpc"),"2.0"));
    cJSON *wanted = cJSON_Parse(id);
    assert(wanted && cJSON_Compare(ITEM(reply,"id"), wanted, true));
    cJSON_Delete(wanted);
    cJSON *result = cJSON_DetachItemFromObjectCaseSensitive(reply, error ? "error" : "result");
    assert(result && (error || !!cJSON_IsTrue(ITEM(result, "isError")) == expect_tool_error));
    cJSON_Delete(reply);
    return result;
}

static size_t check_discovery(bool modern, unsigned expected)
{
    cJSON *d = request(modern ? "server/discover" : "initialize", "1", modern ? META : "", false);
    if (modern) {
        assert(ITEM(d,"ttlMs") && ITEM(d,"ttlMs")->valueint == 60000);
        assert(!strcmp(STRING(d,"cacheScope"),"private"));
        assert(cJSON_GetArraySize(ITEM(d,"supportedVersions")) == 2);
    } else {
        assert(STRING(d,"protocolVersion") && !strcmp(STRING(d,"protocolVersion"), "2024-11-05"));
    }
    cJSON_Delete(d);
    char next[128] = {0};
    char seen[20][80];
    size_t total = 0;
    unsigned count = 0, pages = 0;
    do {
        char params[512];
        snprintf(params, sizeof params, "%s%s%s", modern ? META : "", modern && next[0] ? "," : "", next);
        cJSON *result = request("tools/list", "1", params, false);
        assert(++pages <= expected && wire_bytes <= 8000);
        total += wire_bytes;
        if (modern) assert(ITEM(result,"ttlMs") && !strcmp(STRING(result,"resultType"),"complete"));
        const cJSON *item, *tools = ITEM(result, "tools");
        assert(cJSON_GetArraySize(tools) > 0);
        cJSON_ArrayForEach(item, tools) {
            const char *name = STRING(item, "name");
            assert(name && count < expected && count < 20 && strlen(name) < sizeof seen[0]);
            for (unsigned j = 0; j < count; ++j) assert(strcmp(name, seen[j]));
            strcpy(seen[count++], name);
            assert(cJSON_IsObject(ITEM(item, "inputSchema")));
        }
        const char *cursor = STRING(result, "nextCursor");
        if (cursor && cursor[0]) snprintf(next, sizeof next, "\"cursor\":\"%s\"", cursor);
        else next[0] = 0;
        cJSON_Delete(result);
    } while (next[0]);
    assert(count == expected);
    if (CONFIG_MCP_TOOLLIST_MAX_SIZE == 1800) assert(pages > 1);
    else assert(pages == 1 && total < 4096);
    printf("limit=%d %s tools=%u pages=%u bytes=%zu\n", CONFIG_MCP_TOOLLIST_MAX_SIZE,
           modern ? "modern" : "legacy", count, pages, total);
    return total;
}

static void check_calls(void)
{
    for (unsigned i = 0; i < 100; ++i) {
        char params[512], id[24];
        snprintf(id, sizeof id, "%u", 1000+i);
        snprintf(params, sizeof params, "%s\"name\":\"self.audio_speaker.set_volume\","
                 "\"arguments\":{\"volume\":%u}", i%2 ? META "," : "", i);
        cJSON_Delete(request("tools/call", id, params, false));
        cJSON_Delete(request("tools/call", id, params, true));
        assert(controls == i+1 && state.vol == i);
    }
    const char *schedule = META ",\"name\":\"self.reminder.schedule\","
            "\"arguments\":{\"text\":\"test\",\"delay_seconds\":5}";
    cJSON_Delete(request("tools/call", "\"reminder\"", schedule, false));
    cJSON_Delete(request("tools/call", "\"reminder\"", schedule, true));
    assert(reminders == 1);
    /* Releasing the last dialogue's replay history permits ID reuse. */
    assert(esp_mcp_clear_recent_request_ids(engine, "board-1") == ESP_OK);
    cJSON_Delete(request("tools/call", "\"reminder\"", schedule, false));
    assert(reminders == 2);
    cJSON_Delete(request("tools/call", "9007199254740991",
            META ",\"name\":\"self.screen.set_brightness\",\"arguments\":{\"brightness\":60}", false));
    assert(state.bri == 60 && controls == 101);
    cJSON_Delete(request("tools/call", "\"9007199254740991\"",
            "\"name\":\"self.get_device_status\",\"arguments\":{}", false));
    const char *bad[] = {"null", "true", "1.5", "0", "101", "\"60\"", "2147483648"};
    for (unsigned i=0; i<sizeof bad/sizeof *bad; ++i) {
        char params[512], id[20];
        snprintf(id, sizeof id, "%u", 5000+i);
        snprintf(params, sizeof params, META ",\"name\":\"self.screen.set_brightness\","
                 "\"arguments\":{\"brightness\":%s}", bad[i]);
        cJSON_Delete(request("tools/call", id, params, true));
        assert(controls == 101 && state.bri == 60);
    }
    cJSON_Delete(request("tools/list", "80", META ",\"cursor\":\"not-a-tool\"", true));
    cJSON_Delete(request("server/discover", "81", "", true));
    cJSON *error = request("server/discover", "82",
        "\"_meta\":{\"io.modelcontextprotocol/protocolVersion\":\"2099-01-01\","
        "\"io.modelcontextprotocol/clientCapabilities\":{}}", true);
    assert(ITEM(error,"code") && ITEM(error,"code")->valueint == -32022);
    cJSON_Delete(error);
}

static cJSON *rule_call(const char *method, const char *args, bool fail)
{
    static unsigned seq = 6000;
    char params[512], id[24];
    snprintf(id, sizeof id, "%u", ++seq);
    snprintf(params, sizeof params, "%s\"name\":\"self.automation.%s\",\"arguments\":{%s}",
             seq % 2 ? META "," : "", method, args);
    /* Legacy failures use JSON-RPC error. Modern clients see result.isError. */
    expect_tool_error = fail && seq % 2;
    cJSON *result = request("tools/call", id, params, fail && !expect_tool_error);
    if (fail) {
        if (!expect_tool_error) assert(STRING(result,"message"));
        expect_tool_error = false;
        cJSON_Delete(result);
        return NULL;
    }
    assert(wire_bytes < 1400);
    cJSON *part = cJSON_GetArrayItem(ITEM(result, "content"), 0);
    assert(STRING(part, "text") && strlen(STRING(part, "text")) < RULE_REPLY);
    cJSON *body = cJSON_Parse(STRING(part, "text"));
    assert(body);
    cJSON_Delete(result);
    return body;
}

static unsigned lamp_percent;

static bool queue_lamp(uint16_t value, void *context)
{
    assert(context == &lamp_percent && value <= 100);
    lamp_percent = value;
    return true;
}

static void check_product_automation(void)
{
    assert(!product_automation_init(queue_lamp, NULL));
    assert(!mosaico_board_automation_signal("desk.lamp"));
    assert(!mosaico_board_automation_signal("missing.key"));
    cJSON *body = rule_call("manage", "\"op\":\"catalog\",\"id\":1", false);
    cJSON *hooks = ITEM(body, "hooks");
    assert(cJSON_GetArraySize(hooks) == 2);
    assert(!strcmp(STRING(cJSON_GetArrayItem(hooks, 0), "when"), "desk.open"));
    assert(!strcmp(STRING(cJSON_GetArrayItem(hooks, 1), "then"), "desk.lamp"));
    assert(ITEM(cJSON_GetArrayItem(hooks, 1), "max")->valueint == 100);
    cJSON_Delete(body);
    cJSON_Delete(rule_call("manage", "\"op\":\"delete\",\"id\":2", false));
    rule_call("add", "\"when\":\"desk.open\",\"then\":\"desk.lamp=101\"", true);
    body = rule_call("add", "\"when\":\"desk.open\",\"then\":\"desk.lamp=60\"", false);
    assert(ITEM(body, "total")->valueint == RULE_CAPACITY);
    cJSON_Delete(body);
    now += 150000;
    board_automation_pump(false);
    assert(!lamp_percent && product_door_opened() && product_door_opened());
    now += 150000;
    board_automation_pump(false);
    assert(lamp_percent == 60);
    lamp_percent = 0;
    assert(product_door_opened());
    now += 150000;
    board_automation_pump(false);
    assert(!lamp_percent);
}

static void check_rules(void)
{
    const char *add = "\"when\":\"shake\",\"then\":\"brightness=45\"";
    const char *list = "\"op\":\"list\"";
    cJSON *body = rule_call("manage", "\"op\":\"catalog\"", false);
    assert(strstr(STRING(body, "when"), "battery_le") && strstr(STRING(body, "then"), "toast"));
    cJSON_Delete(body);
    rule_call("add", "\"when\":\"shake\",\"then\":\"brightness=9\"", true);
    rule_call("manage", "\"op\":\"delete\"", true);
    storage = REFUSE;
    rule_call("add", add, true);
    storage = FAIL;
    rule_call("add", add, true);
    body = rule_call("manage", list, false);
    assert(!ITEM(body, "total")->valueint && !saves);
    cJSON_Delete(body);
    storage = DELAY;
    rule_call("add", add, true);
    rule_call("manage", list, true);
    board_automation_saved(true);
    storage = COMMIT;
    body = rule_call("add", add, false);
    assert(ITEM(body,"id")->valueint == 1 && cJSON_IsTrue(ITEM(body,"exists")) && saves == 1);
    cJSON_Delete(body);
    unsigned before = controls;
    board_automation_pump(false);
    board_automation_sense(MOSAICO_SENSE_SHAKE);
    board_automation_sense(MOSAICO_SENSE_SHAKE);
    now += 150000;
    board_automation_pump(false);
    assert(controls == before + 1 && state.bri == 45);
    body = rule_call("manage", "\"op\":\"get\",\"id\":1", false);
    cJSON *row = cJSON_GetArrayItem(ITEM(body,"rules"), 0);
    assert(ITEM(row, "runs")->valueint == 1 && cJSON_IsTrue(ITEM(row, "last_ok")));
    cJSON_Delete(body);
    cJSON_Delete(rule_call("manage", "\"op\":\"pause\",\"id\":1", false));
    body = rule_call("add", add, false);
    assert(cJSON_IsFalse(ITEM(body,"enabled")) && saves == 2);
    cJSON_Delete(body);
    now += 3000000;
    board_automation_sense(MOSAICO_SENSE_SHAKE);
    board_automation_pump(false);
    assert(controls == before + 1);
    cJSON_Delete(rule_call("manage", "\"op\":\"resume\",\"id\":1", false));
    cJSON_Delete(rule_call("manage", "\"op\":\"delete\",\"id\":1", false));
    assert(saved_book.count == 0 && saved_book.last_id == 1);
    for (unsigned i = 0; i < RULE_CAPACITY; ++i) {
        char args[192];
        snprintf(args, sizeof args, "\"when\":\"every=%u\",\"then\":\"toast=一二三四五六七八九十一二三四五六\"", i+10);
        body = rule_call("add", args, false);
        assert(ITEM(body, "id")->valueint == (int)i+2);
        cJSON_Delete(body);
    }
    rule_call("add", add, true);
    unsigned cursor = 0, n = 0, pages = 0;
    size_t max_bytes = 0;
    do {
        char args[96];
        snprintf(args, sizeof args, "\"op\":\"list\",\"id\":%u", cursor);
        body = rule_call("manage", args, false);
        if (wire_bytes > max_bytes) max_bytes = wire_bytes;
        assert(ITEM(body,"total")->valueint == RULE_CAPACITY);
        assert(cJSON_GetArraySize(ITEM(body,"rules")) == RULE_PAGE);
        cJSON_ArrayForEach(row, ITEM(body,"rules")) {
            assert(ITEM(row,"id")->valueint == (int)++n + 1 && cJSON_IsTrue(ITEM(row,"enabled")));
        }
        cursor = ITEM(body,"next")->valueint;
        cJSON_Delete(body);
        assert(++pages <= RULE_CAPACITY / RULE_PAGE);
    } while (cursor);
    assert(n == RULE_CAPACITY && pages == 8 && saved_book.count == n);
    printf("%u rules, %u pages, max reply %zu bytes, NVS %zu bytes\n", n, pages, max_bytes, rules_bytes(&saved_book));
}

int main(void)
{
    assert(esp_mcp_create(&engine) == ESP_OK);
    assert(esp_mcp_set_xiaozhi_compatibility(engine, true) == ESP_OK);
    assert(board_device_mcp_register(engine) == ESP_OK);
    assert(board_schedule_mcp_register(engine) == ESP_OK);
    assert(esp_mcp_set_request_context(engine, "board-1", NULL, true) == ESP_OK);
    check_discovery(true, 12);
    check_discovery(false, 12);
    check_calls();
    assert(!product_door_opened());
    assert(product_automation_init(queue_lamp, &lamp_percent));
    assert(board_automation_init());
    assert(board_automation_register(engine) == ESP_OK);
    check_discovery(true, 14);
    check_discovery(false, 14);
    assert(board_camera_mcp_register(engine) == ESP_OK);
    size_t modern = check_discovery(true, 16), legacy = check_discovery(false, 16);
    check_rules();
    check_product_automation();
    assert(check_discovery(true, 16) == modern);
    assert(check_discovery(false, 16) == legacy);
    assert(board_search_mcp_register(engine) == ESP_OK);
    check_discovery(true, 17);
    check_discovery(false, 17);
    assert(esp_mcp_destroy(engine) == ESP_OK);
    /* Also check the registration order used by the full board profile. */
    assert(esp_mcp_create(&engine) == ESP_OK);
    assert(esp_mcp_set_xiaozhi_compatibility(engine, true) == ESP_OK);
    assert(esp_mcp_set_request_context(engine, "board-1", NULL, true) == ESP_OK);
    assert(board_device_mcp_register(engine) == ESP_OK);
    assert(board_schedule_mcp_register(engine) == ESP_OK);
    assert(board_search_mcp_register(engine) == ESP_OK);
    assert(board_camera_mcp_register(engine) == ESP_OK);
    assert(board_automation_register(engine) == ESP_OK);
    check_discovery(true, 17);
    check_discovery(false, 17);
    assert(esp_mcp_destroy(engine) == ESP_OK);
    const unsigned saved_controls = controls;
    const mosaico_state_t saved = state;
    board_mcp_test_start();
    assert(controls == saved_controls + 100);
    assert(saved.vol == state.vol && saved.bri == state.bri && saved.speaker_muted == state.speaker_muted);
}
