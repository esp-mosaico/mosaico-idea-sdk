/* Behavior tests of the real Wi-Fi owner (components/mosaico_board/src/
 * board_network.c): provisioning, station changes and reconnect policy, run
 * on the host against a fake radio, event loop, timer and tasks. The ESP-IDF
 * headers are sim/network_host; nothing of board_network.c is stubbed.
 *
 * The fake radio has one access point, "home", that accepts one password; a
 * station configuration set while storage is RAM never reaches "flash", which
 * is what a reboot would join. Events the owner posts, and the radio's own,
 * queue until the test pumps them into the owner's handler, in order. */
#include <arpa/inet.h>
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "board_internal.h"
#include "board_network_internal.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"

ESP_EVENT_DEFINE_BASE(WIFI_EVENT);
ESP_EVENT_DEFINE_BASE(IP_EVENT);

/* ── Event loop ─────────────────────────────────────────────────── */
enum { QUEUE = 128, EVENT_DATA = 256, HANDLERS = 4 };
static pthread_mutex_t s_queue_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { esp_event_base_t base; int32_t id; size_t size; unsigned char data[EVENT_DATA]; }
    s_queue[QUEUE];
static unsigned s_head, s_tail;
static struct { esp_event_base_t base; esp_event_handler_t handler; void *arg; } s_handlers[HANDLERS];
static unsigned s_cleanup_done_events;
static unsigned s_cleanup_settled;
static bool s_in_event_handler;

esp_err_t esp_event_loop_create_default(void) { return ESP_OK; }
esp_err_t esp_event_post(esp_event_base_t base, int32_t id, const void *data, size_t size,
                         TickType_t wait) {
  if (base == BOARD_NETWORK_EVENTS &&
      (id == BOARD_NETWORK_EVENT_REASSOCIATE ||
       id == BOARD_NETWORK_EVENT_STATION_RECONNECT_TICK)) assert(wait == 0);
  assert(size <= EVENT_DATA);
  pthread_mutex_lock(&s_queue_lock);
  if (s_tail - s_head == QUEUE) {
    pthread_mutex_unlock(&s_queue_lock);
    return ESP_ERR_TIMEOUT;
  }
  s_queue[s_tail % QUEUE].base = base;
  s_queue[s_tail % QUEUE].id = id;
  s_queue[s_tail % QUEUE].size = size;
  if (size) memcpy(s_queue[s_tail % QUEUE].data, data, size);
  s_tail++;
  pthread_mutex_unlock(&s_queue_lock);
  return ESP_OK;
}
esp_err_t esp_event_handler_instance_register(esp_event_base_t base, int32_t id,
                                              esp_event_handler_t handler, void *arg,
                                              esp_event_handler_instance_t *instance) {
  (void)id;
  for (unsigned i = 0; i < HANDLERS; i++) {
    if (!s_handlers[i].handler) {
      s_handlers[i].base = base;
      s_handlers[i].handler = handler;
      s_handlers[i].arg = arg;
      *instance = &s_handlers[i];
      return ESP_OK;
    }
  }
  return ESP_ERR_NO_MEM;
}
esp_err_t esp_event_handler_instance_unregister(esp_event_base_t base, int32_t id,
                                                esp_event_handler_instance_t instance) {
  (void)base; (void)id;
  memset(instance, 0, sizeof s_handlers[0]);
  return ESP_OK;
}

/* Deliver one queued event; returns false when the queue is empty. */
static bool pump_one(void) {
  pthread_mutex_lock(&s_queue_lock);
  if (s_head == s_tail) { pthread_mutex_unlock(&s_queue_lock); return false; }
  unsigned char data[EVENT_DATA];
  const esp_event_base_t base = s_queue[s_head % QUEUE].base;
  const int32_t id = s_queue[s_head % QUEUE].id;
  const size_t size = s_queue[s_head % QUEUE].size;
  memcpy(data, s_queue[s_head % QUEUE].data, size);
  s_head++;
  pthread_mutex_unlock(&s_queue_lock);
  if (base == BOARD_NETWORK_EVENTS && id == BOARD_NETWORK_EVENT_CLEANUP_DONE)
    s_cleanup_done_events++;
  for (unsigned i = 0; i < HANDLERS; i++) {
    if (s_handlers[i].handler && s_handlers[i].base == base) {
      s_in_event_handler = true;
      s_handlers[i].handler(s_handlers[i].arg, base, id, size ? data : NULL);
      s_in_event_handler = false;
    }
  }
  return true;
}

/* Deliver every queued event, including those the delivery posts. */
static void pump(void) {
  while (pump_one()) {}
}

/* ── Clock and the owner's periodic watchdog ────────────────────── */
static int64_t s_now_us = 1000000;
static esp_timer_create_args_t s_timer;
int64_t esp_timer_get_time(void) { return s_now_us; }
esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out) {
  s_timer = *args;
  *out = (esp_timer_handle_t)&s_timer;
  return ESP_OK;
}
esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t period_us) {
  (void)timer; (void)period_us; return ESP_OK;
}
esp_err_t esp_timer_stop(esp_timer_handle_t timer) { (void)timer; return ESP_OK; }
esp_err_t esp_timer_delete(esp_timer_handle_t timer) { (void)timer; return ESP_OK; }

/* Let time pass in 250 ms watchdog periods, delivering what each posts. */
static void advance_ms(unsigned ms) {
  for (unsigned t = 0; t < ms; t += 250) {
    s_now_us += 250000;
    if (s_timer.callback) s_timer.callback(s_timer.arg);
    pump();
  }
}

/* ── FreeRTOS ───────────────────────────────────────────────────── */
struct host_semaphore { pthread_mutex_t lock; pthread_cond_t cond; int count, max; };
static SemaphoreHandle_t semaphore(int initial, int max) {
  SemaphoreHandle_t s = calloc(1, sizeof *s);
  pthread_mutex_init(&s->lock, NULL);
  pthread_cond_init(&s->cond, NULL);
  s->count = initial;
  s->max = max;
  return s;
}
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return semaphore(1, 1); }
SemaphoreHandle_t xSemaphoreCreateBinary(void) { return semaphore(0, 1); }
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait_ms) {
  pthread_mutex_lock(&s->lock);
  unsigned waited = 0;
  while (s->count == 0 && (wait_ms == portMAX_DELAY || waited < wait_ms)) {
    pthread_mutex_unlock(&s->lock);
    usleep(1000);
    waited++;
    pthread_mutex_lock(&s->lock);
  }
  const bool taken = s->count > 0;
  if (taken) s->count--;
  pthread_mutex_unlock(&s->lock);
  return taken ? pdTRUE : pdFALSE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s) {
  pthread_mutex_lock(&s->lock);
  if (s->count < s->max) s->count++;
  pthread_mutex_unlock(&s->lock);
  return pdTRUE;
}

struct host_task { pthread_t thread; TaskFunction_t fn; void *arg; volatile int suspended; };
static __thread struct host_task *s_current_task;
static void *task_main(void *arg) {
  struct host_task *task = arg;
  s_current_task = task;
  task->fn(task->arg);
  return NULL;
}
BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char *name, uint32_t stack,
                                           void *arg, UBaseType_t priority, TaskHandle_t *out,
                                           BaseType_t core, uint32_t caps) {
  (void)name; (void)stack; (void)priority; (void)core; (void)caps;
  struct host_task *task = calloc(1, sizeof *task);
  task->fn = fn;
  task->arg = arg;
  if (pthread_create(&task->thread, NULL, task_main, task) != 0) return pdFAIL;
  if (out) *out = task;
  return pdPASS;
}
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return s_current_task; }
void vTaskSuspend(TaskHandle_t task) {
  assert(task == NULL);
  s_current_task->suspended = 1;
  pthread_exit(NULL);
}
eTaskState eTaskGetState(TaskHandle_t task) { return task->suspended ? eSuspended : eRunning; }
void vTaskDeleteWithCaps(TaskHandle_t task) { pthread_join(task->thread, NULL); free(task); }
void vTaskDelay(TickType_t ticks) { usleep(ticks * 1000u); }
TickType_t xTaskGetTickCount(void) { return (TickType_t)(s_now_us / 1000); }

/* Deliver events until the provisioning cleanup task has reported. */
static void settle_cleanup(void) {
  const unsigned want = s_cleanup_settled + 1u;
  for (int i = 0; i < 2000 && s_cleanup_done_events < want; i++) {
    pump();
    if (s_cleanup_done_events >= want) break;
    usleep(1000);
  }
  assert(s_cleanup_done_events >= want);
  s_cleanup_settled = s_cleanup_done_events;
  pump();
}

/* ── The radio ──────────────────────────────────────────────────── */
static struct {
  bool started, associated, connect_pending;
  wifi_mode_t mode;
  wifi_storage_t storage;
  wifi_config_t active, flash, ap;
  char world_password[65];      /* what "home" accepts */
  unsigned connects, disconnects, fail_connects;
  unsigned fail_connect_not_started;
  unsigned fail_start_once;
  bool fail_flash_nvs_space;
  bool clear_ram_sta_on_stop;
  int ap_sta_count;
  bool fail_ap_sta_list;
  unsigned dhcps_stops, dhcps_starts;
} W;

static uint32_t s_prng = 0x12345678u;
uint32_t esp_random(void) {
  s_prng = s_prng * 1664525u + 1013904223u;
  return s_prng;
}
void esp_fill_random(void *buf, size_t len) {
  uint8_t *p = buf;
  for (size_t i = 0; i < len; i++) p[i] = (uint8_t)(esp_random() >> 16);
}

