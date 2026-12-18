#!/usr/bin/env python3
"""Compile default board MCP registration/callbacks against checked seams."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from source_text import definition_in

ROOT = Path(__file__).resolve().parents[1]

FAKE = r'''
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define CONFIG_MOSAICO_SYSTEM_SCHEDULER 1
typedef unsigned TickType_t;
#define pdMS_TO_TICKS(n) (n)
void vTaskDelay(TickType_t ticks);
int64_t esp_timer_get_time(void);
enum { ESP_MCP_PROPERTY_TYPE_STRING, ESP_MCP_PROPERTY_TYPE_INT, ESP_MCP_PROPERTY_TYPE_BOOL };
typedef struct property {char name[32]; char *string; int value, type; bool required;} esp_mcp_property_t;
typedef struct {esp_mcp_property_t *items[8]; unsigned count;} esp_mcp_property_list_t;
typedef struct {char text[2048]; bool error;} esp_mcp_tool_result_t;
typedef esp_err_t (*esp_mcp_tool_callback_ex_t)(const esp_mcp_property_list_t *, esp_mcp_tool_result_t *);
typedef struct {char name[64]; esp_mcp_property_list_t properties; esp_mcp_tool_callback_ex_t callback;} esp_mcp_tool_t;
struct esp_mcp_s {esp_mcp_tool_t *tools[16]; unsigned count;};
typedef struct {esp_err_t (*register_tools)(struct esp_mcp_s *, void *); void *user_context;} mosaico_board_mcp_config_t;
esp_err_t board_schedule_mcp_register(struct esp_mcp_s *);
esp_err_t board_device_mcp_register(struct esp_mcp_s *);
void board_device_mcp_pump(void);
typedef struct { unsigned char vol, bri; bool speaker_muted; } mosaico_state_t;
const mosaico_state_t *mosaico_rt_state(void);
bool mosaico_board_get_battery_percent(int *);
bool mosaico_rt_set_brightness(uint8_t);
bool mosaico_rt_set_volume(uint8_t);
#define EXPECTED_COUNT (9 + CONFIG_MOSAICO_DEVICE_MCP*3)
esp_mcp_property_t *esp_mcp_property_create(const char *, int);
esp_mcp_property_t *esp_mcp_property_create_with_range(const char *, int, int);
esp_mcp_property_t *esp_mcp_property_create_with_int_and_range(const char *, int, int, int);
esp_mcp_property_t *esp_mcp_property_create_with_string(const char *, const char *);
esp_mcp_property_t *esp_mcp_property_create_with_bool(const char *, bool);
void esp_mcp_property_destroy(esp_mcp_property_t *);
const char *esp_mcp_property_list_get_property_string(const esp_mcp_property_list_t *, const char *);
int esp_mcp_property_list_get_property_int(const esp_mcp_property_list_t *, const char *);
bool esp_mcp_property_list_get_property_bool(const esp_mcp_property_list_t *, const char *);
esp_mcp_tool_t *esp_mcp_tool_create_ex(const char *, const char *, const char *, esp_mcp_tool_callback_ex_t);
esp_err_t esp_mcp_tool_add_property(esp_mcp_tool_t *, esp_mcp_property_t *);
esp_err_t esp_mcp_add_tool(struct esp_mcp_s *, esp_mcp_tool_t *);
void esp_mcp_tool_destroy(esp_mcp_tool_t *);
esp_err_t esp_mcp_tool_result_add_text(esp_mcp_tool_result_t *, const char *);
esp_err_t esp_mcp_tool_result_set_is_error(esp_mcp_tool_result_t *, bool);
'''

HARNESS = r'''
#include "fake.h"
#include "mosaico_scheduler.h"
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
static int allocations, fail_after = -1, calls;
static bool timeout, cancelled = true;
static int64_t now;
static mosaico_schedule_request_t posted;
static void *allocate(size_t size) {
    if (fail_after >= 0 && calls++ >= fail_after) return NULL;
    void *p = calloc(1, size); if (p) allocations++; return p;
}
esp_mcp_property_t *esp_mcp_property_create(const char *name, int type) {
    esp_mcp_property_t *p = allocate(sizeof *p);
    if (p) {snprintf(p->name,sizeof p->name,"%s",name);p->type=type;p->required=true;} return p;
}
esp_mcp_property_t *esp_mcp_property_create_with_range(const char *n,int a,int b)
{(void)a;(void)b;return esp_mcp_property_create(n,ESP_MCP_PROPERTY_TYPE_INT);}
esp_mcp_property_t *esp_mcp_property_create_with_int_and_range(const char *n,int d,int a,int b)
{esp_mcp_property_t *p=esp_mcp_property_create_with_range(n,a,b);if(p){p->value=d;p->required=false;}return p;}
esp_mcp_property_t *esp_mcp_property_create_with_string(const char *n,const char *s)
{esp_mcp_property_t *p=esp_mcp_property_create(n,ESP_MCP_PROPERTY_TYPE_STRING);if(p){p->string=strdup(s);p->required=false;}return p;}
esp_mcp_property_t *esp_mcp_property_create_with_bool(const char *n,bool b)
{esp_mcp_property_t *p=esp_mcp_property_create(n,ESP_MCP_PROPERTY_TYPE_BOOL);if(p){p->value=b;p->required=false;}return p;}
void esp_mcp_property_destroy(esp_mcp_property_t *p) {if(p){free(p->string);free(p);allocations--;}}
static esp_mcp_property_t *property(const esp_mcp_property_list_t *p,const char *n)
{for(unsigned i=0;i<p->count;i++)if(!strcmp(p->items[i]->name,n))return p->items[i];return NULL;}
const char *esp_mcp_property_list_get_property_string(const esp_mcp_property_list_t *p,const char *n)
{esp_mcp_property_t *v=property(p,n);return v?v->string:NULL;}
int esp_mcp_property_list_get_property_int(const esp_mcp_property_list_t *p,const char *n)
{esp_mcp_property_t *v=property(p,n);return v?v->value:0;}
bool esp_mcp_property_list_get_property_bool(const esp_mcp_property_list_t *p,const char *n)
{return esp_mcp_property_list_get_property_int(p,n)!=0;}
esp_mcp_tool_t *esp_mcp_tool_create_ex(const char *n,const char *title,const char *desc,esp_mcp_tool_callback_ex_t cb)
{(void)title;assert(desc&&*desc);esp_mcp_tool_t *p=allocate(sizeof *p);if(p){snprintf(p->name,sizeof p->name,"%s",n);p->callback=cb;}return p;}
esp_err_t esp_mcp_tool_add_property(esp_mcp_tool_t *t,esp_mcp_property_t *p)
{assert(t->properties.count<8);t->properties.items[t->properties.count++]=p;return ESP_OK;}
esp_err_t esp_mcp_add_tool(struct esp_mcp_s *e,esp_mcp_tool_t *t)
{for(unsigned i=0;i<e->count;i++)assert(strcmp(e->tools[i]->name,t->name));assert(e->count<16);e->tools[e->count++]=t;return ESP_OK;}
void esp_mcp_tool_destroy(esp_mcp_tool_t *t)
{if(t){for(unsigned i=0;i<t->properties.count;i++)esp_mcp_property_destroy(t->properties.items[i]);free(t);allocations--;}}
esp_err_t esp_mcp_tool_result_add_text(esp_mcp_tool_result_t *r,const char *t)
{snprintf(r->text,sizeof r->text,"%s",t);return ESP_OK;}
esp_err_t esp_mcp_tool_result_set_is_error(esp_mcp_tool_result_t *r,bool b) {r->error=b;return ESP_OK;}
static mosaico_state_t state;
static int applied;
const mosaico_state_t *mosaico_rt_state(void) {return &state;}
bool mosaico_board_get_battery_percent(int *p) {*p=72;return true;}
bool mosaico_rt_set_brightness(uint8_t v) {state.bri=v;applied++;return true;}
bool mosaico_rt_set_volume(uint8_t v) {state.vol=v;state.speaker_muted=!v;applied++;return true;}
void vTaskDelay(TickType_t ticks) {now+=(int64_t)ticks*1000;if(!timeout)board_device_mcp_pump();}
int64_t esp_timer_get_time(void) {return now;}
uint32_t mosaico_rt_schedule_submit(const mosaico_schedule_request_t *r) {posted=*r;return 1;}
bool mosaico_rt_schedule_poll(uint32_t token,mosaico_schedule_result_t *r)
{assert(token==1);if(timeout)return false;memset(r,0,sizeof *r);r->applied=true;strcpy(r->text,"applied");return true;}
bool mosaico_rt_schedule_abandon(uint32_t token) {assert(token==1);return cancelled;}
static void destroy(struct esp_mcp_s *e) {for(unsigned i=0;i<e->count;i++)esp_mcp_tool_destroy(e->tools[i]);memset(e,0,sizeof *e);assert(!allocations);}
static esp_mcp_tool_t *tool(struct esp_mcp_s *e,const char *n)
{for(unsigned i=0;i<e->count;i++)if(!strcmp(e->tools[i]->name,n))return e->tools[i];assert(false);return NULL;}
static esp_err_t product(struct esp_mcp_s *e,void *ctx) {assert(e->count==EXPECTED_COUNT&&ctx==(void*)42);return ESP_OK;}
'''

MAIN = r'''
int main(void) {
    struct esp_mcp_s e={0};
    assert(register_system_and_product_tools(&e,NULL)==ESP_OK&&e.count==EXPECTED_COUNT);
    const char *names[]={"self.reminder.schedule","self.reminder.list","self.reminder.cancel","self.reminder.get_due",
        "self.timer.start","self.timer.pause","self.timer.resume","self.timer.cancel","self.timer.status"};
    for(unsigned i=0;i<9;i++)assert(tool(&e,names[i]));
    esp_mcp_tool_t *s=tool(&e,names[0]);
    assert(property(&s->properties,"text")->required);
    assert(!property(&s->properties,"daily")->value&&!property(&s->properties,"daily")->required);
    property(&s->properties,"text")->string=strdup("喝水");
    property(&s->properties,"delay_seconds")->value=30;
    esp_mcp_tool_result_t result={0};
    assert(s->callback(&s->properties,&result)==ESP_OK&&!result.error);
    assert(posted.operation==MOSAICO_SCHEDULE_ADD&&posted.count==1);
    assert(posted.entries[0].delay_seconds==30&&!strcmp(posted.entries[0].text,"喝水"));
    assert(!posted.entries[0].execute&&!posted.entries[0].daily&&!posted.entries[0].at[0]);
    esp_mcp_tool_t *t=tool(&e,"self.timer.start");property(&t->properties,"seconds")->value=15;
    assert(t->callback(&t->properties,&result)==ESP_OK&&posted.duration_ms==15000);
    assert(!strcmp(posted.entries[0].text,"倒计时结束了"));
    esp_mcp_tool_t *d=tool(&e,"self.reminder.get_due");
    assert(d->callback(NULL,&result)==ESP_OK&&posted.operation==MOSAICO_SCHEDULE_DUE);
    timeout=true;now=0;assert(d->callback(NULL,&result)==ESP_OK&&result.error&&strstr(result.text,"取消"));
    cancelled=false;now=0;assert(d->callback(NULL,&result)==ESP_OK&&result.error&&strstr(result.text,"暂时不明"));
#if CONFIG_MOSAICO_DEVICE_MCP
    esp_mcp_tool_t *v=tool(&e,"self.audio_speaker.set_volume");
    esp_mcp_tool_t *b=tool(&e,"self.screen.set_brightness");
    esp_mcp_tool_t *status=tool(&e,"self.get_device_status");
    property(&b->properties,"brightness")->value=60;
    assert(b->callback(&b->properties,&result)==ESP_OK&&result.error);
    board_device_mcp_pump();
    assert(!applied);
    timeout=false;
    for (int i=0;i<100;i++) {
        property(&v->properties,"volume")->value=i;
        assert(v->callback(&v->properties,&result)==ESP_OK&&!result.error);
        board_device_mcp_pump();
        assert(applied==i+1&&state.vol==i&&state.speaker_muted==!i);
    }
    assert(b->callback(&b->properties,&result)==ESP_OK&&!result.error&&state.bri==60);
    property(&b->properties,"brightness")->value=9;
    assert(b->callback(&b->properties,&result)==ESP_OK&&result.error&&applied==101);
    assert(status->callback(NULL,&result)==ESP_OK&&!result.error&&strstr(result.text,"72"));
#endif
    int allocation_points=allocations;
    destroy(&e);timeout=false;
    mosaico_board_mcp_config_t cfg={.register_tools=product,.user_context=(void*)42};
    assert(register_system_and_product_tools(&e,&cfg)==ESP_OK);destroy(&e);
    /* Every allocation boundary leaves prior tools owned by the engine and
     * unregistered properties/tools free, including partial registration. */
    for(int failure=0;failure<allocation_points;failure++) {fail_after=failure;calls=0;assert(register_system_and_product_tools(&e,NULL)!=ESP_OK);destroy(&e);}
    fail_after=-1;assert(register_system_and_product_tools(&e,NULL)==ESP_OK);destroy(&e);
    puts("system MCP: default/reconnect registration, callbacks, deadlines and ownership PASS");
    return 0;
}
'''


class SystemMcp(unittest.TestCase):
    def test_default_registration_and_callbacks(self):
        voice = (ROOT / 'components/mosaico_board/src/board_voice.c').read_text()
        wrapper = definition_in(voice, 'register_system_and_product_tools')
        with tempfile.TemporaryDirectory(prefix='mosaico-system-mcp-') as directory:
            tmp = Path(directory)
            (tmp / 'freertos').mkdir()
            (tmp / 'fake.h').write_text(FAKE)
            for name in ['mosaico_board.h', 'mosaico_runtime.h', 'mosaico_board_product.h', 'esp_mcp_engine.h', 'esp_mcp_property.h',
                         'esp_mcp_tool.h', 'esp_timer.h']:
                (tmp / name).write_text('#include "fake.h"\n')
            (tmp / 'freertos/FreeRTOS.h').write_text('#define INC_FREERTOS_H\n#include "fake.h"\n')
            (tmp / 'freertos/task.h').write_text('#ifndef INC_FREERTOS_H\n#error FreeRTOS.h must precede task.h\n#endif\n#include "fake.h"\n')
            c = tmp / 'test.c'
            c.write_text(HARNESS + '\n' + wrapper + '\n' + MAIN)
            executable = tmp / 'test'
            for enabled in (0, 1):
                self.compile_and_run(tmp, c, executable, enabled)

    def compile_and_run(self, tmp, c, executable, enabled):
        subprocess.run(['cc', f'-DCONFIG_MOSAICO_DEVICE_MCP={enabled}', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                '-I' + str(tmp), '-I' + str(ROOT / 'components/mosaico_board/include'), '-I' + str(ROOT / 'components/mosaico_core/include'),
                str(c), str(ROOT / 'components/mosaico_board/src/board_device_mcp.c'), str(ROOT / 'components/mosaico_board/src/board_schedule_mcp.c'),
                '-o', str(executable)], check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == '__main__':
    unittest.main()
