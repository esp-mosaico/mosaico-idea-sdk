/* Deterministic event and storage tests, independent of the voice connection. */
#include "board_rules.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

static rule_engine_t engine;
static rule_book_t draft;
static rule_sample_t sample;
static char reply[RULE_REPLY];
static unsigned hits, last_id, applied;
static bool changed;

static bool product(uint16_t value, void *context)
{
    assert(context == &applied);
    applied = value;
    return true;
}

static const mosaico_board_automation_hook_t hooks[] = {
    {"desk.open", "Door opened", NULL, NULL, 0, 0},
    {"desk.lamp", "Light", product, &applied, 0, 100},
};

static bool execute(const rule_action_t *a, void *ctx)
{
    assert(ctx == &hits);
    ++hits;
    last_id = a->id;
    if (a->hook) return a->hook->apply(a->value, a->hook->context);
    if (a->kind == RULE_TOAST) assert(!strcmp(a->text, "测试"));
    return a->kind != RULE_MUTE;
}

static void tick(uint32_t advance)
{
    sample.now_ms += advance;
    rules_tick(&engine, &sample, execute, &hits);
    sample.signals = 0;
}

static void reset(void)
{
    hits = last_id = applied = 0;
    sample = (rule_sample_t){.battery = -1, .minute = -1};
    engine = (rule_engine_t){.hooks = hooks, .hook_count = 2};
    assert(rules_load(&engine, NULL, 0));
    assert(!engine.active.count && rules_bytes(&engine.active) == 16);
}

static bool add(const char *when, const char *then)
{
    bool ok = rules_command(&engine, &draft, "add", 0, when, then, reply, &changed);
    if (ok && changed) rules_accept(&engine, &draft);
    return ok;
}

static void manage(const char *op, int id)
{
    assert(rules_command(&engine, &draft, op, id, NULL, NULL, reply, &changed));
    if (changed) rules_accept(&engine, &draft);
}

static void input_validation(void)
{
    reset();
    const char *bad_conditions[] = {
        NULL, "", "at=8:00", "at=24:00", "at=10:60", "every=09", "every=9", "every=86401",
        "battery_ge=101", "battery_le=-1", "wifi_off ", "power_on\n", "unknown", "desk.lamp",
        "every=99999999999999999", "123456789012345678901234", "i..j", "desk.missing",
    };
    const char *bad_actions[] = {
        NULL, "", "vibrate=1", "mute=-1", "brightness=0", "volume=101", "volume=09", "volume=1.5",
        "toast=    ", "toast=\n", "toast=foo\"", "toast=foo\\", "toast=\xc0\x80", "toast=\xf4\x90\x80\x80",
        "toast=\xe0", "toast=\xed\xa0\x80", "toast=0123456789012345678901234567890123456789012345678",
        "desk.lamp=101", "desk.open=1", "self.camera.take_photo=1", "https://example.org",
    };
    for (unsigned i = 0; i < sizeof bad_conditions / sizeof *bad_conditions; ++i)
        assert(!add(bad_conditions[i], "mute=1") && !changed);
    for (unsigned i = 0; i < sizeof bad_actions / sizeof *bad_actions; ++i)
        assert(!add("shake", bad_actions[i]) && !changed);
    assert(!rules_command(&engine, &draft, "delete", 0, NULL, NULL, reply, &changed));
    assert(!rules_command(&engine, &draft, "resume", -1, NULL, NULL, reply, &changed));
    assert(!rules_command(&engine, &draft, "get", 1, NULL, NULL, reply, &changed));
    assert(!engine.active.count);
    assert(add("every=86400", "volume=100"));
    assert(add("at=00:00", "brightness=10"));
    assert(add("at=23:59", "volume=0"));
    assert(add("timer_done", "sounds=0"));
    assert(add("charge_start", "haptic=1"));
    assert(add("power_off", "mute=0"));
    assert(add("battery_le=0", "vibrate"));
    assert(add("battery_ge=100", "toast=测试"));
}

static void time_and_history(void)
{
    reset();
    sample.now_ms = UINT32_MAX - 4000;
    assert(add("shake", "vibrate") && add("every=10", "toast=测试"));
    tick(0);
    tick(5000);
    manage("delete", 1);
    assert(engine.runs[0].id == 2);
    tick(4999);
    assert(!hits);
    tick(1);
    assert(hits == 1 && last_id == 2 && engine.runs[0].last_ok);
    tick(90000);
    assert(hits == 2); /* No catch-up burst. */
    manage("pause", 2);
    tick(20000);
    assert(hits == 2);
    manage("resume", 2);
    tick(0);
    tick(10000);
    assert(hits == 3);
    reset();
    assert(!engine.need_clock && !engine.need_battery && !engine.need_network);
    assert(add("at=06:30", "mute=1"));
    assert(engine.need_clock && !engine.need_battery && !engine.need_network);
    manage("pause", 1);
    assert(!engine.need_clock);
    manage("resume", 1);
    tick(0);
    sample.day = 10;
    sample.minute = 390;
    tick(1000);
    assert(!hits); /* No action on first synchronized sample. */
    sample.day++;
    sample.minute--;
    tick(1000);
    sample.minute++;
    tick(60000);
    assert(hits == 1 && engine.runs[0].fires == 1 && !engine.runs[0].last_ok);
    tick(5000);
    sample.minute--;
    tick(5000);
    sample.minute++;
    tick(5000);
    assert(hits == 1);
    sample.day++;
    tick(86400000);
    assert(hits == 2);
}

