/* Bounded local automation. No SDK, heap, I/O, wall clock or MCP dependencies. */
#include "sdkconfig.h"
#if CONFIG_MOSAICO_AUTOMATIONS
#include "board_rules.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>

#define RULE_MAGIC 0x314c5552u /* RUL1 */
_Static_assert(sizeof(rule_entry_t) == 84 && offsetof(rule_book_t, rows) == 16, "Rule storage layout changed");
_Static_assert(RULE_HOOKS + 8 <= 32, "Signal mask overflow");

enum {
    ON_SIGNAL, ON_TIME, ON_INTERVAL, ON_LOW, ON_HIGH, ON_POWER, ON_UNPOWER,
    ON_CHARGE, ON_DISCHARGE, ON_ONLINE, ON_OFFLINE, ON_TIMER
};

static bool digits(const char *s, unsigned min, unsigned max, uint32_t *out)
{
    if (!s || !*s || (s[0] == '0' && s[1])) return false;
    unsigned n = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || n > max / 10) return false;
        n = 10 * n + (unsigned)(*s - '0');
        if (n > max) return false;
    }
    *out = n;
    return n >= min;
}

/* Text is interpolated in compact JSON. Reject unsafe bytes, broken UTF-8,
 * overlong encodings, surrogates and code points beyond U+10FFFF. */
static bool valid_text(const char *s, size_t capacity)
{
    if (!s || !*s || strnlen(s, capacity) >= capacity) return false;
    bool nonspace = false;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        unsigned c = *p++;
        if (c < 32 || c == 127 || c == '"' || c == '\\') return false;
        if (c != ' ') nonspace = true;
        if (c < 128) continue;
        if (c < 194 || c > 244 || (c == 224 && *p < 160) || (c == 237 && *p >= 160) ||
            (c == 240 && *p < 144) || (c == 244 && *p >= 144)) return false;
        unsigned bytes = c < 224 ? 1 : c < 240 ? 2 : 3;
        while (bytes--) if ((*p++ & 0xc0) != 0x80) return false;
    }
    return nonspace;
}

static bool valid_key(const char *s, size_t len)
{
    if (len < 3 || len >= sizeof(((rule_entry_t *)0)->when) || !s || s[0] == '.' || s[len - 1] == '.')
        return false;
    bool qualified = false;
    for (size_t i = 0; i < len; ++i) {
        char c = s[i];
        if (c == '.') {
            if (i && s[i-1] == '.') return false;
            qualified = true;
        } else if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '_') return false;
    }
    return qualified;
}

bool rules_hooks_valid(const mosaico_board_automation_hook_t *hooks, size_t count)
{
    if (count > RULE_HOOKS || (count && !hooks)) return false;
    for (size_t i = 0; i < count; ++i) {
        const mosaico_board_automation_hook_t *h = &hooks[i];
        if (!h->key || !valid_key(h->key, strnlen(h->key, 24)) || !valid_text(h->label, 49) ||
            h->min_value > h->max_value) return false;
        for (size_t j = 0; j < i; ++j) if (!strcmp(h->key, hooks[j].key)) return false;
    }
    return true;
}