static struct {
  bool has_entries;
  bool in_progress;
  bool stop_pending;
  unsigned starts, stops;
  unsigned busy_once;
  uint32_t generation;
} S;

static void post_wifi(int32_t id, const void *data, size_t size) {
  (void)esp_event_post(WIFI_EVENT, id, data, size, 0);
}
static void post_disconnected(uint8_t reason) {
  wifi_event_sta_disconnected_t event = { .reason = reason };
  post_wifi(WIFI_EVENT_STA_DISCONNECTED, &event, sizeof event);
}

esp_err_t esp_wifi_init(const wifi_init_config_t *config) { (void)config; return ESP_OK; }
esp_err_t esp_wifi_deinit(void) { return ESP_OK; }
esp_err_t esp_wifi_set_mode(wifi_mode_t mode) {
  const wifi_mode_t prev = W.mode;
  W.mode = mode;
  if (W.started) {
    const bool had_ap = prev == WIFI_MODE_AP || prev == WIFI_MODE_APSTA;
    const bool has_ap = mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA;
    if (!had_ap && has_ap) post_wifi(WIFI_EVENT_AP_START, NULL, 0);
    if (had_ap && !has_ap) post_wifi(WIFI_EVENT_AP_STOP, NULL, 0);
  }
  return ESP_OK;
}
esp_err_t esp_wifi_get_mode(wifi_mode_t *mode) { *mode = W.mode; return ESP_OK; }
esp_err_t esp_wifi_start(void) {
  if (W.fail_start_once) { W.fail_start_once--; return ESP_FAIL; }
  W.started = true;
  if (W.mode == WIFI_MODE_STA || W.mode == WIFI_MODE_APSTA) post_wifi(WIFI_EVENT_STA_START, NULL, 0);
  if (W.mode == WIFI_MODE_AP || W.mode == WIFI_MODE_APSTA) post_wifi(WIFI_EVENT_AP_START, NULL, 0);
  return ESP_OK;
}
esp_err_t esp_wifi_stop(void) {
  if (!W.started) return ESP_ERR_WIFI_NOT_STARTED;
  W.started = W.associated = W.connect_pending = false;
  if (W.clear_ram_sta_on_stop && W.storage == WIFI_STORAGE_RAM) {
    memset(&W.active, 0, sizeof W.active);
  }
  return ESP_OK;
}
esp_err_t esp_wifi_set_storage(wifi_storage_t storage) { W.storage = storage; return ESP_OK; }
esp_err_t esp_wifi_set_config(wifi_interface_t iface, wifi_config_t *config) {
  if (W.storage == WIFI_STORAGE_FLASH && W.fail_flash_nvs_space) {
    return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
  }
  if (iface == WIFI_IF_AP) { W.ap = *config; return ESP_OK; }
  W.active = *config;
  if (W.storage == WIFI_STORAGE_FLASH) W.flash = *config;
  return ESP_OK;
}
esp_err_t esp_wifi_get_config(wifi_interface_t iface, wifi_config_t *config) {
  *config = iface == WIFI_IF_AP ? W.ap : W.active;
  return ESP_OK;
}
esp_err_t esp_wifi_connect(void) {
  assert(s_in_event_handler);
  W.connects++;
  if (W.fail_connect_not_started) { W.fail_connect_not_started--; return ESP_ERR_WIFI_NOT_STARTED; }
  if (W.fail_connects) { W.fail_connects--; return ESP_FAIL; }
  W.connect_pending = true;
  return ESP_OK;
}
esp_err_t esp_wifi_disconnect(void) {
  assert(s_in_event_handler);
  W.disconnects++;
  const bool was_busy = W.associated || W.connect_pending;
  W.connect_pending = false;
  if (!was_busy) return ESP_ERR_WIFI_NOT_CONNECT;
  W.associated = false;
  post_disconnected(8);          /* ASSOC_LEAVE */
  return ESP_OK;
}
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *info) {
  if (!W.associated) return ESP_ERR_WIFI_NOT_CONNECT;
  memset(info, 0, sizeof *info);
  memcpy(info->ssid, W.active.sta.ssid, sizeof W.active.sta.ssid);
  info->rssi = -40;
  return ESP_OK;
}
esp_err_t esp_wifi_ap_get_sta_list(wifi_sta_list_t *sta) {
  if (!sta) return ESP_ERR_INVALID_ARG;
  if (W.fail_ap_sta_list) return ESP_FAIL;
  memset(sta, 0, sizeof *sta);
  sta->num = W.ap_sta_count;
  return ESP_OK;
}
esp_err_t esp_wifi_set_ps(wifi_ps_type_t type) { (void)type; return ESP_OK; }
esp_err_t esp_wifi_get_ps(wifi_ps_type_t *type) { *type = WIFI_PS_MIN_MODEM; return ESP_OK; }
esp_err_t esp_wifi_scan_start(const void *config, bool block) { (void)config; (void)block; return ESP_OK; }

/* The access point answers the pending connect: an address for the right
 * password, a handshake timeout (15) otherwise. */
static void radio_answer(void) {
  if (!W.connect_pending) return;
  W.connect_pending = false;
  if (!strcmp((const char *)W.active.sta.ssid, "home") &&
      !strcmp((const char *)W.active.sta.password, W.world_password)) {
    W.associated = true;
    ip_event_got_ip_t got = {0};
    got.ip_info.ip.addr = 0x6401a8c0;             /* 192.168.1.100 */
    (void)esp_event_post(IP_EVENT, IP_EVENT_STA_GOT_IP, &got, sizeof got, 0);
  } else {
    post_disconnected(15);
  }
  pump();
}

/* ── Netif, MAC, heap ───────────────────────────────────────────── */
struct host_netif { int unused; };
static struct host_netif s_sta_netif, s_ap_netif;
static bool s_netifs_created;
esp_err_t esp_netif_init(void) { return ESP_OK; }
esp_netif_t *esp_netif_get_handle_from_ifkey(const char *key) {
  if (!s_netifs_created) return NULL;
  return !strcmp(key, "WIFI_STA_DEF") ? &s_sta_netif : &s_ap_netif;
}
esp_netif_t *esp_netif_create_default_wifi_sta(void) { s_netifs_created = true; return &s_sta_netif; }
esp_netif_t *esp_netif_create_default_wifi_ap(void) { s_netifs_created = true; return &s_ap_netif; }
void esp_netif_destroy_default_wifi(void *netif) { (void)netif; s_netifs_created = false; }
esp_err_t esp_netif_get_ip_info(esp_netif_t *netif, esp_netif_ip_info_t *info) {
  (void)netif;
  memset(info, 0, sizeof *info);
  info->ip.addr = 0x0104a8c0;                     /* 192.168.4.1 */
  info->netmask.addr = 0x00ffffff;
  return ESP_OK;
}
esp_err_t esp_netif_set_ip_info(esp_netif_t *netif, const esp_netif_ip_info_t *info) {
  (void)netif; (void)info; return ESP_OK;
}
esp_err_t esp_netif_set_dns_info(esp_netif_t *netif, esp_netif_dns_type_t type,
                                 esp_netif_dns_info_t *dns) {
  (void)netif; (void)type; (void)dns; return ESP_OK;
}
esp_err_t esp_netif_str_to_ip4(const char *text, esp_ip4_addr_t *out) {
  if (!text || !out) return ESP_ERR_INVALID_ARG;
  struct in_addr addr = {0};
  if (inet_pton(AF_INET, text, &addr) != 1) return ESP_ERR_INVALID_ARG;
  out->addr = addr.s_addr;
  return ESP_OK;
}
esp_err_t esp_netif_dhcps_get_status(esp_netif_t *netif, esp_netif_dhcp_status_t *status) {
  (void)netif; *status = ESP_NETIF_DHCP_STARTED; return ESP_OK;
}
esp_err_t esp_netif_dhcps_start(esp_netif_t *netif) { (void)netif; W.dhcps_starts++; return ESP_OK; }
esp_err_t esp_netif_dhcps_stop(esp_netif_t *netif) { (void)netif; W.dhcps_stops++; return ESP_OK; }
esp_err_t esp_netif_dhcps_option(esp_netif_t *netif, esp_netif_dhcp_option_mode_t mode,
                                 esp_netif_dhcp_option_id_t id, void *value, uint32_t length) {
  (void)netif; (void)mode; (void)id; (void)value; (void)length; return ESP_OK;
}
esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type) {
  (void)type;
  const uint8_t fixed[6] = {0x30, 0xed, 0xa0, 0xf4, 0x50, 0xf0};
  memcpy(mac, fixed, sizeof fixed);
  return ESP_OK;
}
size_t heap_caps_get_free_size(uint32_t caps) { (void)caps; return 0; }
/* The portal's HTTP server: starts, stops and the product's station page. */
static struct {
  const char *station_home;
  unsigned starts, stops;
  bool running;
  volatile bool hold_stop;      /* the cleanup task waits in httpd_stop() */
  volatile bool stopping;
} H;
esp_err_t httpd_stop(httpd_handle_t handle) {
  (void)handle;
  H.stopping = true;
  while (H.hold_stop) usleep(1000);
  H.stops++;
  H.running = false;
  return ESP_OK;
}

