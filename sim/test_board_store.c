/* Save through the production NVS worker, then reboot into fresh process-local
 * store state. Only the fake NVS partitions survive the simulated power cycle. */
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "board_internal.h"
#include "board_automation.h"
#include "board_rules.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "mosaico_shared.h"
#include "nvs.h"
#include "nvs_flash.h"

typedef struct {
  char key[16];
  uint8_t kind; /* 1=blob, 2=u8, 3=u32, 4=str */
  uint8_t u8;
  uint32_t u32;
  size_t size;
  unsigned char data[sizeof(rule_book_t)];
} kv_t;

typedef struct {
  char part[16];
  char ns[16];
  kv_t entries[16];
} ns_slot_t;

static struct {
  unsigned char blob[4096];
  size_t size;
  char key[16];
  atomic_uint commits;
  ns_slot_t spaces[8];
} *N;

static enum { NVS_NO_FAULT, NVS_INIT_FAULT, NVS_OPEN_FAULT, NVS_ERASE_FAULT,
              NVS_COMMIT_FAULT } s_nvs_fault;

struct host_queue { pthread_mutex_t mutex; pthread_cond_t changed; size_t size, capacity, count, head; unsigned char data[]; };
static SemaphoreHandle_t semaphore(StaticSemaphore_t *s, unsigned count) { pthread_mutex_init(&s->mutex, NULL); pthread_cond_init(&s->changed, NULL); s->count = count; return s; }
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *s) { return semaphore(s, 1); }
SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *s) { return semaphore(s, 0); }
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait) { pthread_mutex_lock(&s->mutex); while (!s->count && wait) pthread_cond_wait(&s->changed, &s->mutex); bool ready = s->count > 0; if (ready) s->count--; pthread_mutex_unlock(&s->mutex); return ready; }
BaseType_t xSemaphoreGive(SemaphoreHandle_t s) { pthread_mutex_lock(&s->mutex); s->count++; pthread_cond_signal(&s->changed); pthread_mutex_unlock(&s->mutex); return pdTRUE; }
QueueHandle_t xQueueCreate(UBaseType_t capacity, UBaseType_t size) { QueueHandle_t q = calloc(1, sizeof *q + capacity * size); assert(q); pthread_mutex_init(&q->mutex, NULL); pthread_cond_init(&q->changed, NULL); q->size = size; q->capacity = capacity; return q; }
BaseType_t xQueueSend(QueueHandle_t q, const void *data, TickType_t wait) { (void)wait; pthread_mutex_lock(&q->mutex); bool space = q->count < q->capacity; if (space) { memcpy(q->data + ((q->head + q->count) % q->capacity) * q->size, data, q->size); q->count++; pthread_cond_signal(&q->changed); } pthread_mutex_unlock(&q->mutex); return space; }
BaseType_t xQueueReceive(QueueHandle_t q, void *data, TickType_t wait) { pthread_mutex_lock(&q->mutex); while (!q->count && wait) pthread_cond_wait(&q->changed, &q->mutex); bool ready = q->count > 0; if (ready) { memcpy(data, q->data + q->head * q->size, q->size); q->head = (q->head + 1) % q->capacity; q->count--; } pthread_mutex_unlock(&q->mutex); return ready; }
void vQueueDelete(QueueHandle_t q) { pthread_mutex_destroy(&q->mutex); pthread_cond_destroy(&q->changed); free(q); }
static struct { void (*entry)(void *); void *arg; pthread_t thread; } T;
static void *worker(void *arg) { (void)arg; T.entry(T.arg); return NULL; }
BaseType_t xTaskCreatePinnedToCore(void (*entry)(void *), const char *name, uint32_t stack, void *arg, UBaseType_t priority, TaskHandle_t *out, BaseType_t core) { (void)name; (void)stack; (void)priority; (void)core; T.entry = entry; T.arg = arg; *out = &T.thread; return pthread_create(&T.thread, NULL, worker, NULL) == 0 ? pdPASS : pdFALSE; }
void vTaskDelete(TaskHandle_t task) { (void)task; pthread_exit(NULL); }
void *heap_caps_malloc(size_t size, uint32_t caps) { (void)caps; return malloc(size); }
void heap_caps_free(void *ptr) { free(ptr); }
const char *esp_err_to_name(esp_err_t err) { (void)err; return "host error"; }

