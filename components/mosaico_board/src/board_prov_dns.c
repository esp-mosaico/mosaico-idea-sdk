/* Owns: the captive-portal DNS task on the provisioning SoftAP.
 * Tested by: board_source_contracts; captive_dns_reply (the reply it sends);
 * a phone's captive probe on hardware. */
/**
 * Captive-portal DNS responder for the provisioning SoftAP.
 *
 * Binds UDP:53 on the AP address and answers every lookup with the portal IP
 * (board_prov_dns_reply.c builds the packet). A joined phone therefore fails
 * its captive-portal probe and opens the setup sheet automatically. The task
 * runs only while the AP is up; it never touches the station side because it
 * binds the AP address explicitly.
 */
#include "board_prov_dns.h"
#include "board_internal.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

static const char *TAG = "board_dns";

#define DNS_PORT 53u
#define DNS_TASK_STACK_BYTES 4096u
#define DNS_TASK_PRIORITY 4u
#define DNS_TASK_CORE 0
#define DNS_RECV_TIMEOUT_MS 500u
#define DNS_BUFFER_BYTES 512u

/* External BSS awaits pinned-IDF qualification (docs/SRAM-OPTIMIZATION.md).
 * DNS buffers use explicit PSRAM allocations for the task lifetime. */
#if CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY
#error "External BSS requires S31 qualification; see docs/SRAM-OPTIMIZATION.md"
#endif

static _Atomic bool s_running;
static _Atomic(TaskHandle_t) s_task;
static _Atomic bool s_task_handle_published;
static SemaphoreHandle_t s_stopped;
static uint32_t s_ap_ip_be;

static int dns_socket_open(void)
{
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGW(TAG, "DNS socket unavailable: errno %d", errno);
        return -1;
    }
    struct timeval timeout = {
        .tv_sec = 0,
        .tv_usec = (long)DNS_RECV_TIMEOUT_MS * 1000L,
    };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    struct sockaddr_in bind_addr = {
        .sin_family = AF_INET,
        .sin_port = htons(DNS_PORT),
        .sin_addr.s_addr = s_ap_ip_be,   /* AP side only. */
    };
    if (bind(sock, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) < 0) {
        ESP_LOGW(TAG, "DNS bind failed: errno %d", errno);
        close(sock);
        return -1;
    }
    return sock;
}

static void dns_task(void *argument)
{
    (void)argument;
    /* A WithCaps task may run before its creator returns. Do not complete the
     * owner handoff until the published handle is available for deletion. */
    while (!atomic_load_explicit(&s_task_handle_published,
                                 memory_order_acquire)) {
        vTaskDelay(1);
    }
    int sock = dns_socket_open();
    uint8_t *query = heap_caps_malloc(2u * DNS_BUFFER_BYTES,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *reply = query != NULL ? query + DNS_BUFFER_BYTES : NULL;
    if (query == NULL) {
        ESP_LOGW(TAG, "DNS buffers unavailable");
        if (sock >= 0) close(sock);
        sock = -1;
    }

    while (sock >= 0 && atomic_load_explicit(&s_running, memory_order_acquire)) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        int received = recvfrom(sock, query, DNS_BUFFER_BYTES, 0,
                                (struct sockaddr *)&from, &from_len);
        if (received <= 0) continue;   /* Timeout re-checks the run flag. */
        size_t reply_len = board_prov_dns_build_reply(
                query, (size_t)received, s_ap_ip_be, reply, DNS_BUFFER_BYTES);
        if (reply_len == 0) continue;
        sendto(sock, reply, reply_len, 0, (struct sockaddr *)&from, from_len);
    }

    if (sock >= 0) close(sock);
    heap_caps_free(query);
    atomic_store_explicit(&s_running, false, memory_order_release);
    if (s_stopped != NULL) xSemaphoreGive(s_stopped);
    /* board_prov_dns_stop() owns the handle and releases the WithCaps
     * allocation only after this task is observably suspended. */
    vTaskSuspend(NULL);
    abort();
}

static bool dns_task_reap(TickType_t wait_ticks)
{
    TaskHandle_t task = atomic_load_explicit(&s_task, memory_order_acquire);
    if (task == NULL) return true;

    const TickType_t started = xTaskGetTickCount();
    if (eTaskGetState(task) != eSuspended && wait_ticks > 0 &&
            s_stopped != NULL) {
        (void)xSemaphoreTake(s_stopped, wait_ticks);
    }
    while (eTaskGetState(task) != eSuspended &&
            (xTaskGetTickCount() - started) < wait_ticks) {
        vTaskDelay(1);
    }
    if (eTaskGetState(task) != eSuspended) {
        return false;
    }

    TaskHandle_t expected = task;
    if (!atomic_compare_exchange_strong_explicit(
                &s_task, &expected, NULL,
                memory_order_acq_rel, memory_order_acquire)) {
        return expected == NULL;
    }
    vTaskDeleteWithCaps(task);
    atomic_store_explicit(&s_task_handle_published, false,
                          memory_order_release);
    return true;
}

bool board_prov_dns_start(uint32_t ap_ip_be)
{
    if (atomic_load_explicit(&s_task, memory_order_acquire) != NULL) {
        if (atomic_load_explicit(&s_running, memory_order_acquire)) {
            return true;   /* Already serving this provisioning run. */
        }
        if (!dns_task_reap(0)) {
            ESP_LOGW(TAG, "Prior DNS responder has not suspended yet");
            return false;
        }
    }
    if (s_stopped == NULL) {
        s_stopped = xSemaphoreCreateBinary();
        if (s_stopped == NULL) {
            ESP_LOGW(TAG, "DNS stop semaphore unavailable");
            return false;
        }
    }
    while (xSemaphoreTake(s_stopped, 0) == pdTRUE) {
        /* Drain a stale completion token from a prior run. */
    }
    s_ap_ip_be = ap_ip_be;
    atomic_store_explicit(&s_running, true, memory_order_release);
    atomic_store_explicit(&s_task_handle_published, false,
                          memory_order_release);
    TaskHandle_t task = NULL;
    if (xTaskCreatePinnedToCoreWithCaps(dns_task, "mosaico_dns",
                                        DNS_TASK_STACK_BYTES, NULL,
                                        DNS_TASK_PRIORITY, &task, DNS_TASK_CORE,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
            != pdPASS) {
        atomic_store_explicit(&s_running, false, memory_order_release);
        ESP_LOGW(TAG, "DNS responder task creation failed");
        return false;
    }
    atomic_store_explicit(&s_task, task, memory_order_release);
    atomic_store_explicit(&s_task_handle_published, true,
                          memory_order_release);
    ESP_LOGI(TAG, "Captive DNS hijack active on AP");
    return true;
}

void board_prov_dns_stop(void)
{
    if (atomic_load_explicit(&s_task, memory_order_acquire) == NULL) return;
    atomic_store_explicit(&s_running, false, memory_order_release);
    /* The socket has a bounded receive timeout, so the task observes the flag
     * within one period and signals completion. */
    if (!dns_task_reap(pdMS_TO_TICKS(DNS_RECV_TIMEOUT_MS * 3u))) {
        ESP_LOGW(TAG, "DNS responder stop timed out; task retained");
    }
}