/* ── The rest of the board ──────────────────────────────────────── */
static struct {
  bool provisioned;             /* the NVS marker */
  bool fail_local_nvs;          /* simulates default NVS partition out of space */
  bool shared_wifi_synced;
  char shared_ssid[33];
  char shared_password[65];
  board_wifi_profile_t extra_profiles[BOARD_WIFI_REMEMBERED_MAX];
  size_t extra_profile_count;
  int prov_step;                /* the last step the UI was told */
  unsigned prov_steps;
  int wifi_changes;
  mosaico_wifi_change_result_t wifi_change;
} B;

bool board_store_get_provisioned(void) { return B.provisioned; }
bool board_store_set_provisioned(bool on) {
  if (B.fail_local_nvs) return false;
  B.provisioned = on;
  if (!on) B.shared_wifi_synced = false;
  return true;
}
bool board_store_has_shared_wifi(void) {
  return B.shared_ssid[0] != '\0' || B.extra_profile_count > 0u;
}
size_t board_store_read_shared_wifi_profiles(
    board_wifi_profile_t profiles[BOARD_WIFI_REMEMBERED_MAX]) {
  memset(profiles, 0, sizeof(board_wifi_profile_t) * BOARD_WIFI_REMEMBERED_MAX);
  size_t count = 0;
  if (B.shared_ssid[0]) {
    memcpy(profiles[0].ssid, B.shared_ssid, sizeof B.shared_ssid);
    memcpy(profiles[0].password, B.shared_password, sizeof B.shared_password);
    count = 1;
  }
  for (size_t i = 0; i < B.extra_profile_count && count < BOARD_WIFI_REMEMBERED_MAX; i++) {
    if (strcmp(B.extra_profiles[i].ssid, B.shared_ssid) != 0) {
      profiles[count++] = B.extra_profiles[i];
    }
  }
  if (count > 0) B.shared_wifi_synced = true;
  return count;
}
bool board_store_read_shared_wifi(char ssid[33], char password[65]) {
  board_wifi_profile_t profiles[BOARD_WIFI_REMEMBERED_MAX] = {0};
  if (board_store_read_shared_wifi_profiles(profiles) == 0) {
    memset(ssid, 0, 33);
    memset(password, 0, 65);
    return false;
  }
  memcpy(ssid, profiles[0].ssid, 33);
  memcpy(password, profiles[0].password, 65);
  return true;
}
bool board_store_write_shared_wifi(const char *ssid, const char *password) {
  if (!ssid || !ssid[0]) return false;
  snprintf(B.shared_ssid, sizeof B.shared_ssid, "%s", ssid);
  snprintf(B.shared_password, sizeof B.shared_password, "%s", password ? password : "");
  B.shared_wifi_synced = true;
  return true;
}
bool board_store_remove_shared_wifi(const char *ssid, bool clear_active_shared) {
  if (!ssid || !ssid[0]) return board_store_clear_shared_wifi();
  if (strcmp(B.shared_ssid, ssid) == 0 || clear_active_shared) {
    memset(B.shared_ssid, 0, sizeof B.shared_ssid);
    memset(B.shared_password, 0, sizeof B.shared_password);
  }
  for (size_t i = 0; i < B.extra_profile_count; i++) {
    if (strcmp(B.extra_profiles[i].ssid, ssid) == 0) {
      for (size_t j = i; j + 1 < B.extra_profile_count; j++) {
        B.extra_profiles[j] = B.extra_profiles[j + 1];
      }
      memset(&B.extra_profiles[--B.extra_profile_count], 0, sizeof B.extra_profiles[0]);
      break;
    }
  }
  B.shared_wifi_synced = true;
  return true;
}
bool board_store_promote_shared_wifi(const char *ssid) {
  if (!ssid || !ssid[0]) return false;
  if (strcmp(B.shared_ssid, ssid) == 0) return true;
  for (size_t i = 0; i < B.extra_profile_count; i++) {
    if (strcmp(B.extra_profiles[i].ssid, ssid) == 0) {
      board_wifi_profile_t prev = {0};
      snprintf(prev.ssid, sizeof prev.ssid, "%s", B.shared_ssid);
      snprintf(prev.password, sizeof prev.password, "%s", B.shared_password);
      snprintf(B.shared_ssid, sizeof B.shared_ssid, "%s", B.extra_profiles[i].ssid);
      snprintf(B.shared_password, sizeof B.shared_password, "%s", B.extra_profiles[i].password);
      if (prev.ssid[0]) {
        B.extra_profiles[i] = prev;
      }
      B.shared_wifi_synced = true;
      return true;
    }
  }
  return false;
}
bool board_store_clear_shared_wifi(void) {
  memset(B.shared_ssid, 0, sizeof B.shared_ssid);
  memset(B.shared_password, 0, sizeof B.shared_password);
  memset(B.extra_profiles, 0, sizeof B.extra_profiles);
  B.extra_profile_count = 0;
  B.shared_wifi_synced = true;
  return true;
}
bool board_store_shared_wifi_was_synced(void) { return B.shared_wifi_synced; }
void board_post_prov_step(uint8_t step, const char *detail) {
  (void)detail;
  B.prov_step = step;
  B.prov_steps++;
}
void board_post_wifi_change(uint8_t result) {
  B.wifi_changes++;
  B.wifi_change = (mosaico_wifi_change_result_t)result;
}
void board_voice_network_changed(bool online) { (void)online; }
uint32_t board_ui_clock_ms(void) { return (uint32_t)(s_now_us / 1000); }
bool mosaico_board_post_product_event(const mosaico_product_event_t *event) { (void)event; return true; }
void mosaico_product_event_init(mosaico_product_event_t *event, mosaico_product_event_type_t type,
                                uint32_t timestamp_ms) {
  memset(event, 0, sizeof *event);
  event->type = type;
  (void)timestamp_ms;
}
bool mosaico_product_event_set_payload(mosaico_product_event_t *event, const void *payload,
                                       size_t payload_size) {
  (void)event; (void)payload; (void)payload_size; return true;
}
bool mosaico_board_clock_snapshot(mosaico_board_clock_snapshot_t *out) {
  memset(out, 0, sizeof *out); return true;
}
bool board_mdns_start(const char *hostname, const char *instance) {
  (void)hostname; (void)instance; return true;
}
void board_mdns_stop(void) {}
bool board_prov_dns_start(uint32_t ap_ip_be) { (void)ap_ip_be; return true; }
void board_prov_dns_stop(void) {}
bool board_prov_http_configure(const mosaico_board_portal_config_t *portal) { (void)portal; return true; }
void board_prov_http_reset(void) {}
const char *board_prov_http_ap_prefix(void) { return "Mosaico"; }
bool board_prov_http_start(httpd_handle_t *server) {
  static int server_token;
  if (*server) return true;
  *server = &server_token;
  H.starts++;
  H.running = true;
  return true;
}
const char *board_prov_http_station_home(void) { return H.station_home; }
/* Scan cache stub: defaults to pre-populated so legacy provisioning tests skip
 * pre-scan, while user-scan tests can exercise real in-progress / busy states. */
void board_prov_scan_init(void) {}
bool board_prov_scan_has_entries(void) { return S.has_entries; }
void board_prov_scan_release(void) { S.in_progress = false; }
bool board_prov_scan_in_progress(void) { return S.in_progress; }
bool board_prov_scan_stop_pending(void) { return S.stop_pending; }
void board_prov_scan_clear_stop_pending(void) { S.stop_pending = false; }
void board_prov_scan_request(void) {}
esp_err_t board_prov_scan_start_station(void) {
  assert(s_in_event_handler);
  if (S.in_progress || S.stop_pending) return ESP_ERR_INVALID_STATE;
  if (W.connect_pending || S.busy_once) {
    if (S.busy_once) S.busy_once--;
    return ESP_ERR_WIFI_STATE;
  }
  S.in_progress = true;
  S.starts++;
  return ESP_OK;
}
provision_scan_cache_t board_prov_scan_snapshot(void) { return (provision_scan_cache_t){0}; }
uint32_t board_prov_scan_generation(void) { return S.generation; }
void board_prov_scan_prescan(void) {}
void board_prov_scan_stop(void) {
  if (!S.in_progress) return;
  S.in_progress = false;
  S.stops++;
}
board_prov_scan_done_t board_prov_scan_done(const wifi_event_sta_scan_done_t *event) {
  (void)event;
  if (S.stop_pending) {
    S.stop_pending = false;
    return BOARD_PROV_SCAN_STOP_DRAINED;
  }
  if (!S.in_progress) return BOARD_PROV_SCAN_IGNORED;
  S.in_progress = false;
  if (++S.generation == 0u) S.generation = 1u;
  return BOARD_PROV_SCAN_FINISHED;
}

/* ── Helpers ────────────────────────────────────────────────────── */
static mosaico_board_network_state_t state(void) {
  mosaico_board_network_snapshot_t snapshot;
  assert(mosaico_board_network_snapshot(&snapshot));
  return snapshot.state;
}
static portal_state_t portal(void) { return board_network_portal_status_snapshot().state; }
static bool flash_is(const char *ssid, const char *password) {
  return !strcmp((const char *)W.flash.sta.ssid, ssid) &&
         !strcmp((const char *)W.flash.sta.password, password);
}
static void set_flash(const char *ssid, const char *password) {
  memset(&W.flash, 0, sizeof W.flash);
  snprintf((char *)W.flash.sta.ssid, sizeof W.flash.sta.ssid, "%s", ssid);
  snprintf((char *)W.flash.sta.password, sizeof W.flash.sta.password, "%s", password);
}

