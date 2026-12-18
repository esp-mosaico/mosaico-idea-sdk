/* Behavior tests of the ESP-Claw provider and pairing service
 * (components/esp_claw/src/esp_claw.c) on the host: pairing codes and their
 * lockout, the provider a paired client may select, and the portal routes.
 * NVS is an in-memory store that can refuse a write; each mutex is
 * non-recursive and reports a take while held, so a call made under the
 * wrong lock fails. The ESP-IDF headers are sim/esp_claw_host. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_claw.h"
#include "freertos/semphr.h"
#include "nvs.h"

/* ── Host stand-ins ─────────────────────────────────────────────── */
struct host_mutex { int held; };
enum { MUTEXES = 4 };
static struct host_mutex s_mutexes[MUTEXES];
static unsigned s_mutex_count;

SemaphoreHandle_t xSemaphoreCreateMutex(void) {
  assert(s_mutex_count < MUTEXES);
  return &s_mutexes[s_mutex_count++];
}
BaseType_t xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t wait) {
  (void)wait;
  if (mutex->held) return pdFALSE;          /* would deadlock on the device */
  mutex->held = 1;
  return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t mutex) { mutex->held = 0; return pdTRUE; }
static uint32_t s_random = 0x1234abcdu;
uint32_t esp_random(void) { s_random = s_random * 1664525u + 1013904223u; return s_random; }
static int64_t s_now_us;
int64_t esp_timer_get_time(void) { return s_now_us; }

enum { NVS_SLOTS = 4, NVS_BLOB = 64 };
static struct { char key[16]; unsigned char blob[NVS_BLOB]; size_t size; } s_nvs[NVS_SLOTS];
static int s_nvs_fail_writes;

static int nvs_slot(const char *key, int create) {
  for (int i = 0; i < NVS_SLOTS; i++)
    if (s_nvs[i].key[0] && !strcmp(s_nvs[i].key, key)) return i;
  if (!create) return -1;
  for (int i = 0; i < NVS_SLOTS; i++)
    if (!s_nvs[i].key[0]) { snprintf(s_nvs[i].key, sizeof s_nvs[i].key, "%s", key); return i; }
  return -1;
}
esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out) {
  (void)name; (void)mode; *out = 1; return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *out, size_t *length) {
  (void)handle;
  const int slot = nvs_slot(key, 0);
  if (slot < 0) return ESP_ERR_NVS_NOT_FOUND;
  if (*length < s_nvs[slot].size) return ESP_ERR_INVALID_SIZE;
  memcpy(out, s_nvs[slot].blob, s_nvs[slot].size);
  *length = s_nvs[slot].size;
  return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t length) {
  (void)handle;
  if (s_nvs_fail_writes) return ESP_FAIL;
  const int slot = nvs_slot(key, 1);
  assert(slot >= 0 && length <= NVS_BLOB);
  memcpy(s_nvs[slot].blob, value, length);
  s_nvs[slot].size = length;
  return ESP_OK;
}
esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *value) {
  size_t size = 1;
  return nvs_get_blob(handle, key, value, &size);
}
esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value) {
  return nvs_set_blob(handle, key, &value, 1);
}
esp_err_t nvs_commit(nvs_handle_t handle) { (void)handle; return ESP_OK; }
void nvs_close(nvs_handle_t handle) { (void)handle; }

/* ── Helpers ────────────────────────────────────────────────────── */
/* The device's display of a pairing code. */
static struct { char code[7]; unsigned shows, hides; } s_display;
static bool display_show(const char *code, uint32_t timeout_ms, void *ctx) {
  (void)ctx;
  assert(timeout_ms == ESP_CLAW_PAIRING_TIMEOUT_MS && strlen(code) == 6);
  snprintf(s_display.code, sizeof s_display.code, "%s", code);
  s_display.shows++;
  return true;
}
static void display_hide(void *ctx) { (void)ctx; s_display.hides++; }
static const esp_claw_pairing_display_t DISPLAY = {
  .show = display_show, .hide = display_hide,
};

static char s_token[ESP_CLAW_PAIRING_TOKEN_CHARS + 1];

/* A reboot: the component reloads what NVS kept and forgets the rest. */
static void reboot(void) {
  assert(esp_claw_init() == ESP_OK);
  assert(esp_claw_pairing_set_display(&DISPLAY) == ESP_OK);
  s_token[0] = '\0';
}

static void fresh_device(void) {
  memset(s_nvs, 0, sizeof s_nvs);
  memset(&s_display, 0, sizeof s_display);
  s_nvs_fail_writes = 0;
  /* The clock keeps running across devices, like the device's monotonic
   * timer; the component forgets its pairing state at every boot. */
  reboot();
}