static bool parse_trigger(const rule_engine_t *e, rule_run_t *r, const char *s)
{
    static const char *const signals[] = {"shake","tilt","knock","clap","blow","pickup"};
    static const char *const edges[] = {"power_on","power_off","charge_start","charge_stop",
                                        "wifi_on","wifi_off","timer_done"};
    for (unsigned i = 0; i < sizeof signals / sizeof *signals; ++i) {
        if (strcmp(s, signals[i])) continue;
        r->trigger = ON_SIGNAL;
        r->trigger_value = 1u << i;
        return true;
    }
    for (unsigned i = 0; i < sizeof edges / sizeof *edges; ++i) {
        if (strcmp(s, edges[i])) continue;
        r->trigger = ON_POWER + i;
        return true;
    }
    if (!strncmp(s, "at=", 3)) {
        s += 3;
        if (strlen(s) != 5 || s[2] != ':' || strspn(s, "0123456789") != 2 ||
            strspn(s + 3, "0123456789") != 2) return false;
        unsigned h = (s[0]-'0') * 10 + s[1]-'0', m = (s[3]-'0') * 10 + s[4]-'0';
        r->trigger = ON_TIME;
        r->trigger_value = h * 60 + m;
        return h < 24 && m < 60;
    }
    if (!strncmp(s, "every=", 6)) {
        r->trigger = ON_INTERVAL;
        return digits(s + 6, 10, 86400, &r->trigger_value);
    }
    if (!strncmp(s, "battery_le=", 11) || !strncmp(s, "battery_ge=", 11)) {
        r->trigger = s[8] == 'l' ? ON_LOW : ON_HIGH;
        return digits(s + 11, 0, 100, &r->trigger_value);
    }
    if (!valid_key(s, strlen(s))) return false;
    r->trigger = ON_SIGNAL;
    for (unsigned i = 0; i < e->hook_count; ++i) {
        if (e->hooks[i].apply || strcmp(e->hooks[i].key, s)) continue;
        r->trigger_value = 1u << (8 + i);
        return true;
    }
    r->available = false;
    return true;
}

static bool parse_action(const rule_engine_t *e, rule_run_t *r, const char *s)
{
    if (!strcmp(s, "vibrate")) {
        r->action = RULE_VIBRATE;
        return true;
    }
    const char *sep = strchr(s,'=');
    if (!sep || !sep[1]) return false;
    size_t len = (size_t)(sep - s);
    if (len == 5 && !memcmp(s, "toast", len)) {
        r->action = RULE_TOAST;
        return valid_text(sep + 1, 49);
    }
    uint32_t n;
    if (!digits(sep + 1, 0, UINT16_MAX, &n)) return false;
    r->action_value = (uint16_t)n;
    static const struct { const char *key; uint8_t kind, min, max; } actions[] = {
        {"volume", RULE_VOLUME, 0, 100}, {"brightness", RULE_BRIGHTNESS, 10, 100},
        {"mute", RULE_MUTE, 0, 1}, {"sounds", RULE_SOUNDS, 0, 1}, {"haptic", RULE_HAPTIC, 0, 1},
    };
    for (size_t i = 0; i < sizeof actions / sizeof *actions; ++i) {
        if (strlen(actions[i].key) != len || memcmp(s, actions[i].key, len)) continue;
        r->action = actions[i].kind;
        return n >= actions[i].min && n <= actions[i].max;
    }
    if (!valid_key(s, len)) return false;
    r->action = RULE_PRODUCT;
    for (size_t i = 0; i < e->hook_count; ++i) {
        const mosaico_board_automation_hook_t *h = &e->hooks[i];
        if (!h->apply || strlen(h->key) != len || memcmp(h->key, s, len)) continue;
        r->action_hook = (uint8_t)i;
        if (n < h->min_value || n > h->max_value) r->available = false;
        return true;
    }
    r->available = false;
    return true;
}

static bool compile_rule(const rule_engine_t *e, const rule_entry_t *row, rule_run_t *r)
{
    *r = (rule_run_t){.id = row->id, .enabled = row->enabled, .available = true};
    return row->enabled <= 1 && valid_text(row->when, sizeof row->when) &&
           valid_text(row->then, sizeof row->then) && parse_trigger(e, r, row->when) &&
           parse_action(e, r, row->then);
}

size_t rules_bytes(const rule_book_t *b)
{
    return b && b->count <= RULE_CAPACITY ? offsetof(rule_book_t, rows) + b->count * sizeof(rule_entry_t) : 0;
}