/* A board whose Wi-Fi flash holds `ssid`/`password` (empty: none), booted. */
static void boot(const char *ssid, const char *password, bool provisioned) {
  if (board_network_ready()) {
    assert(board_network_shutdown());
    pump();
  }
  memset(&W, 0, sizeof W);
  memset(&S, 0, sizeof S);
  S.has_entries = true;
  memset(&B, 0, sizeof B);
  const char *station_home = H.station_home;
  memset(&H, 0, sizeof H);
  H.station_home = station_home;
  memset(s_handlers, 0, sizeof s_handlers);
  s_head = s_tail = 0;
  s_cleanup_done_events = 0;
  s_cleanup_settled = 0;
  set_flash(ssid, password);
  W.active = W.flash;
  snprintf(W.world_password, sizeof W.world_password, "home-password");
  B.provisioned = provisioned;
  assert(board_network_init(NULL));
  pump();                                       /* STA_START: joins if verified */
  radio_answer();
}

/* Open the setup portal and wait for its credentials. */
static void open_setup(void) {
  board_prov_start();
  pump();                                       /* SoftAP up, services announced */
  assert(board_network_accepting_credentials());
  assert(B.prov_step == 0 && W.mode == WIFI_MODE_AP);
}

/* Submit through the owner's public API, as the portal and the device
 * keyboard do, then let the 250 ms acknowledgement hold pass. */
static void submit(const char *ssid, const char *password) {
  assert(mosaico_board_network_connect_request(ssid, password) == ESP_OK);
  pump();
  advance_ms(500);
}

static void lose_connection(void) {
  W.associated = W.connect_pending = false;
  post_disconnected(200);
  pump();
}

static void fill_event_queue(void) {
  while (esp_event_post(BOARD_NETWORK_EVENTS, -100, NULL, 0, 0) == ESP_OK) {}
  assert(s_tail - s_head == QUEUE);
}

/* ── Tests ──────────────────────────────────────────────────────── */
/* A verified network is joined at boot. */
static void test_boot_joins_the_verified_network(void) {
  boot("home", "home-password", true);
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE && W.connects == 1);
  boot("home", "home-password", false);         /* never verified: not joined */
  assert(W.connects == 0 && state() == MOSAICO_BOARD_NETWORK_OFFLINE);
}

/* Ordinary reconnects wait 1, 2, 4, 8, 16, then at most 30 seconds. Only a
 * received address resets the delay, even after esp_wifi_connect succeeds. */
static void test_station_reconnect_backoff_and_reset(void) {
  /* Run beyond the 32-bit millisecond range as on a long-lived device. */
  s_now_us = (int64_t)UINT32_MAX * 1000 + 500000;
  boot("home", "home-password", true);
  snprintf(W.world_password, sizeof W.world_password, "router-unavailable");
  lose_connection();
  const unsigned waits[] = {1000, 2000, 4000, 8000, 16000, 30000, 30000};
  for (unsigned i = 0; i < sizeof waits / sizeof waits[0]; i++) {
    const unsigned before = W.connects;
    /* Duplicate disconnects cannot accelerate or postpone a scheduled retry. */
    advance_ms(waits[i] - 250);
    post_disconnected(200);
    pump();
    assert(W.connects == before && !W.connect_pending);
    advance_ms(250);
    assert(W.connects == before + 1 && W.connect_pending);
    radio_answer();
    assert(state() == MOSAICO_BOARD_NETWORK_CONNECTING);
  }
  snprintf(W.world_password, sizeof W.world_password, "home-password");
  advance_ms(30000);
  radio_answer();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);
  const unsigned before = W.connects;
  lose_connection();
  advance_ms(750);
  assert(W.connects == before);
  advance_ms(250);
  assert(W.connects == before + 1);
  radio_answer();
  (void)esp_event_post(BOARD_NETWORK_EVENTS,
                       BOARD_NETWORK_EVENT_STATION_RECONNECT_TICK, NULL, 0, 0);
  pump();                                      /* stale tick after GOT_IP */
  assert(W.connects == before + 1 && W.associated);
}

/* A rejected driver call emits no disconnect; the owner must schedule its
 * next attempt itself, using the same increasing delay. */
static void test_station_reconnect_retries_driver_errors(void) {
  boot("home", "home-password", true);
  W.fail_connects = 2;
  lose_connection();
  advance_ms(1000);
  assert(W.connects == 2 && !W.connect_pending);
  advance_ms(1750);
  assert(W.connects == 2);
  advance_ms(250);
  assert(W.connects == 3 && !W.connect_pending);
  advance_ms(3750);
  assert(W.connects == 3);
  advance_ms(250);
  assert(W.connects == 4 && W.connect_pending);
  radio_answer();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);
}

/* Timer posting is nonblocking under queue pressure, retries a failed post,
 * and coalesces ticks while the event loop is busy. */
static void test_station_reconnect_recovers_from_a_full_event_queue(void) {
  boot("home", "home-password", true);
  lose_connection();
  fill_event_queue();
  s_now_us += 1000000;
  s_timer.callback(s_timer.arg);
  assert(W.connects == 1);
  pump();
  for (unsigned i = 0; i < QUEUE * 2; i++) s_timer.callback(s_timer.arg);
  assert(s_tail - s_head == 1);
  pump();
  assert(W.connects == 2);
  radio_answer();
}

/* Setup and station-change own their existing connect schedules, even if
 * they preempt a pending ordinary reconnect. */
static void test_station_reconnect_yields_to_radio_changes(void) {
  boot("home", "home-password", true);
  lose_connection();
  board_prov_start();
  s_timer.callback(s_timer.arg);                /* tick queues after setup */
  pump();
  assert(board_network_accepting_credentials());
  advance_ms(5000);
  assert(W.connects == 1 && W.mode == WIFI_MODE_AP);
  board_prov_stop();
  pump();
  settle_cleanup();
  assert(W.connects == 2);
  radio_answer();

  lose_connection();
  submit("home", "wrong-password");
  assert(W.connects == 3);                    /* change starts immediately */
  radio_answer();
  assert(W.connects == 4);                    /* its own immediate retry */
  radio_answer();
  assert(W.connects == 5);                    /* previous network restored */
  radio_answer();
  advance_ms(5000);
  assert(W.connects == 5 && state() == MOSAICO_BOARD_NETWORK_ONLINE);
}

/* A caller's reason is copied and bounded, duplicate requests coalesce, and
 * no driver operation happens until the owner handles the request. */
static void test_reassociation_runs_only_on_the_owner(void) {
  boot("home", "home-password", true);
  char reason[128];
  memset(reason, 'x', sizeof reason - 1);
  reason[sizeof reason - 1] = '\0';
  for (unsigned i = 0; i < 20; i++) board_network_reassociate(reason);
  assert(W.disconnects == 0 && W.associated && W.connects == 1);
  assert(s_tail - s_head == 1);
  assert(s_queue[s_head % QUEUE].id == BOARD_NETWORK_EVENT_REASSOCIATE);
  const size_t copied = s_queue[s_head % QUEUE].size;
  assert(copied > 0 && copied < sizeof reason);
  reason[0] = 'y';
  assert(s_queue[s_head % QUEUE].data[0] == 'x');
  assert(s_queue[s_head % QUEUE].data[copied - 1] == '\0');
  pump();
  assert(W.disconnects == 1 && W.connects == 1 && !W.associated);
  advance_ms(1000);
  assert(W.connects == 2);
  radio_answer();

  /* A failed post releases admission so a later request still works. */
  fill_event_queue();
  board_network_reassociate(NULL);
  assert(W.disconnects == 1);
  pump();
  board_network_reassociate(NULL);
  pump();
  assert(W.disconnects == 2);
  advance_ms(1000);
  radio_answer();
}

/* The phase check belongs to delivery: setup or a station change queued
 * first may take the radio before a voice request reaches the owner. */
static void test_reassociation_respects_radio_ownership(void) {
  boot("home", "home-password", true);
  board_prov_start();
  board_network_reassociate("setup starts first");
  pump();
  assert(board_network_accepting_credentials() && W.disconnects == 0);

  boot("home", "home-password", true);
  assert(mosaico_board_network_connect_request("home", "home-password") == ESP_OK);
  board_network_reassociate("station change starts first");
  pump();
  assert(W.disconnects == 1);                /* only the station change */
  radio_answer();

  mosaico_board_network_session_ap_t session = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  assert(mosaico_board_network_session_ap_open(&session) == ESP_OK);
  board_network_reassociate("session AP owns radio");
  pump();
  assert(W.disconnects == 1 && !W.associated && W.mode == WIFI_MODE_AP);
  assert(mosaico_board_network_session_ap_close(session) == ESP_OK);
  pump();
  radio_answer();
  assert(W.disconnects == 1 && W.associated);

  board_network_reassociate("shutdown before delivery");
  assert(board_network_shutdown());
  pump();
  const unsigned connects = W.connects;
  advance_ms(1000);                             /* old timer callbacks */
  assert(W.connects == connects);
  const unsigned queued = s_tail;
  board_network_reassociate("owner is stopped");
  assert(s_tail == queued && W.disconnects == 1);
}

/* First setup: the credentials are verified by an address before the setup
 * reports success, and only then does the provisioned marker return. */