static void wait_ms(uint32_t ms) { s_now_us += (int64_t)ms * 1000; }

/* Ask for a code once the previous start's interval has passed. */
static esp_err_t start_pairing(void) {
  wait_ms(ESP_CLAW_PAIRING_START_INTERVAL_MS);
  return esp_claw_pairing_start();
}

/* Pair through the C API, as the portal's two routes do. */
static void pair(void) {
  assert(start_pairing() == ESP_OK);
  assert(esp_claw_pairing_confirm(s_display.code, s_token, sizeof s_token) == ESP_OK);
}

/* Use up a live code with wrong attempts. */
static void fail_code(void) {
  char token[ESP_CLAW_PAIRING_TOKEN_CHARS + 1];
  char wrong[7];
  snprintf(wrong, sizeof wrong, "%06d", (atoi(s_display.code) + 1) % 1000000);
  while (esp_claw_pairing_confirm(wrong, token, sizeof token) == ESP_ERR_INVALID_RESPONSE) {}
}

/* A JSON body with the pairing token added. */
static const char *with_token(const char *json) {
  static char body[1024];
  assert(json[0] == '{');
  snprintf(body, sizeof body, "{\"token\":\"%s\"%s%s", s_token,
           json[1] == '}' ? "" : ",", json + 1);
  return body;
}

/* One portal exchange; returns whether the portal handled it. */
static bool portal(int method, const char *uri, const char *body, cJSON **json,
                   uint16_t *status_out) {
  char response[4096];
  size_t size = 0;
  uint16_t status = 0;
  char content_type[64] = "";
  const bool handled = esp_claw_portal_handle(method, uri, (const uint8_t *)body,
                                              body ? strlen(body) : 0, response,
                                              sizeof response, &size, &status,
                                              content_type, sizeof content_type);
  if (json) *json = handled ? cJSON_Parse(response) : NULL;
  if (status_out) *status_out = status;
  return handled;
}

static esp_claw_provider_t provider(void) {
  esp_claw_provider_t value;
  assert(esp_claw_provider_get(&value) == ESP_OK);
  return value;
}

/* ── Tests ──────────────────────────────────────────────────────── */
/* A code works once, for one minute, and five wrong tries end it; the
 * device's Cancel ends it too. */
static void test_pairing_code_rules(void) {
  char token[ESP_CLAW_PAIRING_TOKEN_CHARS + 1];
  fresh_device();
  assert(esp_claw_pairing_confirm("123456", token, sizeof token) == ESP_ERR_INVALID_STATE);
  assert(start_pairing() == ESP_OK && s_display.shows == 1);
  /* Codes cannot be cycled: another start waits out the interval. */
  wait_ms(ESP_CLAW_PAIRING_START_INTERVAL_MS - 1);
  assert(esp_claw_pairing_start() == ESP_ERR_INVALID_STATE && s_display.shows == 1);
  char wrong[7];
  snprintf(wrong, sizeof wrong, "%06d", (atoi(s_display.code) + 1) % 1000000);
  for (int i = 0; i < 4; i++)
    assert(esp_claw_pairing_confirm(wrong, token, sizeof token) == ESP_ERR_INVALID_RESPONSE);
  assert(s_display.hides == 0);
  assert(esp_claw_pairing_confirm(wrong, token, sizeof token) == ESP_ERR_INVALID_RESPONSE);
  assert(s_display.hides == 1);                         /* the fifth ends it */
  assert(esp_claw_pairing_confirm(s_display.code, token, sizeof token) == ESP_ERR_INVALID_STATE);

  assert(start_pairing() == ESP_OK);
  wait_ms(ESP_CLAW_PAIRING_TIMEOUT_MS);
  assert(esp_claw_pairing_confirm(s_display.code, token, sizeof token) == ESP_ERR_INVALID_STATE);

  assert(start_pairing() == ESP_OK);
  esp_claw_pairing_cancel();
  assert(esp_claw_pairing_confirm(s_display.code, token, sizeof token) == ESP_ERR_INVALID_STATE);

  assert(start_pairing() == ESP_OK);
  const unsigned hides = s_display.hides;
  assert(esp_claw_pairing_confirm(s_display.code, token, sizeof token) == ESP_OK);
  assert(s_display.hides == hides + 1 && strlen(token) == ESP_CLAW_PAIRING_TOKEN_CHARS);
  assert(esp_claw_pairing_token_valid(token));
  assert(esp_claw_pairing_confirm(s_display.code, token, sizeof token) == ESP_ERR_INVALID_STATE);
  /* A new pairing replaces the token, and a reboot forgets it. */
  char old[sizeof token];
  memcpy(old, token, sizeof old);
  assert(start_pairing() == ESP_OK);
  assert(esp_claw_pairing_confirm(s_display.code, token, sizeof token) == ESP_OK);
  assert(!esp_claw_pairing_token_valid(old) && esp_claw_pairing_token_valid(token));
  reboot();
  assert(!esp_claw_pairing_token_valid(token));
}