esp_err_t nvs_flash_init_partition(const char *part) {
  assert(part && !strcmp(part, "sysmeta"));
  return s_nvs_fault == NVS_INIT_FAULT ? ESP_FAIL : ESP_OK;
}

esp_err_t nvs_flash_deinit(void) { return ESP_OK; }

esp_err_t nvs_flash_erase(void) {
  for (size_t i = 0; i < sizeof N->spaces / sizeof N->spaces[0]; i++) {
    if (!strcmp(N->spaces[i].part, "nvs"))
      memset(&N->spaces[i], 0, sizeof N->spaces[i]);
  }
  N->size = 0;
  return ESP_OK;
}

static ns_slot_t *find_space(const char *part, const char *ns, bool create) {
  for (unsigned i = 0; i < 8; i++) {
    if (!strcmp(N->spaces[i].part, part) && !strcmp(N->spaces[i].ns, ns))
      return &N->spaces[i];
  }
  if (!create) return NULL;
  for (unsigned i = 0; i < 8; i++) {
    if (!N->spaces[i].part[0]) {
      snprintf(N->spaces[i].part, sizeof N->spaces[i].part, "%s", part);
      snprintf(N->spaces[i].ns, sizeof N->spaces[i].ns, "%s", ns);
      return &N->spaces[i];
    }
  }
  assert(0 && "no free NVS namespace slot");
  return NULL;
}

static kv_t *find_kv(nvs_handle_t handle, const char *key, bool create) {
  assert(handle >= 10 && handle < 18);
  ns_slot_t *s = &N->spaces[handle - 10];
  for (unsigned i = 0; i < 16; i++) {
    if (s->entries[i].kind && !strcmp(s->entries[i].key, key))
      return &s->entries[i];
  }
  if (!create) return NULL;
  for (unsigned i = 0; i < 16; i++) {
    if (!s->entries[i].kind) {
      snprintf(s->entries[i].key, sizeof s->entries[i].key, "%s", key);
      return &s->entries[i];
    }
  }
  assert(0 && "no free NVS kv slot");
  return NULL;
}

esp_err_t nvs_open_from_partition(const char *part, const char *name,
                                  nvs_open_mode_t mode, nvs_handle_t *out) {
  if (s_nvs_fault == NVS_OPEN_FAULT && !strcmp(part, "sysmeta")) return ESP_FAIL;
  ns_slot_t *s = find_space(part, name, mode == NVS_READWRITE);
  if (!s) return ESP_ERR_NVS_NOT_FOUND;
  *out = (nvs_handle_t)(10 + (s - N->spaces));
  return ESP_OK;
}

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out) {
  if (!strcmp(name, "mosaico_product")) {
    *out = 2;
    return ESP_OK;
  }
  return nvs_open_from_partition("nvs", name, mode, out);
}

void nvs_close(nvs_handle_t handle) { (void)handle; }

esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *out, size_t *size) {
  if (handle == 2) {
    if (!N->size || strcmp(key, N->key)) return ESP_ERR_NVS_NOT_FOUND;
    if (out) { assert(*size >= N->size); memcpy(out, N->blob, N->size); }
    *size = N->size;
    return ESP_OK;
  }
  kv_t *e = find_kv(handle, key, false);
  if (!e || e->kind != 1) return ESP_ERR_NVS_NOT_FOUND;
  if (out) {
    if (*size < e->size) return ESP_ERR_NVS_INVALID_LENGTH;
    memcpy(out, e->data, e->size);
  }
  *size = e->size;
  return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *data, size_t size) {
  if (handle == 2) {
    assert(size <= sizeof N->blob);
    memcpy(N->blob, data, size);
    N->size = size;
    snprintf(N->key, sizeof N->key, "%s", key);
    return ESP_OK;
  }
  kv_t *e = find_kv(handle, key, true);
  assert(size <= sizeof e->data);
  e->kind = 1;
  e->size = size;
  memcpy(e->data, data, size);
  return ESP_OK;
}

esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *out) {
  if (handle < 10) return ESP_ERR_NVS_NOT_FOUND;
  kv_t *e = find_kv(handle, key, false);
  if (!e || e->kind != 2) return ESP_ERR_NVS_NOT_FOUND;
  *out = e->u8;
  return ESP_OK;
}

esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value) {
  if (handle < 10) return ESP_OK;
  kv_t *e = find_kv(handle, key, true);
  e->kind = 2;
  e->u8 = value;
  return ESP_OK;
}

esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t *out) {
  kv_t *e = find_kv(handle, key, false);
  if (!e || e->kind != 3) return ESP_ERR_NVS_NOT_FOUND;
  *out = e->u32;
  return ESP_OK;
}

esp_err_t nvs_set_u32(nvs_handle_t handle, const char *key, uint32_t value) {
  kv_t *e = find_kv(handle, key, true);
  e->kind = 3;
  e->u32 = value;
  return ESP_OK;
}

esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out, size_t *length) {
  kv_t *e = find_kv(handle, key, false);
  if (!e || e->kind != 4) return ESP_ERR_NVS_NOT_FOUND;
  if (*length < e->size) {
    *length = e->size;
    return ESP_ERR_NVS_INVALID_LENGTH;
  }
  if (out) memcpy(out, e->data, e->size);
  *length = e->size;
  return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value) {
  kv_t *e = find_kv(handle, key, true);
  const size_t need = strlen(value) + 1;
  assert(need <= sizeof e->data);
  e->kind = 4;
  e->size = need;
  memcpy(e->data, value, need);
  return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key) {
  if (handle == 2) {
    if (N->size && !strcmp(key, N->key)) {
      N->size = 0;
      N->key[0] = '\0';
      return ESP_OK;
    }
    return ESP_ERR_NVS_NOT_FOUND;
  }
  kv_t *e = find_kv(handle, key, false);
  if (!e) return ESP_ERR_NVS_NOT_FOUND;
  memset(e, 0, sizeof *e);
  return ESP_OK;
}

esp_err_t nvs_erase_all(nvs_handle_t handle) {
  assert(handle >= 10 && handle < 18);
  if (s_nvs_fault == NVS_ERASE_FAULT) return ESP_FAIL;
  memset(N->spaces[handle - 10].entries, 0, sizeof N->spaces[handle - 10].entries);
  return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t handle) {
  (void)handle;
  if (s_nvs_fault == NVS_COMMIT_FAULT) return ESP_FAIL;
  atomic_fetch_add_explicit(&N->commits, 1, memory_order_release);
  return ESP_OK;
}

static void wait_for_commit(unsigned target) {
  for (unsigned i = 0; i < 2000 && atomic_load_explicit(&N->commits, memory_order_acquire) < target; i++)
    usleep(1000);
  assert(atomic_load_explicit(&N->commits, memory_order_acquire) >= target);
}

static atomic_int rules_saved;

void board_automation_saved(bool ok) {
  atomic_store(&rules_saved, ok ? 1 : -1);
}

/* Exercise real encoding, queue ownership and restore in distinct processes. */
static void rules_reboot(unsigned step) {
  rule_engine_t engine = {0};
  rule_book_t book = {0};
  size_t bytes = 0;
  int found = board_store_rules_restore(&book, sizeof book, &bytes);
  assert(found == (step != 0));
  assert(rules_load(&engine, found ? &book : NULL, bytes));
  if (step == 0) {
    char reply[RULE_REPLY], when[24];
    bool changed;
    for (int i = 0; i < RULE_CAPACITY; ++i) {
      snprintf(when, sizeof when, "every=%u", (unsigned)i + 10);
      assert(rules_command(&engine, &book, "add", 0, when, "vibrate", reply, &changed) && changed);
      rules_accept(&engine, &book);
    }
    assert(rules_command(&engine, &book, "pause", 2, NULL, NULL, reply, &changed) && changed);
    assert(board_store_rules_save(&book, rules_bytes(&book)));
    for (unsigned i = 0; i < 2000 && !atomic_load(&rules_saved); ++i) usleep(1000);
    assert(atomic_load(&rules_saved) == 1);
  } else {
    assert(bytes == sizeof book && engine.active.count == RULE_CAPACITY);
    assert(engine.runs[0].enabled && !engine.runs[1].enabled && engine.runs[2].enabled);
    assert(board_store_rules_restore(&book, sizeof book - 1, &bytes) == -1);
    if (step == 2) {
      assert(board_store_factory_reset() == ESP_OK);
      assert(board_store_rules_restore(&book, sizeof book, &bytes) == 0);
    }
  }
}