static void test_setup_succeeds_after_an_address(void) {
  boot("", "", false);
  open_setup();
  submit("home", "home-password");
  assert(state() == MOSAICO_BOARD_NETWORK_CONNECTING && !B.provisioned);
  assert(W.mode == WIFI_MODE_STA && flash_is("home", "home-password"));
  radio_answer();
  assert(B.provisioned && B.prov_step == 3 && portal() == PORTAL_STATE_SUCCESS);
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);
  /* The success hold ends in cleanup; the station stays joined. */
  advance_ms(91000);
  settle_cleanup();
  assert(!board_network_accepting_credentials() && state() == MOSAICO_BOARD_NETWORK_ONLINE);
}

/* A wrong password is retried once, then setup fails and brings the SoftAP
 * back for another try; the marker stays cleared. */
static void test_setup_failure_reopens_the_portal(void) {
  boot("", "", false);
  open_setup();
  submit("home", "wrong-password");
  radio_answer();                               /* attempt 1: handshake timeout */
  assert(B.prov_step != 4 && W.connects == 1);
  advance_ms(3250);                             /* the 3 s retry */
  assert(W.connects == 2);
  radio_answer();                               /* attempt 2 */
  assert(B.prov_step == 4 && portal() == PORTAL_STATE_FAILED);
  assert(state() == MOSAICO_BOARD_NETWORK_FAILED && !B.provisioned);
  assert(!board_network_accepting_credentials());
  advance_ms(500);                              /* the SoftAP comes back */
  assert(board_network_accepting_credentials() && W.mode == WIFI_MODE_AP);
  submit("home", "home-password");
  radio_answer();
  assert(B.provisioned && portal() == PORTAL_STATE_SUCCESS);
}

/* Cancelling setup on a provisioned device returns to its network. */
static void test_cancel_returns_to_the_verified_network(void) {
  boot("home", "home-password", true);
  open_setup();
  const unsigned before = W.connects;
  board_prov_stop();
  pump();
  settle_cleanup();
  assert(!board_network_accepting_credentials() && W.connects == before + 1);
  radio_answer();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE && flash_is("home", "home-password"));
}

/* Outside setup, new credentials are a station change: a wrong password
 * restores and rejoins the previous network, which flash never lost. */
static void test_station_change_wrong_password_restores(void) {
  boot("home", "home-password", true);
  submit("home", "typo-password");
  assert(!board_network_accepting_credentials());
  radio_answer();                               /* attempt 1 */
  radio_answer();                               /* the retry */
  assert(B.wifi_changes == 1 && B.wifi_change == MOSAICO_WIFI_CHANGE_FAILED);
  assert(flash_is("home", "home-password") && W.storage == WIFI_STORAGE_FLASH);
  radio_answer();                               /* the rejoin */
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);
}

/* The router's password changed: the new one is saved once it works. */
static void test_station_change_saves_a_working_password(void) {
  boot("home", "home-password", true);
  snprintf(W.world_password, sizeof W.world_password, "rotated-password");
  submit("home", "rotated-password");
  assert(flash_is("home", "home-password"));   /* not yet */
  radio_answer();
  assert(B.wifi_change == MOSAICO_WIFI_CHANGE_CONNECTED);
  assert(flash_is("home", "rotated-password") && B.provisioned);
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);
  /* One change at a time: the owner took the first; a second now runs. */
  assert(mosaico_board_network_connect_request("home", "rotated-password") == ESP_OK);
  assert(mosaico_board_network_connect_request("home", "rotated-password") ==
         ESP_ERR_INVALID_STATE);
  pump();
}

/* Setup started during a station change restores first, then opens. */
static void test_setup_preempts_a_station_change(void) {
  boot("home", "home-password", true);
  submit("home", "another-password");
  board_prov_start();
  pump();
  assert(B.wifi_change == MOSAICO_WIFI_CHANGE_FAILED);
  assert(flash_is("home", "home-password") && W.storage == WIFI_STORAGE_FLASH);
  assert(board_network_accepting_credentials());
}

/* Invalid credentials never reach the owner. */
static void test_invalid_credentials_are_refused(void) {
  boot("home", "home-password", true);
  assert(mosaico_board_network_connect_request("home", "short") == ESP_ERR_INVALID_ARG);
  assert(mosaico_board_network_connect_request("", "long-enough") == ESP_ERR_INVALID_ARG);
  assert(mosaico_board_network_connect_request(NULL, "x") == ESP_ERR_INVALID_ARG);
  pump();
  assert(B.wifi_changes == 0 && W.connects == 1);
}

/* A product with a station page: the server comes up with the address,
 * survives a successful setup, and comes back after a cancelled one. */
static void test_station_page_follows_the_address(void) {
  H.station_home = "/esp-claw";
  boot("home", "home-password", true);
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE && H.running && H.starts == 1);
  open_setup();                                 /* setup reuses the server */
  assert(H.starts == 1 && H.running);
  board_prov_stop();
  pump();
  settle_cleanup();
  radio_answer();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);
  assert(H.stops == 1 && H.running && H.starts == 2);

  boot("", "", false);                          /* first setup */
  assert(!H.running);
  open_setup();
  submit("home", "home-password");
  radio_answer();
  advance_ms(91000);
  settle_cleanup();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE && H.running);
  assert(H.starts == 1 && H.stops == 0);        /* the setup server itself */

  /* The station joins while the cancelled setup's cleanup is still stopping
   * the server (the driver rejoins on its own): the address arrives during
   * cleanup, so the server comes back when cleanup ends. */
  boot("home", "home-password", true);
  open_setup();
  H.hold_stop = true;
  board_prov_stop();
  pump();
  for (int i = 0; i < 2000 && !H.stopping; i++) usleep(1000);
  assert(H.stopping);
  W.connect_pending = true;
  radio_answer();                               /* GOT_IP during cleanup */
  assert(H.starts == 1 && state() == MOSAICO_BOARD_NETWORK_ONLINE);
  H.hold_stop = false;
  settle_cleanup();
  assert(H.running && H.starts == 2);

  /* Without a station page nothing serves once setup ends. */
  H.station_home = NULL;
  boot("home", "home-password", true);
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE && !H.running && H.starts == 0);
  boot("", "", false);
  open_setup();
  submit("home", "home-password");
  radio_answer();
  advance_ms(91000);
  settle_cleanup();
  assert(!H.running && H.stops == 1);
}

/* A board already configured in Vibe Mode inherits its shared Wi-Fi at boot,
 * tracks Vibe Mode password changes, exports verified app changes, and
 * clears Wi-Fi if forgotten in Vibe Mode. */
static void test_vibe_mode_shared_wifi_inheritance(void) {
  if (board_network_ready()) {
    assert(board_network_shutdown());
    pump();
  }
  memset(&W, 0, sizeof W);
  memset(&S, 0, sizeof S);
  S.has_entries = true;
  memset(&B, 0, sizeof B);
  memset(s_handlers, 0, sizeof s_handlers);
  s_head = s_tail = 0;
  s_cleanup_done_events = 0;
  s_cleanup_settled = 0;
  snprintf(W.world_password, sizeof W.world_password, "home-password");
  snprintf(B.shared_ssid, sizeof B.shared_ssid, "home");
  snprintf(B.shared_password, sizeof B.shared_password, "home-password");
  assert(board_network_init(NULL));
  assert(B.provisioned && flash_is("home", "home-password"));
  pump();
  radio_answer();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE && W.connects == 1);

  /* User rotates password in the app: shared Wi-Fi is updated too. */
  snprintf(W.world_password, sizeof W.world_password, "app-updated-pass");
  submit("home", "app-updated-pass");
  radio_answer();
  assert(!strcmp(B.shared_ssid, "home") &&
         !strcmp(B.shared_password, "app-updated-pass"));

  /* User forgets Wi-Fi in Vibe Mode: next app boot clears stale flash Wi-Fi. */
  assert(board_network_shutdown());
  pump();
  memset(B.shared_ssid, 0, sizeof B.shared_ssid);
  memset(B.shared_password, 0, sizeof B.shared_password);
  memset(s_handlers, 0, sizeof s_handlers);
  s_head = s_tail = 0;
  s_cleanup_done_events = 0;
  s_cleanup_settled = 0;
  W.connects = 0;
  assert(board_network_init(NULL));
  assert(!B.provisioned && !board_network_has_credentials());
  pump();
  assert(W.connects == 0 && state() == MOSAICO_BOARD_NETWORK_OFFLINE);

  /* Multi-Wi-Fi auto-switching: primary "office" fails twice, automatically
   * switches to remembered "home", connects, and promotes "home" to primary. */
  assert(board_network_shutdown());
  pump();
  memset(&W, 0, sizeof W);
  memset(&S, 0, sizeof S);
  S.has_entries = true;
  memset(&B, 0, sizeof B);
  memset(s_handlers, 0, sizeof s_handlers);
  s_head = s_tail = 0;
  s_cleanup_done_events = 0;
  s_cleanup_settled = 0;
  snprintf(W.world_password, sizeof W.world_password, "home-password");
  snprintf(B.shared_ssid, sizeof B.shared_ssid, "office");
  snprintf(B.shared_password, sizeof B.shared_password, "office-password");
  snprintf(B.extra_profiles[0].ssid, sizeof B.extra_profiles[0].ssid, "home");
  snprintf(B.extra_profiles[0].password, sizeof B.extra_profiles[0].password, "home-password");
  B.extra_profile_count = 1;
  assert(board_network_init(NULL));
  assert(flash_is("office", "office-password"));
  pump();
  radio_answer(); /* attempt 1 on "office" fails */
  assert(state() == MOSAICO_BOARD_NETWORK_CONNECTING);
  advance_ms(1000);
  radio_answer(); /* attempt 2 on "office" fails -> auto-switches to "home" */
  assert(flash_is("home", "home-password"));
  advance_ms(1000);
  radio_answer(); /* attempt 1 on "home" succeeds! */
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE &&
         !strcmp(B.shared_ssid, "home") &&
         !strcmp(B.shared_password, "home-password"));
}

