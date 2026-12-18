#!/usr/bin/env python3
"""Exercise the vendored argument router and property implementation on the host."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from source_text import definition_in

ROOT = Path(__file__).resolve().parents[1]
SDK = ROOT / "vendor/espressif__mcp-c-sdk"


class ToolArguments(unittest.TestCase):
    def test_defaulted_arguments_and_invalid_inputs(self):
        source = (SDK / "src/esp_mcp_engine.c").read_text()
        code = "\n".join(definition_in(source, name) for name in (
            "esp_mcp_tool_args_cb", "esp_mcp_do_tool_call"))
        with tempfile.TemporaryDirectory(prefix="mosaico-mcp-args-") as directory:
            tmp = Path(directory)
            (tmp / "freertos").mkdir()
            (tmp / "esp_err.h").write_text("""#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_NOT_FOUND 0x105
""")
            (tmp / "esp_log.h").write_text("""#pragma once
#define ESP_LOGE(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGI(tag, ...) ((void)(tag))
""")
            (tmp / "esp_check.h").write_text("""#pragma once
#include "esp_log.h"
#define ESP_RETURN_ON_FALSE(a, err, tag, ...) do { (void)(tag); if (!(a)) return (err); } while (0)
""")
            (tmp / "freertos/FreeRTOS.h").write_text("""#pragma once
#include <stdlib.h>
#define pdTRUE 1
#define portMAX_DELAY 0xffffffffu
#define CONFIG_MCP_RESOURCE_SUBSCRIPTIONS_MAX 8
""")
            (tmp / "freertos/semphr.h").write_text("""#pragma once