static void edges(void)
{
    reset();
    assert(add("battery_le=20", "brightness=15") && add("battery_ge=80", "vibrate"));
    sample.battery = 18;
    tick(0);
    sample.battery = 21;
    tick(3000);
    sample.battery = 19;
    tick(3000);
    assert(!hits);
    sample.battery = 22;
    tick(3000);
    sample.battery = -1;
    tick(3000);
    sample.battery = 20;
    tick(3000);
    assert(hits == 1 && last_id == 1);
    sample.battery = 80;
    tick(3000);
    sample.battery = 79;
    tick(3000);
    sample.battery = 81;
    tick(3000);
    assert(hits == 2 && last_id == 2);
    reset();
    assert(add("battery_le=99", "vibrate") && add("battery_ge=1", "vibrate"));
    for (int i = 0; i < 3; ++i) {
        sample.battery = 0;
        tick(3000);
        sample.battery = 100;
        tick(3000);
    }
    assert(hits == 5);
    reset();
    const char *events[] = {"power_on", "wifi_on", "charge_start", "timer_done",
                            "power_off", "wifi_off", "charge_stop"};
    for (unsigned i = 0; i < sizeof events / sizeof *events; ++i) assert(add(events[i], "vibrate"));
    assert(engine.need_network && engine.need_battery && !engine.need_clock);
    sample.battery = 50;
    tick(0);
    assert(!hits);
    sample.online = sample.powered = sample.charging = true;
    sample.timer_count++;
    for (int i = 0; i < 4; ++i) {tick(125); assert(hits == (unsigned)i + 1 && last_id == hits);}
    sample.online = sample.powered = sample.charging = false;
    for (int i = 0; i < 3; ++i) {tick(125); assert(hits == (unsigned)i + 5 && last_id == hits);}
    tick(5000);
    assert(hits == 7);
}

static void product_and_restore(void)
{
    reset();
    assert(!rules_hooks_valid(NULL, 1));
    assert(!rules_hooks_valid(hooks, RULE_HOOKS + 1));
    mosaico_board_automation_hook_t invalid[] = {hooks[0], hooks[0]};
    assert(!rules_hooks_valid(invalid, 2));
    manage("catalog", 0);
    assert(strstr(reply, "\"next\":1"));
    manage("catalog", 1);
    assert(strstr(reply, "desk.open") && strstr(reply, "desk.lamp") && strstr(reply, "\"next\":0"));
    assert(add("desk.open", "desk.lamp=42"));
    assert(add("desk.open", "vibrate"));
    assert(add("desk.open", "desk.lamp=42") && !changed);
    sample.signals = 1u << 8;
    tick(0);
    assert(hits == 1 && last_id == 1 && applied == 42);
    manage("pause", 2);
    sample.signals = 1u << 8;
    tick(1000);
    assert(hits == 1);
    sample.signals = 1u << 8;
    tick(1000);
    assert(hits == 2 && last_id == 1);
    rule_book_t persisted = engine.active;
    size_t bytes = rules_bytes(&persisted);
    assert(bytes == 184);
    reset();
    assert(!rules_load(&engine, &persisted, bytes - 1));
    assert(!rules_load(&engine, &persisted, bytes + 1));
    persisted.rows[0].enabled ^= 1;
    assert(!rules_load(&engine, &persisted, bytes));
    persisted.rows[0].enabled ^= 1;
    engine = (rule_engine_t){0};
    assert(rules_load(&engine, &persisted, bytes));
    assert(!engine.runs[0].available && !engine.runs[1].enabled);
    sample.signals = UINT32_MAX;
    tick(10000);
    assert(!hits);
    /* A product update may reorder the extension table. Resolve by name. */
    mosaico_board_automation_hook_t reordered[] = {hooks[1], hooks[0]};
    engine = (rule_engine_t){.hooks = reordered, .hook_count = 2};
    assert(rules_load(&engine, &persisted, bytes));
    assert(engine.runs[0].available && !engine.runs[0].fires && !engine.runs[1].enabled);
    sample.signals = 1u << 9;
    tick(0);
    assert(applied == 42 && hits == 1);
    assert(add("wifi_off", "brightness=20") && engine.active.last_id == 3);
}

int main(void)
{
    input_validation();
    time_and_history();
    edges();
    product_and_restore();
    puts("Local rules: validation, rollover, scheduling, hysteresis, queue, restore and product hooks PASS");
}