static void test_mdns_name_is_stable_across_networks(void) {
  char initial[64], next[64], small[2] = {'x', 'y'};
  boot("home", "home-password", true);
  assert(mosaico_board_network_mdns_hostname(initial, sizeof initial));
  assert(initial[0] != '\0');
  assert(!mosaico_board_network_mdns_hostname(NULL, 64));
  assert(!mosaico_board_network_mdns_hostname(small, 0));
  assert(!mosaico_board_network_mdns_hostname(small, 1));
  assert(small[0] == '\0' && small[1] == 'y');
  boot("office", "office-password", true);
  assert(mosaico_board_network_mdns_hostname(next, sizeof next));
  assert(strcmp(initial, next) == 0);
}

/* User Wi-Fi scan must run on the owner event loop, drain an offline failing
 * STA connection instead of failing with ESP_ERR_WIFI_STATE, suppress
 * background reconnect during the scan, and resume reconnect when done. */
static void test_user_scan_runs_on_owner_and_drains_offline_reconnect(void) {
  boot("home", "home-password", true);
  snprintf(W.world_password, sizeof W.world_password, "router-offline");
  lose_connection();
  advance_ms(1000);                             /* reconnect attempt in flight */
  assert(W.connect_pending && !W.associated);
  const unsigned connects_before = W.connects;

  /* Public call only enqueues; no radio call happens on the caller thread. */
  assert(mosaico_board_network_scan_request() == ESP_OK);
  assert(mosaico_board_network_scan_request() == ESP_OK); /* coalesced */
  assert(S.starts == 0 && W.disconnects == 0);

  /* Delivering the event drains the dead STA attempt and starts the scan. */
  pump();
  assert(W.disconnects == 1 && !W.connect_pending);
  assert(S.starts == 1 && S.in_progress);

  /* Ordinary reconnect stays paused while the scan runs. */
  advance_ms(2000);
  assert(W.connects == connects_before);

  /* Finishing the scan bumps the scan generation and resumes ordinary
   * reconnect cleanly (2 s backoff after the first failed attempt). */
  const uint32_t gen_before = mosaico_board_network_scan_generation();
  wifi_event_sta_scan_done_t done = { .status = 0 };
  post_wifi(WIFI_EVENT_SCAN_DONE, &done, sizeof done);
  pump();
  assert(!S.in_progress);
  assert(mosaico_board_network_scan_generation() != gen_before);
  advance_ms(2000);
  assert(W.connects == connects_before + 1);
  radio_answer();
}

/* An online station must never be disconnected just to serve a Wi-Fi scan. */
static void test_user_scan_online_never_disconnects(void) {
  boot("home", "home-password", true);
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);
  S.busy_once = 1;
  assert(mosaico_board_network_scan_request() == ESP_OK);
  pump();
  assert(W.disconnects == 0 && W.associated && S.starts == 0);
  advance_ms(250);
  assert(W.disconnects == 0 && W.associated && S.starts == 1 && S.in_progress);
  wifi_event_sta_scan_done_t done = { .status = 0 };
  post_wifi(WIFI_EVENT_SCAN_DONE, &done, sizeof done);
  pump();
  assert(!S.in_progress && W.associated);
}

/* A user scan requested while provisioning cleanup is draining runs as soon as
 * cleanup completes instead of being silently dropped. */
static void test_user_scan_during_cleanup_runs_after_cleanup(void) {
  boot("home", "home-password", true);
  open_setup();
  H.hold_stop = true;
  board_prov_stop();
  pump();
  for (int i = 0; i < 2000 && !H.stopping; i++) usleep(1000);
  assert(H.stopping);
  assert(mosaico_board_network_scan_request() == ESP_OK);
  pump();
  assert(S.starts == 0);
  H.hold_stop = false;
  settle_cleanup();
  assert(S.starts == 1 && S.in_progress);
  wifi_event_sta_scan_done_t done = { .status = 0 };
  post_wifi(WIFI_EVENT_SCAN_DONE, &done, sizeof done);
  pump();
}

/* Starting a station change stops any active scan before touching STA. */
static void test_station_change_stops_active_scan(void) {
  boot("home", "home-password", true);
  assert(mosaico_board_network_scan_request() == ESP_OK);
  pump();
  assert(S.in_progress && S.stops == 0);
  submit("home", "home-password");
  assert(S.stops == 1 && !S.in_progress);
  radio_answer();
  assert(B.wifi_change == MOSAICO_WIFI_CHANGE_CONNECTED);
}

/* Switching from pure SoftAP to STA may return ESP_ERR_WIFI_NOT_STARTED before
 * STA_START fires; provisioning must wait without burning connect attempt 1. */
static void test_setup_ap_to_sta_waits_for_sta_start(void) {
  boot("", "", false);
  open_setup();
  /* Both the immediate connect at ACK_HOLD (250 ms) and the next 250 ms
   * watchdog tick return NOT_STARTED until STA_START arrives. */
  W.fail_connect_not_started = 2;
  submit("home", "home-password");
  assert(W.connects == 2 && !W.connect_pending && B.prov_step != 4);
  post_wifi(WIFI_EVENT_STA_START, NULL, 0);
  pump();
  assert(W.connects == 3 && W.connect_pending);
  radio_answer();
  assert(B.provisioned && B.prov_step == 3 && portal() == PORTAL_STATE_SUCCESS);
}

/* Closing a session AP and immediately opening a new one must succeed while
 * CLOSING is still queued, preserve station-restore intent, transition cleanly
 * across non-portal <-> portal modes, do one DHCPS cycle per start, and roll
 * back safely if the superseding OPEN event cannot be queued. */