/* Codes ended by wrong attempts lock pairing out: the first free ones do
 * not, then each further one doubles the wait, up to the cap; a successful
 * pairing ends the sequence. */
static void test_failed_codes_lock_pairing_out(void) {
  fresh_device();
  for (unsigned i = 0; i < ESP_CLAW_PAIRING_FREE_FAILURES; i++) {
    assert(start_pairing() == ESP_OK);
    fail_code();
  }
  assert(start_pairing() == ESP_OK);
  fail_code();                                          /* the first that counts */
  wait_ms(ESP_CLAW_PAIRING_LOCKOUT_MS - 1);
  assert(esp_claw_pairing_start() == ESP_ERR_INVALID_STATE);
  wait_ms(1);
  assert(esp_claw_pairing_start() == ESP_OK);
  fail_code();                                          /* doubles */
  wait_ms(2u * ESP_CLAW_PAIRING_LOCKOUT_MS - 1);
  assert(esp_claw_pairing_start() == ESP_ERR_INVALID_STATE);
  wait_ms(1);
  assert(esp_claw_pairing_start() == ESP_OK);
  /* However many codes fail, the wait stops at the cap. */
  for (int i = 0; i < 12; i++) {
    fail_code();
    wait_ms(ESP_CLAW_PAIRING_LOCKOUT_MAX_MS);
    assert(esp_claw_pairing_start() == ESP_OK);
  }
  /* A pairing ends the sequence: the next failed code is free again. */
  char token[ESP_CLAW_PAIRING_TOKEN_CHARS + 1];
  assert(esp_claw_pairing_confirm(s_display.code, token, sizeof token) == ESP_OK);
  assert(start_pairing() == ESP_OK);
  fail_code();
  assert(start_pairing() == ESP_OK);
}

/* Only a paired client selects the provider; the choice survives a reboot
 * and applies from it. */
static void test_provider_selection(void) {
  fresh_device();
  assert(provider() == ESP_CLAW_PROVIDER_XIAOZHI);
  uint16_t status = 0;
  assert(portal(1, "/api/esp-claw/provider", "{\"provider\":\"claw\"}", NULL, &status));
  assert(status == 401 && provider() == ESP_CLAW_PROVIDER_XIAOZHI);
  pair();
  cJSON *json = NULL;
  assert(portal(1, "/api/esp-claw/provider", with_token("{\"provider\":\"claw\"}"), &json, NULL));
  assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "restart_required")));
  cJSON_Delete(json);
  assert(provider() == ESP_CLAW_PROVIDER_CLAW);
  assert(portal(0, "/api/esp-claw/provider", NULL, &json, NULL));
  assert(!strcmp(cJSON_GetObjectItemCaseSensitive(json, "active_provider")->valuestring, "xiaozhi"));
  assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "restart_required")));
  cJSON_Delete(json);
  assert(portal(1, "/api/esp-claw/provider", with_token("{\"provider\":\"unknown\"}"), NULL, &status));
  assert(status == 400 && provider() == ESP_CLAW_PROVIDER_CLAW);
  s_nvs_fail_writes = 1;
  assert(esp_claw_provider_set(ESP_CLAW_PROVIDER_XIAOZHI) != ESP_OK);
  assert(provider() == ESP_CLAW_PROVIDER_CLAW);
  s_nvs_fail_writes = 0;
  reboot();
  assert(provider() == ESP_CLAW_PROVIDER_CLAW);
  assert(portal(0, "/api/esp-claw/provider", NULL, &json, NULL));
  assert(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(json, "restart_required")));
  cJSON_Delete(json);
  /* The token of the previous boot no longer counts. */
  assert(portal(1, "/api/esp-claw/provider", with_token("{\"provider\":\"xiaozhi\"}"), NULL, &status));
  assert(status == 401 && provider() == ESP_CLAW_PROVIDER_CLAW);
  assert(esp_claw_provider_set(ESP_CLAW_PROVIDER_XIAOZHI) == ESP_OK);
  reboot();
  assert(provider() == ESP_CLAW_PROVIDER_XIAOZHI);
}