static uint32_t checksum(const rule_book_t *b)
{
    const uint8_t *data = (const uint8_t *)b;
    uint32_t crc = UINT32_MAX;
    for (size_t i = offsetof(rule_book_t, last_id); i < rules_bytes(b); ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

/* Edits only append, remove or change enabled. Walk forward so deletion
 * preserves the deadlines and firing history of every unrelated rule. */
void rules_accept(rule_engine_t *e, const rule_book_t *b)
{
    unsigned old = 0;
    e->need_clock = e->need_battery = e->need_network = false;
    for (unsigned i = 0; i < b->count; ++i) {
        const rule_entry_t *row = &b->rows[i];
        while (old < e->active.count && e->runs[old].id < row->id) ++old;
        if (old < e->active.count && e->runs[old].id == row->id) {
            rule_run_t previous = e->runs[old++];
            if (previous.enabled != row->enabled) {
                previous.enabled = row->enabled;
                previous.armed = previous.pending = false;
            }
            e->runs[i] = previous;
        } else {
            (void)compile_rule(e, row, &e->runs[i]);
        }
        const rule_run_t *run = &e->runs[i];
        if (!run->enabled || !run->available) continue;
        switch (run->trigger) {
        case ON_TIME: e->need_clock = true; break;
        case ON_LOW: case ON_HIGH: case ON_CHARGE: case ON_DISCHARGE: e->need_battery = true; break;
        case ON_ONLINE: case ON_OFFLINE: e->need_network = true; break;
        default: break;
        }
    }
    e->active = *b;
}

bool rules_load(rule_engine_t *e, const rule_book_t *book, size_t size)
{
    if (!e || !rules_hooks_valid(e->hooks, e->hook_count)) return false;
    if (!size && !book) {
        memset(&e->active, 0, sizeof e->active);
        e->need_clock = e->need_battery = e->need_network = false;
        e->active.magic = RULE_MAGIC;
        e->active.checksum = checksum(&e->active);
        return true;
    }
    if (!book || size < offsetof(rule_book_t, rows) || rules_bytes(book) != size ||
        book->magic != RULE_MAGIC || book->last_id > INT_MAX || checksum(book) != book->checksum) return false;
    uint32_t last = 0;
    for (unsigned i = 0; i < book->count; ++i) {
        const rule_entry_t *row = &book->rows[i];
        rule_run_t run;
        if (row->id <= last || row->id > book->last_id || !compile_rule(e, row, &run)) return false;
        last = row->id;
    }
    e->active.count = 0;
    rules_accept(e, book);
    return true;
}

static bool fail(char *out, const char *reason)
{
    snprintf(out, RULE_REPLY, "%s", reason);
    return false;
}

static bool catalog(const rule_engine_t *e, int id, char *out)
{
    if (!id) {
        snprintf(out, RULE_REPLY,
            "{\"when\":\"at=HH:MM(每天本地时间),every=秒(10..86400),battery_le=N,battery_ge=N(0..100),"
            "power_on,power_off,charge_start,charge_stop,wifi_on,wifi_off,timer_done,shake\","
            "\"then\":\"volume=0..100,brightness=10..100,mute=0|1,sounds=0|1,haptic=0|1,vibrate,toast=文字(48字节)\","
            "\"example\":{\"when\":\"at=22:30\",\"then\":\"brightness=20\"},"
            "\"note\":\"电量与状态仅在越过门限或切换时触发。扩展动作写为key=整数。\",\"next\":%u}",
            e->hook_count ? 1u : 0u);
        return true;
    }
    if (id < 1 || (size_t)id > e->hook_count) return fail(out, "目录页不存在。");
    size_t i = (size_t)id - 1;
    int used = snprintf(out, RULE_REPLY, "{\"hooks\":[");
    for (unsigned n = 0; n < RULE_PAGE && i < e->hook_count; ++n, ++i) {
        const mosaico_board_automation_hook_t *h = &e->hooks[i];
        int wrote = snprintf(out + used, RULE_REPLY - used,
            "%s{\"%s\":\"%s\",\"label\":\"%s\",\"min\":%u,\"max\":%u}",
            n ? "," : "", h->apply ? "then" : "when", h->key, h->label, h->min_value, h->max_value);
        if (wrote < 0 || used + wrote >= RULE_REPLY - 32) return fail(out, "目录过长。");
        used += wrote;
    }
    snprintf(out + used, RULE_REPLY - used, "],\"next\":%u}", i < e->hook_count ? (unsigned)i + 1 : 0);
    return true;
}

static bool list_rules(const rule_engine_t *e, int id, bool single, char *out)
{
    const rule_book_t *b = &e->active;
    unsigned count = 0, next = 0, last = 0;
    int used = snprintf(out, RULE_REPLY, "{\"total\":%u,\"rules\":[", (unsigned)b->count);
    for (unsigned i = 0; i < b->count; ++i) {
        const rule_entry_t *row = &b->rows[i];
        const rule_run_t *run = &e->runs[i];
        if (single ? row->id != (uint32_t)id : row->id <= (uint32_t)id) continue;
        if (count == RULE_PAGE) { next = last; break; }
        int wrote = snprintf(out + used, RULE_REPLY - used,
            "%s{\"id\":%u,\"when\":\"%s\",\"then\":\"%s\",\"enabled\":%s,\"available\":%s,"
            "\"runs\":%u,\"last_ok\":%s}", count ? "," : "", (unsigned)row->id, row->when, row->then,
            row->enabled ? "true" : "false", run->available ? "true" : "false",
            (unsigned)run->fires, !run->fires ? "null" : run->last_ok ? "true" : "false");
        if (wrote < 0 || used + wrote >= RULE_REPLY - 32) {
            if (!count) return fail(out, "规则过长。");
            next = last;
            break;
        }
        used += wrote;
        last = row->id;
        ++count;
    }
    if (single && !count) return fail(out, "未找到该编号的规则。");
    snprintf(out + used, RULE_REPLY - used, "],\"next\":%u}", next);
    return true;
}

bool rules_command(const rule_engine_t *e, rule_book_t *draft, const char *op, int id,
                   const char *when, const char *then, char out[RULE_REPLY], bool *changed)
{
    *changed = false;
    if (!op || id < 0) return fail(out, "操作或编号无效。");
    if (!strcmp(op, "catalog")) return catalog(e, id, out);
    if (!strcmp(op, "list") || !strcmp(op, "get")) return list_rules(e, id, !strcmp(op, "get"), out);
    const rule_book_t *active = &e->active;
    if (!strcmp(op, "add")) {
        rule_entry_t row = {.enabled = 1};
        if (id || !valid_text(when, sizeof row.when) || !valid_text(then, sizeof row.then))
            return fail(out, "每次仅添加一条规则，检查参数长度及格式。");
        strcpy(row.when, when);
        strcpy(row.then, then);
        rule_run_t run;
        if (!compile_rule(e, &row, &run) || !run.available)
            return fail(out, "条件或动作不支持，请用 manage 的 catalog 查询可用项。");
        for (unsigned i = 0; i < active->count; ++i) {
            const rule_entry_t *r = &active->rows[i];
            if (!strcmp(r->when, when) && !strcmp(r->then, then)) {
                snprintf(out, RULE_REPLY, "{\"id\":%u,\"exists\":true,\"enabled\":%s}",
                         (unsigned)r->id, r->enabled ? "true" : "false");
                return true;
            }
        }
        if (active->count >= RULE_CAPACITY || active->last_id == INT_MAX)
            return fail(out, "规则已满，请先查询并删除不需要的规则。");
        *draft = *active;
        row.id = ++draft->last_id;
        draft->rows[draft->count++] = row;
        id = (int)row.id;
    } else {
        bool remove = !strcmp(op, "delete"), on = !strcmp(op, "resume");
        if (!id || (!remove && !on && strcmp(op, "pause"))) return fail(out, "请指定一条规则的编号和操作。");
        unsigned i = 0;
        while (i < active->count && active->rows[i].id != (uint32_t)id) ++i;
        if (i == active->count) return fail(out, "未找到该编号的规则。");
        if (!remove && active->rows[i].enabled == on) {
            snprintf(out, RULE_REPLY, "{\"id\":%d,\"changed\":false,\"enabled\":%s}", id, on ? "true" : "false");
            return true;
        }
        *draft = *active;
        if (remove) {
            --draft->count;
            memmove(&draft->rows[i], &draft->rows[i+1], (draft->count - i) * sizeof(rule_entry_t));
            memset(&draft->rows[draft->count], 0, sizeof(rule_entry_t));
        } else draft->rows[i].enabled = on;
    }
    draft->checksum = checksum(draft);
    snprintf(out, RULE_REPLY, "{\"id\":%d,\"ok\":\"%s\",\"total\":%u}", id, op, (unsigned)draft->count);
    *changed = true;
    return true;
}

static bool triggered(rule_run_t *r, const rule_sample_t *s, bool timer)
{
    bool match;
    int n = (int)r->trigger_value;
    switch (r->trigger) {
    case ON_SIGNAL: return (s->signals & r->trigger_value) != 0;
    case ON_TIMER: return timer;
    case ON_INTERVAL:
        if (r->armed && (int32_t)(s->now_ms - r->due) < 0) return false;
        r->due = s->now_ms + r->trigger_value * 1000u;
        if (r->armed) return true;
        r->armed = true;
        return false;
    case ON_TIME:
        if (s->day <= 0 || s->minute < 0) return false;
        match = s->minute == n;
        if (match && r->armed && s->day > r->fired_day) {
            r->fired_day = s->day;
            return true;
        }
        if (match && s->day > r->fired_day) r->fired_day = s->day;
        r->armed = true;
        return false;
    case ON_LOW:
    case ON_HIGH:
        if (s->battery < 0) return false;
        /* Re-arm two percentage points beyond the threshold where possible. */
        match = r->trigger == ON_LOW ? s->battery <= n + (int)(r->previous && n < 99)
                                      : s->battery >= n - (int)(r->previous && n > 1);
        break;
    case ON_POWER: match = s->powered; break;
    case ON_UNPOWER: match = !s->powered; break;
    case ON_CHARGE:
    case ON_DISCHARGE:
        if (s->battery < 0) return false;
        match = s->charging == (r->trigger == ON_CHARGE);
        break;
    case ON_ONLINE: match = s->online; break;
    case ON_OFFLINE: match = !s->online; break;
    default: return false;
    }
    bool edge = r->armed && !r->previous && match;
    r->armed = true;
    r->previous = match;
    return edge;
}

void rules_tick(rule_engine_t *e, const rule_sample_t *s, rule_executor_t execute, void *ctx)
{
    unsigned count = e->active.count;
    bool timer = e->last_timer != s->timer_count;
    e->last_timer = s->timer_count;
    for (unsigned i = 0; i < count; ++i) {
        rule_run_t *r = &e->runs[i];
        if (!r->enabled || !r->available || !triggered(r, s, timer)) continue;
        if (!r->fires || s->now_ms - r->last_ms >= 2000u) r->pending = true;
    }
    /* Limit each poll to a single action. Coalesce repeated edges and
     * rotate fairly when multiple rules match the same sample. */
    for (unsigned i = 0; i < count; ++i) {
        unsigned pos = (e->cursor + i) % count;
        rule_run_t *r = &e->runs[pos];
        if (!r->pending) continue;
        r->pending = false;
        r->last_ms = s->now_ms;
        e->cursor = (pos + 1) % count;
        if (r->fires != UINT32_MAX) ++r->fires;
        rule_action_t action = {
            .id = r->id, .kind = (rule_action_kind_t)r->action, .value = r->action_value,
            .text = r->action == RULE_TOAST ? e->active.rows[pos].then + 6 : NULL,
            .hook = r->action == RULE_PRODUCT ? e->hooks + r->action_hook : NULL,
        };
        r->last_ok = execute(&action, ctx);
        return;
    }
}
#endif