#include "FreeRTOS.h"
typedef void *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { return malloc(1); }
static inline int xSemaphoreTake(SemaphoreHandle_t p, unsigned t) { (void)t; return p != NULL; }
static inline int xSemaphoreGive(SemaphoreHandle_t p) { return p != NULL; }
static inline void vSemaphoreDelete(SemaphoreHandle_t p) { free(p); }
""")
            harness = r'''
#include <assert.h>
#include <math.h>
#include <limits.h>
#define MCP_PROTO_MODERN "2026-07-28"
#define esp_mcp_reply_error_ex(...) abort()
#define esp_mcp_reply_internal_error_with_method(...) abort()
#define esp_mcp_xiaozhi_wrap_legacy_images(...) (abort(), ESP_OK)
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <cJSON.h>
#include "esp_check.h"
#include "esp_mcp_engine.h"
#include "esp_mcp_item.h"
#include "esp_mcp_property_priv.h"
#include "esp_mcp_tool_priv.h"
#include "esp_mcp_error.h"
static const char *TAG = "test";
static esp_mcp_tool_t tool;
static int callback_count, reply_count;
static bool expected_execute;
static int expected_delay;
static const char *expected_at;
static const esp_mcp_property_t *lookup(const esp_mcp_property_list_t *list, const char *name)
{
    esp_mcp_property_item_t *item;
    SLIST_FOREACH(item,&list->properties,next)
        if (!strcmp(item->property->name,name)) return item->property;
    assert(0);return NULL;
}
esp_mcp_tool_t *esp_mcp_tool_list_find_tool(const esp_mcp_tool_list_t *list, const char *name)
{ (void)list; return !strcmp(name,"reminder") ? &tool : NULL; }
char *esp_mcp_tool_call_with_context(const esp_mcp_tool_t *t, const esp_mcp_property_list_t *p,
                                     const esp_mcp_request_context_t *ctx)
{
    assert(ctx);
    (void)t; callback_count++;
    assert(esp_mcp_property_list_get_property_bool(p,"execute") == expected_execute);
    assert(esp_mcp_property_list_get_property_int(p,"delay_seconds") == expected_delay);
    assert(!strcmp(esp_mcp_property_list_get_property_string(p,"at"),expected_at));
    assert(lookup(p,"gain")->default_value.float_value == 0.5f);
    assert(!strcmp(lookup(p,"items")->default_value.string_value,"[]"));
    assert(!strcmp(lookup(p,"metadata")->default_value.string_value,"{}"));
    assert(lookup(p,"at")->default_value.string_value !=
           lookup(tool.properties,"at")->default_value.string_value);
    return strdup("{}");
}
static esp_err_t esp_mcp_reply_result(esp_mcp_t *m, const cJSON *id, const char *s)
{ (void)m; (void)id; (void)s; reply_count++; return ESP_OK; }
static esp_err_t esp_mcp_reply_invalid_params(esp_mcp_t *m, const cJSON *i,
        const char *a, const char *b, const char *c)
{ (void)m;(void)i;(void)a;(void)b;(void)c;return ESP_ERR_INVALID_ARG; }
static esp_err_t esp_mcp_reply_not_found(esp_mcp_t *m, const cJSON *i,
        const char *a, const char *b, const char *c, const char *d)
{ (void)m;(void)i;(void)a;(void)b;(void)c;(void)d;return ESP_ERR_NOT_FOUND; }
static esp_err_t esp_mcp_reply_error_with_method_reason(esp_mcp_t *m, int code,
        const char *a, const cJSON *i, const char *b, const char *c)
{ (void)m;(void)code;(void)a;(void)i;(void)b;(void)c;assert(0);return ESP_FAIL; }
''' + code + r'''
static void call(esp_mcp_t *engine, const char *json, bool valid)
{
    cJSON *args = json ? cJSON_Parse(json) : NULL;
    for (int mode = 0; mode < 3; mode++) {
        engine->xiaozhi_compatibility = mode > 0;
        engine->request_modern = mode == 2;
        int before = callback_count;
        esp_err_t err = esp_mcp_do_tool_call(engine,NULL,"reminder",args,4096);
        assert(err == (valid ? ESP_OK : ESP_ERR_INVALID_ARG));
        assert(callback_count == before + valid);
    }
    cJSON_Delete(args);
}
int main(void)
{
    esp_mcp_t engine = {0};
    tool.properties = esp_mcp_property_list_create();
    assert(tool.properties);
    assert(!esp_mcp_property_list_add_property(tool.properties,
        esp_mcp_property_create_with_bool("execute",false)));
    assert(!esp_mcp_property_list_add_property(tool.properties,
        esp_mcp_property_create_with_int_and_range("delay_seconds",0,0,604800)));
    assert(!esp_mcp_property_list_add_property(tool.properties,
        esp_mcp_property_create_with_string("at","")));
    assert(!esp_mcp_property_list_add_property(tool.properties,
        esp_mcp_property_create_with_float("gain",0.5f)));
    assert(!esp_mcp_property_list_add_property(tool.properties,
        esp_mcp_property_create_with_array("items","[]")));
    assert(!esp_mcp_property_list_add_property(tool.properties,
        esp_mcp_property_create_with_object("metadata","{}")));
    expected_at = "";
    call(&engine,"{}",true);
    call(&engine,NULL,true);
    expected_delay = 15;
    call(&engine,"{\"delay_seconds\":15}",true);
    expected_execute = true; expected_at = "07:00"; expected_delay = 0;
    call(&engine,"{\"execute\":true,\"at\":\"07:00\"}",true);
    call(&engine,"{\"execute\":null}",false);
    call(&engine,"{\"execute\":\"false\"}",false);
    call(&engine,"{\"delay_seconds\":1.5}",false);
    call(&engine,"{\"delay_seconds\":1e30}",false);
    call(&engine,"{\"delay_seconds\":-1}",false);
    call(&engine,"{\"delay_seconds\":604801}",false);
    call(&engine,"{\"at\":true}",false);
    assert(!esp_mcp_property_list_add_property(tool.properties,
        esp_mcp_property_create("text",ESP_MCP_PROPERTY_TYPE_STRING)));
    call(&engine,"{}",false);
    call(&engine,NULL,false);
    expected_execute = false; expected_at = ""; expected_delay = 15;
    call(&engine,"{\"text\":\"喝水\",\"delay_seconds\":15}",true);
    assert(callback_count == 15 && reply_count == 15);
    esp_mcp_property_list_destroy(tool.properties);
    puts("MCP arguments: omitted defaults, absent arguments, required fields, explicit values, null/type/range/fraction/overflow PASS");
}
'''
            (tmp / "test.c").write_text(harness)
            cjson = ROOT / "managed_components/espressif__cjson/cJSON"
            command = [shutil.which("cc") or "cc", "-std=gnu11", "-Wall", "-Wextra",
                       "-Wno-unused-parameter", "-Wno-unused-variable",
                       "-I" + str(tmp), "-I" + str(cjson), "-I" + str(SDK / "include"),
                       "-I" + str(SDK / "src/priv_include"), str(tmp / "test.c"),
                       str(SDK / "src/esp_mcp_property.c"), str(cjson / "cJSON.c"),
                       "-o", str(tmp / "test")]
            compiled = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(compiled.returncode, 0, compiled.stderr[-4000:])
            subprocess.run([str(tmp / "test")], check=True)


if __name__ == "__main__":
    unittest.main()