/* The portal's routes: the management redirect, pairing, and nothing that
 * the retired configuration and binding slice answered. */
static void test_portal_routes(void) {
  fresh_device();
  char response[512];
  size_t size = 0;
  uint16_t status = 0;
  char content_type[64] = "";
  assert(esp_claw_portal_handle(0, "/claw?from=panel", NULL, 0, response, sizeof response,
                                &size, &status, content_type, sizeof content_type));
  assert(status == 200 && strstr(response, ":8080/") && strstr(content_type, "text/html"));
  /* The redirect needs room for itself; the portal never truncates. */
  assert(!esp_claw_portal_handle(0, "/claw", NULL, 0, response, 16, &size, &status,
                                 content_type, sizeof content_type));

  cJSON *json = NULL;
  assert(portal(1, "/api/esp-claw/pairing/start", "{}", &json, &status));
  assert(status == 200 && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "ok")));
  cJSON_Delete(json);
  assert(portal(1, "/api/esp-claw/pairing/start", "{}", NULL, &status) && status == 429);
  char body[64];
  snprintf(body, sizeof body, "{\"code\":\"%06d\"}", (atoi(s_display.code) + 1) % 1000000);
  assert(portal(1, "/api/esp-claw/pairing/confirm", body, NULL, &status) && status == 403);
  snprintf(body, sizeof body, "{\"code\":\"%s\"}", s_display.code);
  assert(portal(1, "/api/esp-claw/pairing/confirm", body, &json, &status) && status == 200);
  assert(esp_claw_pairing_token_valid(cJSON_GetObjectItemCaseSensitive(json, "token")->valuestring));
  cJSON_Delete(json);
  assert(portal(1, "/api/esp-claw/pairing/confirm", body, NULL, &status) && status == 409);

  static const char *const retired[] = {
    "/esp-claw", "/api/esp-claw/config", "/api/esp-claw/binding/status",
    "/api/esp-claw/binding/start", "/api/esp-claw/binding/cancel",
    "/api/esp-claw/binding/authorize", "/api/esp-claw/binding/commit",
  };
  for (size_t i = 0; i < sizeof retired / sizeof retired[0]; i++) {
    assert(!portal(0, retired[i], NULL, NULL, NULL));
    assert(!portal(1, retired[i], with_token("{}"), NULL, NULL));
  }
}

/* Cancelling a code takes only the pairing lock, which nothing holds across
 * flash I/O: it works while the provider's save holds the other lock. */
static void test_cancel_does_not_wait_for_the_provider_save(void) {
  fresh_device();
  assert(start_pairing() == ESP_OK);
  /* The provider lock was created first (esp_claw_init). */
  s_mutexes[0].held = 1;
  const unsigned hides = s_display.hides;
  esp_claw_pairing_cancel();
  assert(s_display.hides == hides + 1);
  s_mutexes[0].held = 0;
}

static void test_portal_cancels_only_its_own_session(void) {
  fresh_device();
  uint16_t status = 0;
  cJSON *json = NULL;
  char body[64];
  assert(portal(1, "/api/esp-claw/pairing/start", "{}", &json, &status) && status == 200);
  const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "session"));
  assert(id && strlen(id) == 32);
  snprintf(body, sizeof body, "{\"session\":\"%s\"}", id);
  cJSON_Delete(json);
  const unsigned hides = s_display.hides;
  assert(portal(1, "/api/esp-claw/pairing/cancel", "{}", NULL, &status) && status == 409);
  assert(s_display.hides == hides);
  assert(portal(1, "/api/esp-claw/pairing/cancel", body, NULL, &status) && status == 200);
  assert(s_display.hides == hides + 1);
  assert(portal(1, "/api/esp-claw/pairing/start", "{}", NULL, &status) && status == 429);
  wait_ms(ESP_CLAW_PAIRING_START_INTERVAL_MS);
  assert(portal(1, "/api/esp-claw/pairing/start", "{}", NULL, &status) && status == 200);
  assert(portal(1, "/api/esp-claw/pairing/cancel", body, NULL, &status) && status == 409);
  assert(s_display.hides == hides + 1);
  esp_claw_pairing_cancel();
}

int main(void) {
  test_portal_cancels_only_its_own_session();
  test_pairing_code_rules();
  test_failed_codes_lock_pairing_out();
  test_provider_selection();
  test_portal_routes();
  test_cancel_does_not_wait_for_the_provider_save();
  puts("esp_claw: 6 behavioral tests passed");
  return 0;
}
