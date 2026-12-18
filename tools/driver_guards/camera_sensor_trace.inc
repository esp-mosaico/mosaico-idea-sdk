// SPDX-License-Identifier: Apache-2.0
/* Compiled into the SHA-pinned video owner, never into the shared BSP.
 * The camera-owning worker observes its already-owned sensor directly. No
 * extra video open, DQBUF timeout change, stream command or frame is involved.
 */
#include <stdatomic.h>
#include <stdio.h>

#if FACTORY_CAMERA_SIGNAL_TRACE
typedef struct {
    uint32_t requested_ms, at_ms, elapsed_ms, valid;
    uint16_t cached_pid;
    esp_err_t error;
    uint32_t values[10];
} factory_sensor_sample_t;

static struct {
    esp_cam_sensor_device_t *sensor; /* Accessed only by the owning worker. */
    atomic_bool ready[2];
    factory_sensor_sample_t samples[2];
} factory_sensor_trace;

static const uint32_t factory_sensor_registers[] = {
    0x31f7, 0x31f8, 0x3100, 0x3640, 0x320e,
    0x320f, 0x3e00, 0x3e01, 0x3e02, 0x36e9,
};
#endif

static void factory_camera_sensor_started(esp_cam_sensor_device_t *sensor)
{
#if FACTORY_CAMERA_SIGNAL_TRACE
    factory_sensor_trace.sensor = sensor;
#else
    (void)sensor;
#endif
}

static void factory_camera_sensor_stopped(esp_cam_sensor_device_t *sensor)
{
#if FACTORY_CAMERA_SIGNAL_TRACE
    if (factory_sensor_trace.sensor == sensor) factory_sensor_trace.sensor = NULL;
#else
    (void)sensor;
#endif
}

void factory_camera_sensor_snapshot(bool failed, uint32_t requested_ms)
{
#if FACTORY_CAMERA_SIGNAL_TRACE
    const unsigned phase = failed ? 1U : 0U;
    if (atomic_load_explicit(&factory_sensor_trace.ready[phase], memory_order_acquire)) return;
    factory_sensor_sample_t sample = {.requested_ms = requested_ms};
    sample.at_ms = (uint32_t)(esp_timer_get_time() / 1000);
    for (unsigned i = 0; i < 10U; ++i) sample.values[i] = UINT32_MAX;
    esp_cam_sensor_device_t *sensor = factory_sensor_trace.sensor;
    esp_cam_sensor_id_t id = {0};
    sample.error = sensor ? esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_G_CHIP_ID, &id) : ESP_ERR_INVALID_STATE;
    sample.cached_pid = id.pid; /* Legacy field name: the pinned SC101IOT driver reads SCCB here. */
    if (sample.error == ESP_OK && id.pid != 0xda4aU) sample.error = ESP_ERR_NOT_SUPPORTED;
    for (unsigned i = 0; sample.error == ESP_OK && i < 10U; ++i) {
        esp_cam_sensor_reg_val_t reg = {.regaddr = factory_sensor_registers[i]};
        sample.error = esp_cam_sensor_ioctl(sensor, ESP_CAM_SENSOR_IOC_G_REG, &reg);
        if (sample.error == ESP_OK) {
            if (reg.value > UINT8_MAX) {
                sample.error = ESP_ERR_INVALID_RESPONSE;
            } else {
                sample.values[i] = reg.value;
                sample.valid |= 1U << i;
            }
        }
    }
    sample.elapsed_ms = (uint32_t)(esp_timer_get_time() / 1000) - sample.at_ms;
    factory_sensor_trace.samples[phase] = sample;
    /* Each record is published once and retained across sensor reopens. RPC
     * readers never inspect the live sensor pointer or unpublished fields. */
    atomic_store_explicit(&factory_sensor_trace.ready[phase], true, memory_order_release);
    ESP_LOGW(TAG, "Sensor observation: failed=%u valid=0x%lx error=%s stream=0x%lx raw_pid=0x%lx/0x%lx",
             failed, (unsigned long)sample.valid, esp_err_to_name(sample.error),
             (unsigned long)sample.values[2], (unsigned long)sample.values[0], (unsigned long)sample.values[1]);
#else
    (void)failed;
    (void)requested_ms;
#endif
}

int factory_camera_sensor_diagnostics(char *out, size_t capacity)
{
#if FACTORY_CAMERA_SIGNAL_TRACE
    factory_sensor_sample_t samples[2] = {0};
    unsigned ready = 0;
    for (unsigned i = 0; i < 2U; ++i) {
        if (atomic_load_explicit(&factory_sensor_trace.ready[i], memory_order_acquire)) {
            samples[i] = factory_sensor_trace.samples[i];
            ready |= 1U << i;
        }
    }
#define FACTORY_SENSOR_FORMAT "{\"requested_ms\":%lu,\"at_ms\":%lu,\"elapsed_ms\":%lu,\"valid\":%lu,\"cached_pid\":%u,\"error\":%d,\"values\":[%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu]}"
#define FACTORY_SENSOR_ARGS(s) (unsigned long)(s).requested_ms, (unsigned long)(s).at_ms, \
    (unsigned long)(s).elapsed_ms, (unsigned long)(s).valid, (unsigned)(s).cached_pid, (s).error, \
    (unsigned long)(s).values[0], (unsigned long)(s).values[1], (unsigned long)(s).values[2], \
    (unsigned long)(s).values[3], (unsigned long)(s).values[4], (unsigned long)(s).values[5], \
    (unsigned long)(s).values[6], (unsigned long)(s).values[7], (unsigned long)(s).values[8], (unsigned long)(s).values[9]
    const int written = snprintf(out, capacity,
        "{\"enabled\":true,\"ready\":%u,\"registers\":[12791,12792,12544,13888,12814,12815,15872,15873,15874,14057],\"samples\":["
        FACTORY_SENSOR_FORMAT "," FACTORY_SENSOR_FORMAT "]}", ready,
        FACTORY_SENSOR_ARGS(samples[0]), FACTORY_SENSOR_ARGS(samples[1]));
#undef FACTORY_SENSOR_ARGS
#undef FACTORY_SENSOR_FORMAT
    return written;
#else
    return snprintf(out, capacity, "{\"enabled\":false}");
#endif
}
