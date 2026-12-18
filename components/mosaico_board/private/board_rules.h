#pragma once
#include "mosaico_board_automation.h"

/* This file format is little endian, independent of pointers and enum sizes.
 * Persist only definitions. Timing, counters and resolved hooks are volatile. */
enum { RULE_CAPACITY = 32, RULE_HOOKS = 16, RULE_REPLY = 896, RULE_PAGE = 4 };
typedef struct {
    uint32_t id;
    char when[24];
    char then[55];
    uint8_t enabled;
} rule_entry_t;
typedef struct {
    uint32_t magic, checksum, last_id, count;
    rule_entry_t rows[RULE_CAPACITY];
} rule_book_t;

typedef struct {
    uint32_t now_ms, signals, timer_count;
    int32_t day;
    int minute, battery;
    bool powered, charging, online;
} rule_sample_t;

typedef enum {
    RULE_VOLUME, RULE_BRIGHTNESS, RULE_MUTE, RULE_SOUNDS, RULE_HAPTIC,
    RULE_VIBRATE, RULE_TOAST, RULE_PRODUCT
} rule_action_kind_t;
typedef struct {
    uint32_t id;
    rule_action_kind_t kind;
    uint16_t value;
    const char *text;
    const mosaico_board_automation_hook_t *hook;
} rule_action_t;
typedef bool (*rule_executor_t)(const rule_action_t *action, void *ctx);
typedef struct {
    uint32_t id, due, last_ms, fires, trigger_value;
    int32_t fired_day;
    uint8_t trigger, action, action_hook;
    uint16_t action_value;
    bool enabled, available, armed, previous, pending, last_ok;
} rule_run_t;
typedef struct {
    rule_book_t active;
    rule_run_t runs[RULE_CAPACITY];
    const mosaico_board_automation_hook_t *hooks;
    size_t hook_count;
    uint32_t last_timer;
    unsigned cursor;
    bool need_clock, need_battery, need_network;
} rule_engine_t;

bool rules_hooks_valid(const mosaico_board_automation_hook_t *hooks, size_t count);
size_t rules_bytes(const rule_book_t *book);
bool rules_load(rule_engine_t *engine, const rule_book_t *book, size_t size);
void rules_accept(rule_engine_t *engine, const rule_book_t *book);
/* A changed draft becomes visible only after its durable commit succeeds. */
bool rules_command(const rule_engine_t *engine, rule_book_t *draft, const char *op, int id,
                   const char *when, const char *then, char reply[RULE_REPLY], bool *changed);
void rules_tick(rule_engine_t *engine, const rule_sample_t *sample, rule_executor_t execute, void *ctx);
