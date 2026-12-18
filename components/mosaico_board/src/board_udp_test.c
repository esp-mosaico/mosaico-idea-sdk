/* Linked only in the UDP loss test. Only XiaoZhi's UDP worker accesses
 * test state. The radio, MQTT connection and audio datagrams stay live. */
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

ssize_t __real_lwip_send(int fd, const void *data, size_t size, int flags);
ssize_t __real_lwip_recv(int fd, void *data, size_t size, int flags);
int __real_lwip_shutdown(int fd, int how);

static struct {
    int fd;
    uint8_t id[15];
    unsigned attempts, lost;
    int64_t start;
    bool finished;
} test;

static bool udp_worker(void)
{
    return strcmp(pcTaskGetName(NULL), "xiaozhi_udp") == 0;
}

ssize_t __wrap_lwip_send(int fd, const void *data, size_t size, int flags)
{
    const uint8_t *p = data;
    if (size == 32 && p && p[0] == 2 && p[3] == 16 && udp_worker() && !test.finished) {
        if (!test.start) {
            test.start = esp_timer_get_time();
            test.fd = fd;
            memcpy(test.id, p + 1, sizeof test.id);
        }
        if (fd == test.fd && !memcmp(p + 1, test.id, sizeof test.id)) {
            ++test.attempts;
            ESP_LOGI("udp_test", "UDP probe attempt=%u elapsed_ms=%u", test.attempts,
                     (unsigned)((esp_timer_get_time() - test.start) / 1000));
        }
    }
    return __real_lwip_send(fd, data, size, flags);
}

ssize_t __wrap_lwip_recv(int fd, void *data, size_t size, int flags)
{
    ssize_t n = __real_lwip_recv(fd, data, size, flags);
    const uint8_t *p = data;
    if (n == 32 && p[0] == 3 && udp_worker() && !test.finished && test.start && fd == test.fd &&
        esp_timer_get_time() - test.start < 5000000 && !memcmp(p + 1, test.id, sizeof test.id)) {
        ++test.lost;
        return 0;
    }
    return n;
}

int __wrap_lwip_shutdown(int fd, int how)
{
    if (udp_worker() && !test.finished && test.start && fd == test.fd) {
        test.finished = true;
        ESP_LOGI("udp_test", "UDP probe close_ms=%u attempts=%u suppressed=%u",
                 (unsigned)((esp_timer_get_time() - test.start) / 1000), test.attempts, test.lost);
    }
    return __real_lwip_shutdown(fd, how);
}