static void boot(unsigned step) {
  assert(!mosaico_board_product_state_save());
  assert(board_store_init());
  uint32_t state = 0, defaults = 7;
  mosaico_board_product_state_t config = { .schema_version = 1, .data = &state, .size = sizeof state, .defaults = &defaults };
  assert(board_store_product_configure("lifecycle-test", &config));
  assert(state == (step == 1 ? 99u : 7u));
  if (step == 0) {
    state = 99; assert(mosaico_board_product_state_save()); state = 123;
    wait_for_commit(1);
  }
  rules_reboot(step);
  _exit(0);
}

static void test_vibe_shared_inheritance(unsigned step) {
  assert(board_store_init());
  if (step == 0) {
    /* Fresh board with Vibe Mode preferences and shared Wi-Fi in sysmeta. */
    nvs_handle_t vp, sh;
    assert(nvs_open_from_partition("sysmeta", "vibe_prefs", NVS_READWRITE, &vp) == ESP_OK);
    assert(nvs_set_u32(vp, "lang", 1u) == ESP_OK);       /* English */
    assert(nvs_set_u32(vp, "brightness", 60u) == ESP_OK);
    assert(nvs_set_u32(vp, "haptics", 0u) == ESP_OK);
    assert(nvs_set_u32(vp, "timeout", 180u) == ESP_OK);  /* 3 min -> 2 min */
    assert(nvs_set_u32(vp, "onboarding", 2u) == ESP_OK); /* DONE */
    assert(nvs_commit(vp) == ESP_OK);

    assert(nvs_open_from_partition("sysmeta", "shared", NVS_READWRITE, &sh) == ESP_OK);
    assert(nvs_set_str(sh, "wifi_ssid", "VibeHome") == ESP_OK);
    assert(nvs_set_str(sh, "wifi_password", "vibe-secret-123") == ESP_OK);
    assert(nvs_set_str(sh, "api_key", "shared-token-xyz") == ESP_OK);
    assert(nvs_commit(sh) == ESP_OK);

    char ssid[33] = {0}, pass[65] = {0}, token[64] = {0};
    assert(board_store_read_shared_wifi(ssid, pass));
    assert(!strcmp(ssid, "VibeHome") && !strcmp(pass, "vibe-secret-123"));
    assert(board_store_shared_wifi_was_synced());
    assert(mosaico_shared_get("wifi_ssid", ssid, sizeof ssid) == ESP_OK && !strcmp(ssid, "VibeHome"));
    assert(mosaico_shared_get("api_key", token, sizeof token) == ESP_OK && !strcmp(token, "shared-token-xyz"));

    unsigned before = atomic_load_explicit(&N->commits, memory_order_acquire);
    mosaico_state_t st = { .bri = 100, .vol = 70, .sounds = true, .haptic_feedback = true };
    assert(board_store_restore(&st));
    assert(st.lang_en == true);
    assert(st.bri == 60u);
    assert(st.haptic_feedback == false);
    assert(st.idle_sleep_minutes == 2u);
    assert(st.skip_next == true);
    wait_for_commit(before + 1);

    /* User adjusts continuous brightness (75%) and sleep (15m) in the app. */
    before = atomic_load_explicit(&N->commits, memory_order_acquire);
    st.bri = 75u;
    st.idle_sleep_minutes = 15u;
    board_store_persist(&st);
    wait_for_commit(before + 1);
  } else if (step == 1) {
    /* Next app boot preserves 75% and 15m because Vibe Mode did not change them. */
    mosaico_state_t st = { .bri = 100, .vol = 70, .sounds = true, .haptic_feedback = true };
    assert(board_store_restore(&st));
    assert(st.lang_en == true);
    assert(st.bri == 75u);
    assert(st.haptic_feedback == false);
    assert(st.idle_sleep_minutes == 15u);

    /* User enters Vibe Mode and switches to Chinese (2), 40% brightness, 0s (never) timeout, haptics on (1). */
    nvs_handle_t vp;
    assert(nvs_open_from_partition("sysmeta", "vibe_prefs", NVS_READWRITE, &vp) == ESP_OK);
    assert(nvs_set_u32(vp, "lang", 2u) == ESP_OK);
    assert(nvs_set_u32(vp, "brightness", 40u) == ESP_OK);
    assert(nvs_set_u32(vp, "haptics", 1u) == ESP_OK);
    assert(nvs_set_u32(vp, "timeout", 0u) == ESP_OK);
    assert(nvs_commit(vp) == ESP_OK);
  } else if (step == 2) {
    /* App inherits the changes made in Vibe Mode, then user switches language back to English in the app. */
    unsigned before = atomic_load_explicit(&N->commits, memory_order_acquire);
    mosaico_state_t st = { .bri = 100, .vol = 70, .sounds = true, .haptic_feedback = false };
    assert(board_store_restore(&st));
    assert(st.lang_en == false);
    assert(st.bri == 40u);
    assert(st.haptic_feedback == true);
    assert(st.idle_sleep_minutes == 255u);
    wait_for_commit(before + 1);

    before = atomic_load_explicit(&N->commits, memory_order_acquire);
    st.lang_en = true;
    board_store_persist(&st);
    wait_for_commit(before + 1);

    nvs_handle_t vp;
    uint32_t lang = 0;
    assert(nvs_open_from_partition("sysmeta", "vibe_prefs", NVS_READONLY, &vp) == ESP_OK);
    assert(nvs_get_u32(vp, "lang", &lang) == ESP_OK && lang == 1u);

    assert(board_store_write_shared_wifi("AppNetwork", "app-pass-890"));
    char ssid[33] = {0}, pass[65] = {0};
    assert(board_store_read_shared_wifi(ssid, pass));
    assert(!strcmp(ssid, "AppNetwork") && !strcmp(pass, "app-pass-890"));
    assert(board_store_write_shared_wifi("SecondNet", "second-pass-123"));
    board_wifi_profile_t profiles[BOARD_WIFI_REMEMBERED_MAX] = {0};
    assert(board_store_read_shared_wifi_profiles(profiles) == 3u);
    assert(!strcmp(profiles[0].ssid, "SecondNet") && !strcmp(profiles[0].password, "second-pass-123"));
    assert(!strcmp(profiles[1].ssid, "AppNetwork") && !strcmp(profiles[1].password, "app-pass-890"));
    assert(!strcmp(profiles[2].ssid, "VibeHome") && !strcmp(profiles[2].password, "vibe-secret-123"));

    /* Promoting #3 ("VibeHome") moves it to slot 0 and updates shared wifi_ssid. */
    assert(board_store_promote_shared_wifi("VibeHome"));
    assert(board_store_read_shared_wifi_profiles(profiles) == 3u);
    assert(!strcmp(profiles[0].ssid, "VibeHome") && !strcmp(profiles[0].password, "vibe-secret-123"));
    assert(!strcmp(profiles[1].ssid, "SecondNet"));
    assert(!strcmp(profiles[2].ssid, "AppNetwork"));
    assert(board_store_read_shared_wifi(ssid, pass) && !strcmp(ssid, "VibeHome"));

    /* Removing an inactive network ("SecondNet") preserves #1 ("VibeHome") and #3 ("AppNetwork"). */
    assert(board_store_remove_shared_wifi("SecondNet", false));
    assert(board_store_read_shared_wifi_profiles(profiles) == 2u);
    assert(!strcmp(profiles[0].ssid, "VibeHome") && !strcmp(profiles[1].ssid, "AppNetwork"));
    assert(board_store_read_shared_wifi(ssid, pass) && !strcmp(ssid, "VibeHome"));

    /* Removing the active network with clear_active_shared=true clears shared/wifi_ssid
     * while keeping remaining remembered network ("AppNetwork") in sysmeta/wifi! */
    assert(board_store_remove_shared_wifi("VibeHome", true));
    assert(board_store_read_shared_wifi_profiles(profiles) == 1u);
    assert(!strcmp(profiles[0].ssid, "AppNetwork"));

    /* Clearing shared Wi-Fi removes all wifi credentials while keeping user shared keys. */
    assert(board_store_clear_shared_wifi());
    assert(!board_store_read_shared_wifi(ssid, pass));
    char kept[64] = {0};
    assert(mosaico_shared_get("api_key", kept, sizeof kept) == ESP_OK &&
           !strcmp(kept, "shared-token-xyz"));

    assert(board_store_factory_reset() == ESP_OK);
    assert(!board_store_read_shared_wifi(ssid, pass));
  }
  _exit(0);
}