static void test_session_ap_closing_handoff_and_single_dhcps_pass(void) {
  boot("home", "home-password", true);
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);

  /* Fresh non-portal open performs a single DHCPS stop/start pass. */
  const unsigned stops_before = W.dhcps_stops;
  const unsigned starts_before = W.dhcps_starts;
  mosaico_board_network_session_ap_t s1 = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  mosaico_board_network_session_ap_snapshot_t snap = {0};
  assert(mosaico_board_network_session_ap_open(&s1) == ESP_OK);
  /* Opening while OPENING or READY is still rejected. */
  mosaico_board_network_session_ap_t dup = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  assert(mosaico_board_network_session_ap_open(&dup) == ESP_ERR_INVALID_STATE);
  pump();
  assert(W.dhcps_stops == stops_before + 1u);
  assert(W.dhcps_starts == starts_before + 1u);
  assert(mosaico_board_network_session_ap_snapshot(s1, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY);
  assert(W.mode == WIFI_MODE_AP && W.storage == WIFI_STORAGE_RAM);
  assert(mosaico_board_network_session_ap_open(&dup) == ESP_ERR_INVALID_STATE);
  char s1_ssid[sizeof snap.ssid];
  memcpy(s1_ssid, snap.ssid, sizeof s1_ssid);

  /* Close s1 -> immediately open s2 while s1 is CLOSING (before pump). */
  assert(mosaico_board_network_session_ap_close(s1) == ESP_OK);
  assert(mosaico_board_network_session_ap_snapshot(s1, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSING);
  mosaico_board_network_session_ap_t s2 = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  assert(mosaico_board_network_session_ap_open(&s2) == ESP_OK);
  assert(s2 != s1);
  assert(mosaico_board_network_session_ap_snapshot(s1, &snap) == ESP_ERR_NOT_FOUND);
  assert(mosaico_board_network_session_ap_snapshot(s2, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_OPENING);
  const unsigned stops_before_s2 = W.dhcps_stops;
  const unsigned starts_before_s2 = W.dhcps_starts;
  pump();
  assert(W.dhcps_stops == stops_before_s2 + 1u);
  assert(W.dhcps_starts == starts_before_s2 + 1u);
  assert(mosaico_board_network_session_ap_snapshot(s2, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY);
  assert(strcmp(snap.ssid, s1_ssid) != 0);
  assert(memcmp(W.ap.ap.ssid, snap.ssid, strlen(snap.ssid)) == 0);

  /* Cross-mode CLOSING handoff: non-portal (s2) -> immediate portal (p1). */
  assert(mosaico_board_network_session_ap_close(s2) == ESP_OK);
  mosaico_board_network_session_ap_t p1 = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  assert(mosaico_board_network_portal_ap_open(&p1) == ESP_OK);
  pump();
  radio_answer();
  assert(mosaico_board_network_session_ap_snapshot(p1, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY);
  assert(W.mode == WIFI_MODE_APSTA && H.running);
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);

  /* Cross-mode CLOSING handoff: portal (p1) -> immediate non-portal (s3). */
  assert(mosaico_board_network_session_ap_close(p1) == ESP_OK);
  mosaico_board_network_session_ap_t s3 = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  assert(mosaico_board_network_session_ap_open(&s3) == ESP_OK);
  pump();
  assert(mosaico_board_network_session_ap_snapshot(s3, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY);
  assert(W.mode == WIFI_MODE_AP && !H.running);

  /* Rollback when superseding a CLOSING session fails to post OPEN: s3 stays
   * CLOSING and its already-queued CLOSE still restores the station cleanly. */
  assert(mosaico_board_network_session_ap_close(s3) == ESP_OK);
  fill_event_queue();
  mosaico_board_network_session_ap_t s4 = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  assert(mosaico_board_network_session_ap_open(&s4) == ESP_ERR_TIMEOUT);
  assert(s4 == MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID);
  assert(mosaico_board_network_session_ap_snapshot(s3, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSING);
  pump();
  radio_answer();
  assert(mosaico_board_network_session_ap_snapshot(s3, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSED);
  assert(W.mode == WIFI_MODE_STA && W.storage == WIFI_STORAGE_FLASH);
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);

  /* Stale AP_START race: open s_stale, run ONLY start_session_ap(s_stale) so
   * its WIFI_EVENT_AP_START sits queued ahead of CLOSE(s_stale) and OPEN(s_next);
   * s_stale's AP_START must NOT prematurely mark s_next READY before s_next is
   * actually configured on the radio! */
  mosaico_board_network_session_ap_t s_stale = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  mosaico_board_network_session_ap_t s_next = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  assert(mosaico_board_network_session_ap_open(&s_stale) == ESP_OK);
  assert(pump_one()); /* runs OPEN(s_stale) -> queues WIFI_EVENT_AP_START */
  assert(mosaico_board_network_session_ap_close(s_stale) == ESP_OK);
  assert(mosaico_board_network_session_ap_open(&s_next) == ESP_OK);
  assert(pump_one()); /* delivers stale AP_START from s_stale */
  assert(mosaico_board_network_session_ap_snapshot(s_next, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_OPENING);
  pump();             /* runs skipped CLOSE(s_stale) -> OPEN(s_next) -> fresh AP_START */
  assert(mosaico_board_network_session_ap_snapshot(s_next, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY);
  assert(memcmp(W.ap.ap.ssid, snap.ssid, strlen(snap.ssid)) == 0);
  assert(mosaico_board_network_session_ap_close(s_next) == ESP_OK);
  pump();
  radio_answer();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);
}

/* Non-portal Session AP waits for DHCP IP assignment before raising
 * client_count, and keeps client_count non-zero while another STA remains. */
static void test_session_ap_client_count_waits_for_dhcp_and_remaining_sta(void) {
  boot("home", "home-password", true);
  mosaico_board_network_session_ap_t session = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  mosaico_board_network_session_ap_snapshot_t snap = {0};
  assert(mosaico_board_network_session_ap_open(&session) == ESP_OK);
  pump();
  assert(mosaico_board_network_session_ap_snapshot(session, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY && snap.client_count == 0);

  /* Raw 802.11 association must NOT prematurely flip client_count. */
  W.ap_sta_count = 1;
  wifi_event_ap_staconnected_t joined = { .aid = 1 };
  post_wifi(WIFI_EVENT_AP_STACONNECTED, &joined, sizeof joined);
  pump();
  assert(mosaico_board_network_session_ap_snapshot(session, &snap) == ESP_OK);
  assert(snap.client_count == 0);

  /* DHCP lease assignment flips client_count to 1. */
  ip_event_assigned_ip_to_client_t lease = {
      .esp_netif = &s_ap_netif,
      .ip = { .addr = 0x0204a8c0 },
  };
  assert(esp_event_post(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT,
                        &lease, sizeof lease, 0) == ESP_OK);
  pump();
  assert(mosaico_board_network_session_ap_snapshot(session, &snap) == ESP_OK);
  assert(snap.client_count == 1);

  /* Disconnect of a second STA while 1 STA remains must NOT zero client_count. */
  W.ap_sta_count = 1;
  post_wifi(WIFI_EVENT_AP_STADISCONNECTED, NULL, 0);
  pump();
  assert(mosaico_board_network_session_ap_snapshot(session, &snap) == ESP_OK);
  assert(snap.client_count == 1);

  /* Only when no stations remain does client_count drop to 0. */
  W.ap_sta_count = 0;
  post_wifi(WIFI_EVENT_AP_STADISCONNECTED, NULL, 0);
  pump();
  assert(mosaico_board_network_session_ap_snapshot(session, &snap) == ESP_OK);
  assert(snap.client_count == 0);

  assert(mosaico_board_network_session_ap_close(session) == ESP_OK);
  pump();
  radio_answer();
}

/* Non-portal Session AP stops s_httpd to free port 80, restores station_web
 * on close and on start failure, and shuts down cleanly while active. */
static void test_session_ap_releases_port80_and_restores_on_failure(void) {
  H.station_home = "/esp-claw";
  boot("home", "home-password", true);
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE && H.running && H.starts == 1);

  mosaico_board_network_session_ap_t s1 = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  mosaico_board_network_session_ap_snapshot_t snap = {0};
  assert(mosaico_board_network_session_ap_open(&s1) == ESP_OK);
  pump();
  assert(mosaico_board_network_session_ap_snapshot(s1, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY);
  assert(!H.running && H.stops == 1);

  assert(mosaico_board_network_session_ap_close(s1) == ESP_OK);
  pump();
  radio_answer();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE && H.running && H.starts == 2);

  /* Driver failure during non-portal AP start must still restore STA + httpd. */
  W.fail_start_once = 1;
  mosaico_board_network_session_ap_t s2 = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  assert(mosaico_board_network_session_ap_open(&s2) == ESP_OK);
  pump();
  assert(mosaico_board_network_session_ap_snapshot(s2, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_FAILED);
  assert(snap.error == MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_DRIVER);
  assert(H.stops == 2 && W.mode == WIFI_MODE_STA && W.storage == WIFI_STORAGE_FLASH);
  radio_answer();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE && H.running && H.starts == 3);

  /* board_network_shutdown() while Session AP is active preempts & cleans up. */
  mosaico_board_network_session_ap_t s3 = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  assert(mosaico_board_network_session_ap_open(&s3) == ESP_OK);
  pump();
  assert(board_network_shutdown());
  assert(mosaico_board_network_session_ap_snapshot(s3, &snap) == ESP_OK);
  assert(snap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_PREEMPTED);
  assert(snap.error == MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_SHUTDOWN);
  assert(snap.passphrase[0] == '\0');
  H.station_home = NULL;
}

/* Reproduces 52FA: default NVS (0x200000) is full so nvs.net80211 returns
 * ESP_ERR_NVS_NOT_ENOUGH_SPACE and local mosaico/prov cannot be written,
 * while Vibe Mode's shared sysmeta holds valid Wi-Fi credentials. Boot must
 * fall back to RAM + sysmeta, inherit and join Vibe's Wi-Fi, allow scanning,
 * and survive a Session AP stop/start cycle. */
static void test_vibe_wifi_boot_survives_full_default_nvs(void) {
  if (board_network_ready()) {
    assert(board_network_shutdown());
    pump();
  }
  memset(&W, 0, sizeof W);
  memset(&S, 0, sizeof S);
  S.has_entries = true;
  memset(&B, 0, sizeof B);
  memset(s_handlers, 0, sizeof s_handlers);
  s_head = s_tail = 0;
  s_cleanup_done_events = 0;
  s_cleanup_settled = 0;
  W.fail_flash_nvs_space = true;
  W.clear_ram_sta_on_stop = true;
  B.fail_local_nvs = true;
  snprintf(W.world_password, sizeof W.world_password, "home-password");
  snprintf(B.shared_ssid, sizeof B.shared_ssid, "home");
  snprintf(B.shared_password, sizeof B.shared_password, "home-password");

  assert(board_network_init(NULL));
  assert(!B.provisioned && W.storage == WIFI_STORAGE_RAM);
  assert(board_network_has_credentials());
  pump();
  radio_answer();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE && W.connects == 1);

  /* User Wi-Fi scan still works cleanly while degraded. */
  assert(mosaico_board_network_scan_request() == ESP_OK);
  pump();
  assert(S.starts == 1 && S.in_progress);
  wifi_event_sta_scan_done_t done = { .status = 0 };
  post_wifi(WIFI_EVENT_SCAN_DONE, &done, sizeof done);
  pump();
  assert(!S.in_progress);

  /* Non-portal Session AP stop/start restores remembered RAM STA creds. */
  mosaico_board_network_session_ap_t s1 = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
  assert(mosaico_board_network_session_ap_open(&s1) == ESP_OK);
  pump();
  assert(mosaico_board_network_session_ap_close(s1) == ESP_OK);
  pump();
  radio_answer();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE &&
         !strcmp((const char *)W.active.sta.ssid, "home"));
}

/* On a board whose default NVS is full and Vibe Mode has no Wi-Fi yet,
 * SoftAP provisioning must open in RAM, reject wrong passwords without
 * polluting sysmeta, and persist verified credentials into Vibe sysmeta. */
static void test_provisioning_survives_full_default_nvs_via_vibe_sysmeta(void) {
  if (board_network_ready()) {
    assert(board_network_shutdown());
    pump();
  }
  memset(&W, 0, sizeof W);
  memset(&S, 0, sizeof S);
  S.has_entries = true;
  memset(&B, 0, sizeof B);
  memset(s_handlers, 0, sizeof s_handlers);
  s_head = s_tail = 0;
  s_cleanup_done_events = 0;
  s_cleanup_settled = 0;
  W.fail_flash_nvs_space = true;
  B.fail_local_nvs = true;
  snprintf(W.world_password, sizeof W.world_password, "home-password");

  assert(board_network_init(NULL));
  pump();
  assert(state() == MOSAICO_BOARD_NETWORK_OFFLINE);

  open_setup();
  assert(W.storage == WIFI_STORAGE_RAM);

  /* Wrong password never reaches sysmeta and reopens SoftAP. */
  submit("home", "wrong-password");
  radio_answer();
  advance_ms(3250);
  radio_answer();
  assert(B.prov_step == 4 && B.shared_ssid[0] == '\0');
  advance_ms(500);
  assert(board_network_accepting_credentials());

  /* Correct password connects and persists to Vibe Mode shared sysmeta. */
  submit("home", "home-password");
  radio_answer();
  assert(B.prov_step == 3 && portal() == PORTAL_STATE_SUCCESS);
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);
  assert(!strcmp(B.shared_ssid, "home") &&
         !strcmp(B.shared_password, "home-password"));
  advance_ms(91000);
  settle_cleanup();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);
}

/* On-device keyboard Wi-Fi switch (board_station_change) on a full-default-NVS
 * board must roll back wrong passwords cleanly in RAM and report CONNECTED
 * (not CONNECTED_UNSAVED) when Vibe shared sysmeta persists the new network. */
static void test_station_change_survives_full_default_nvs_via_vibe_sysmeta(void) {
  test_vibe_wifi_boot_survives_full_default_nvs();

  /* Wrong password restores Vibe's "home" in RAM without overwriting sysmeta. */
  submit("home", "wrong-password");
  radio_answer();
  radio_answer();
  assert(B.wifi_change == MOSAICO_WIFI_CHANGE_FAILED);
  assert(!strcmp(B.shared_password, "home-password"));
  radio_answer();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);

  /* Valid rotated password persists to Vibe shared sysmeta -> CONNECTED. */
  snprintf(W.world_password, sizeof W.world_password, "rotated-vibe-pass");
  submit("home", "rotated-vibe-pass");
  radio_answer();
  assert(B.wifi_change == MOSAICO_WIFI_CHANGE_CONNECTED);
  assert(!strcmp(B.shared_ssid, "home") &&
         !strcmp(B.shared_password, "rotated-vibe-pass"));
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);
  assert(board_network_shutdown());
  pump();
}