static void test_reset_reports_shared_nvs_failures(void) {
  assert(board_store_factory_reset() == ESP_OK);
  assert(!find_space("sysmeta", "vibe_prefs", false));
  nvs_handle_t prefs, recovery;
  assert(nvs_open_from_partition("sysmeta", "vibe_prefs", NVS_READWRITE, &prefs) == ESP_OK);
  assert(nvs_open_from_partition("sysmeta", "recovery", NVS_READWRITE, &recovery) == ESP_OK);
  assert(nvs_set_u32(recovery, "boot_state", 1) == ESP_OK);
  assert(board_store_set_provisioned(true));
  for (int fault = NVS_INIT_FAULT; fault <= NVS_COMMIT_FAULT; fault++) {
    assert(nvs_set_u32(prefs, "onboarding", 2) == ESP_OK);
    assert(board_store_write_shared_wifi("OldNetwork", "old-password"));
    s_nvs_fault = fault;
    assert(board_store_factory_reset() == ESP_FAIL);
    s_nvs_fault = NVS_NO_FAULT;
    assert(board_store_get_provisioned());
    char ssid[33], password[65];
    assert(board_store_read_shared_wifi(ssid, password));
    assert(!strcmp(ssid, "OldNetwork"));
  }
  assert(board_store_factory_reset() == ESP_OK);
  assert(board_store_factory_reset() == ESP_OK);
  assert(!board_store_get_provisioned());
  mosaico_state_t fresh = {0};
  assert(!board_vibe_shared_merge_state(&fresh, false, false, 0, NULL));
  assert(!fresh.skip_next);
  char ssid[33], password[65];
  assert(!board_store_read_shared_wifi(ssid, password));
  uint32_t boot_state;
  assert(nvs_get_u32(recovery, "boot_state", &boot_state) == ESP_OK && boot_state == 1);
}

static void simulate_reboot(unsigned step) { pid_t child = fork(); assert(child >= 0); if (!child) boot(step); int status; assert(waitpid(child, &status, 0) == child); assert(WIFEXITED(status) && WEXITSTATUS(status) == 0); }
static void simulate_vibe_step(unsigned step) { pid_t child = fork(); assert(child >= 0); if (!child) test_vibe_shared_inheritance(step); int status; assert(waitpid(child, &status, 0) == child); assert(WIFEXITED(status) && WEXITSTATUS(status) == 0); }
int main(void) {
  N = mmap(NULL, sizeof *N, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0); assert(N != MAP_FAILED); memset(N, 0, sizeof *N);
  simulate_reboot(0); simulate_reboot(1); /* Valid saved value survives a fresh process. */
  ns_slot_t *mosaico_ns = find_space("nvs", "mosaico", false);
  assert(mosaico_ns != NULL);
  bool corrupted = false;
  for (unsigned i = 0; i < 16; i++) {
    if (mosaico_ns->entries[i].kind == 1 && mosaico_ns->entries[i].key[0] == 'p' &&
        mosaico_ns->entries[i].size > 0) {
      mosaico_ns->entries[i].data[mosaico_ns->entries[i].size - 1] ^= 1;
      corrupted = true;
      break;
    }
  }
  assert(corrupted);
  simulate_reboot(2); /* Corrupt payload falls back to defaults. */
  memset(N, 0, sizeof *N);
  simulate_vibe_step(0);
  simulate_vibe_step(1);
  simulate_vibe_step(2);
  memset(N, 0, sizeof *N);
  test_reset_reports_shared_nvs_failures();
  munmap(N, sizeof *N); puts("board store: queued product snapshot & Vibe Mode shared inheritance PASS"); return 0;
}