/* Public remembered/change-status/forget APIs used by Vibe-style in-place
 * Wi-Fi settings without jumping to SoftAP QR. */
static void test_public_remembered_status_and_forget(void) {
  boot("home", "home-password", true);
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);
  assert(mosaico_board_network_is_remembered("home"));
  assert(!mosaico_board_network_is_remembered("unknown"));

  uint32_t seq0 = 0;
  mosaico_board_wifi_change_status_t st = MOSAICO_BOARD_WIFI_CHANGE_NONE;
  assert(mosaico_board_network_change_snapshot(&seq0, &st));

  snprintf(W.world_password, sizeof W.world_password, "new-vibe-pass");
  submit("home", "new-vibe-pass");
  radio_answer();
  uint32_t seq1 = 0;
  assert(mosaico_board_network_change_snapshot(&seq1, &st));
  assert(seq1 == seq0 + 1u && st == MOSAICO_BOARD_WIFI_CHANGE_CONNECTED);

  /* Public multi-Wi-Fi list, promote priority, and per-SSID vs active forget. */
  if (board_network_ready()) {
    assert(board_network_shutdown());
    pump();
  }
  memset(&W, 0, sizeof W);
  memset(&S, 0, sizeof S);
  S.has_entries = true;
  memset(&B, 0, sizeof B);
  memset(s_handlers, 0, sizeof s_handlers);
  s_head = s_tail = 0;
  s_cleanup_done_events = 0;
  s_cleanup_settled = 0;
  snprintf(B.shared_ssid, sizeof B.shared_ssid, "home");
  snprintf(B.shared_password, sizeof B.shared_password, "home-password");
  snprintf(B.extra_profiles[0].ssid, sizeof B.extra_profiles[0].ssid, "office");
  snprintf(B.extra_profiles[0].password, sizeof B.extra_profiles[0].password, "office-pass");
  snprintf(B.extra_profiles[1].ssid, sizeof B.extra_profiles[1].ssid, "phone-ap");
  snprintf(B.extra_profiles[1].password, sizeof B.extra_profiles[1].password, "phone-pass");
  B.extra_profile_count = 2;
  snprintf(W.world_password, sizeof W.world_password, "home-password");
  assert(board_network_init(NULL));
  pump();
  radio_answer();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);

  char list[MOSAICO_BOARD_WIFI_REMEMBERED_MAX][33] = {{0}};
  assert(mosaico_board_network_remembered_copy(list, MOSAICO_BOARD_WIFI_REMEMBERED_MAX) == 3u);
  assert(!strcmp(list[0], "home") && !strcmp(list[1], "office") && !strcmp(list[2], "phone-ap"));

  /* Promote "phone-ap" to priority #1 without dropping active "home" link. */
  assert(mosaico_board_network_promote_ssid("phone-ap") == ESP_OK);
  pump();
  assert(mosaico_board_network_remembered_copy(list, MOSAICO_BOARD_WIFI_REMEMBERED_MAX) == 3u);
  assert(!strcmp(list[0], "phone-ap") && !strcmp(list[1], "home") && !strcmp(list[2], "office"));
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);

  /* Routine DHCP renewal on "home" must NOT silently undo the user's promote of "phone-ap". */
  ip_event_got_ip_t renew = {0};
  renew.ip_info.ip.addr = 0x0501a8c0u;
  assert(esp_event_post(IP_EVENT, IP_EVENT_STA_GOT_IP, &renew, sizeof renew, 0) == ESP_OK);
  pump();
  assert(mosaico_board_network_remembered_copy(list, MOSAICO_BOARD_WIFI_REMEMBERED_MAX) == 3u);
  assert(!strcmp(list[0], "phone-ap") && !strcmp(list[1], "home") && !strcmp(list[2], "office"));

  /* Forgetting inactive "office" keeps active "home" online and keeps "phone-ap". */
  assert(mosaico_board_network_forget_ssid("office") == ESP_OK);
  pump();
  assert(state() == MOSAICO_BOARD_NETWORK_ONLINE);
  assert(!mosaico_board_network_is_remembered("office"));
  assert(mosaico_board_network_remembered_copy(list, MOSAICO_BOARD_WIFI_REMEMBERED_MAX) == 2u);

  /* Forgetting active "home" disconnects while preserving "phone-ap" in saved pool! */
  assert(mosaico_board_network_forget() == ESP_OK);
  pump();
  assert(state() == MOSAICO_BOARD_NETWORK_OFFLINE);
  assert(!board_network_has_credentials() && B.provisioned);
  assert(!mosaico_board_network_is_remembered("home"));
  assert(mosaico_board_network_is_remembered("phone-ap"));
  assert(mosaico_board_network_remembered_copy(list, MOSAICO_BOARD_WIFI_REMEMBERED_MAX) == 1u);
  assert(!strcmp(list[0], "phone-ap"));

  /* Forgetting the last remaining network while offline clears provisioned flag too. */
  assert(mosaico_board_network_forget_ssid("phone-ap") == ESP_OK);
  pump();
  assert(!mosaico_board_network_is_remembered("phone-ap"));
  assert(!board_network_has_credentials() && !B.provisioned);
  assert(mosaico_board_network_remembered_copy(list, MOSAICO_BOARD_WIFI_REMEMBERED_MAX) == 0u);
  assert(board_network_shutdown());
  pump();
}

int main(void) {
  test_mdns_name_is_stable_across_networks();
  test_boot_joins_the_verified_network();
  test_vibe_mode_shared_wifi_inheritance();
  test_station_reconnect_backoff_and_reset();
  test_station_reconnect_retries_driver_errors();
  test_station_reconnect_recovers_from_a_full_event_queue();
  test_station_reconnect_yields_to_radio_changes();
  test_reassociation_runs_only_on_the_owner();
  test_reassociation_respects_radio_ownership();
  test_setup_succeeds_after_an_address();
  test_setup_failure_reopens_the_portal();
  test_cancel_returns_to_the_verified_network();
  test_station_change_wrong_password_restores();
  test_station_change_saves_a_working_password();
  test_setup_preempts_a_station_change();
  test_invalid_credentials_are_refused();
  test_station_page_follows_the_address();
  test_user_scan_runs_on_owner_and_drains_offline_reconnect();
  test_user_scan_online_never_disconnects();
  test_user_scan_during_cleanup_runs_after_cleanup();
  test_station_change_stops_active_scan();
  test_setup_ap_to_sta_waits_for_sta_start();
  test_session_ap_closing_handoff_and_single_dhcps_pass();
  test_session_ap_client_count_waits_for_dhcp_and_remaining_sta();
  test_session_ap_releases_port80_and_restores_on_failure();
  test_vibe_wifi_boot_survives_full_default_nvs();
  test_provisioning_survives_full_default_nvs_via_vibe_sysmeta();
  test_station_change_survives_full_default_nvs_via_vibe_sysmeta();
  test_public_remembered_status_and_forget();
  assert(!board_network_ready());
  puts("network owner: 29 behavioral tests passed");
  return 0;
}
