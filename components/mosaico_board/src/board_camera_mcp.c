#include "board_camera_mcp.h"
#if CONFIG_MOSAICO_CAMERA_MCP
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "bsp/subboard.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_jpeg_enc.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "esp_video_device.h"
#include "ov3640.h"
#include "sc101iot.h"
#include "esp_video_init.h"
#include "esp_video_ioctl.h"
#include "esp_xiaozhi_camera.h"
#include "esp_xiaozhi_chat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "hal/usb_serial_jtag_ll.h"
#include "mosaico_board_mcp.h"
#include "mosaico_runtime_board.h"

#if !CONFIG_CAMERA_OV3640 || !CONFIG_CAMERA_SC101IOT || !CONFIG_ESP_VIDEO_ENABLE_DVP_VIDEO_DEVICE
#error "Use sdkconfig.camera.defaults for both Mosaico CameraBoard sensors"
#endif

#define FLASH_GPIO GPIO_NUM_34
#define CAMERA_PWDN_GPIO GPIO_NUM_48
#define CAMERA_RST_GPIO GPIO_NUM_53
#define JPEG_CAPACITY (512 * 1024)
static atomic_bool present;
enum { CAMERA_IDLE, CAMERA_QUEUED, CAMERA_WAITING, CAMERA_CONFIRMED };
static atomic_int confirmation;
/* An upstream request cannot extend or reuse a physical confirmation. */
static atomic_uint confirm_by_ms;
static const char *TAG = "camera_mcp";
static bool consume_release; /* Button callbacks share a single dispatcher. */
static StaticSemaphore_t camera_storage;
static SemaphoreHandle_t camera_lock;

static bool valid_block(const uint8_t *p, size_t len)
{
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < len; ++i) {
        crc ^= p[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xa001 : 0);
    }
    return crc == (p[len] | (p[len + 1] << 8));
}

static esp_err_t probe(const mosaico_board_subboard_probe_request_t *req, void *ctx)
{
    (void)ctx;
    if (req->slot != MOSAICO_BOARD_SUBBOARD_SLOT_LEFT || req->slot_info->eeprom_address != 0x50)
        return ESP_ERR_NOT_FOUND;
    uint8_t descriptor[0x86], offset = 0;
    if (req->bus->transfer(req->bus->context, 0x50, &offset, 1, descriptor, sizeof descriptor, 100) != ESP_OK ||
        memcmp(descriptor, "ESP\x07", 4) || !valid_block(descriptor, 0x34) ||
        !valid_block(descriptor + 0x36, 8) || !valid_block(descriptor + 0x40, 0x44))
        return ESP_ERR_NOT_FOUND;
    return ESP_OK;
}

static esp_err_t init_video(void)
{
    /* The BSP supplies I2C0 on v1.0 and I2C1 on v1.2. Never recreate that bus. */
    const esp_video_init_dvp_config_t dvp = {
        .sccb_config = {.init_sccb = false, .i2c_handle = bsp_subboard_get_i2c_bus(), .freq = 100000},
        .reset_pin = GPIO_NUM_NC, .pwdn_pin = GPIO_NUM_NC,
        .dvp_pin = {.data_width = CAM_CTLR_DATA_WIDTH_8,
                    .data_io = {16, 15, 33, 4, 14, 12, 18, 13},
                    .vsync_io = GPIO_NUM_55, .de_io = GPIO_NUM_19, .pclk_io = GPIO_NUM_17,
                    .xclk_io = GPIO_NUM_NC},
        .xclk_freq = 0,
    };
    if (!dvp.sccb_config.i2c_handle) return ESP_ERR_INVALID_STATE;
    /* The CameraBoard uses active-high standby for both sensors. The
     * generic SC101IOT driver would drive this pin high during streaming. */
    esp_err_t err = gpio_set_level(CAMERA_PWDN_GPIO, 0);
    if (err != ESP_OK) return err;
    err = gpio_set_level(CAMERA_RST_GPIO, 0);
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(10) + 1);
    err = gpio_set_level(CAMERA_RST_GPIO, 1);
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(20) + 1);
    const esp_video_init_config_t config = { .dvp = &dvp };
    return esp_video_init_with_flags(&config, ESP_VIDEO_INIT_FLAGS_DVP);
}

static esp_err_t release_video(bool initialized)
{
    esp_err_t status = initialized ? esp_video_deinit_with_flags(ESP_VIDEO_INIT_FLAGS_DVP) : ESP_OK;
    esp_err_t sleep = gpio_set_level(CAMERA_PWDN_GPIO, 1);
    if (status == ESP_OK) status = sleep;
    /* D4 doubles as the left EEPROM address strap. */
    esp_err_t restore = bsp_subboard_apply_address_select(BSP_SUBBOARD_SLOT_LEFT);
    return status == ESP_OK ? restore : status;
}

static bool valid_format(const struct v4l2_pix_format *fmt)
{
    return ((fmt->width == 1024 && fmt->height == 768) || (fmt->width == 1280 && fmt->height == 720)) &&
           (fmt->pixelformat == V4L2_PIX_FMT_UYVY || fmt->pixelformat == V4L2_PIX_FMT_YUYV) &&
           (!fmt->bytesperline || fmt->bytesperline == fmt->width * 2);
}

static bool sensor_control(int fd, uint32_t id, void *data, size_t size)
{
    struct v4l2_ext_control entry = {.id = id, .size = size, .p_u8 = data};
    struct v4l2_ext_controls list = {
        .ctrl_class = V4L2_CTRL_CLASS_ESP_CAM_IOCTL, .count = 1, .controls = &entry
    };
    return ioctl(fd, id == ESP_CAM_SENSOR_IOC_S_REG ? VIDIOC_S_EXT_CTRLS : VIDIOC_G_EXT_CTRLS, &list) == 0;
}

static bool set_sc_register(int fd, uint8_t address, uint8_t value)
{
    esp_cam_sensor_reg_val_t reg = {.regaddr = address, .value = value};
    return sensor_control(fd, ESP_CAM_SENSOR_IOC_S_REG, &reg, sizeof reg);
}

static bool configure_sensor(int fd, const struct v4l2_pix_format *fmt)
{
    esp_cam_sensor_id_t sensor = {0};
    if (!sensor_control(fd, ESP_CAM_SENSOR_IOC_G_CHIP_ID, &sensor, sizeof sensor)) return false;
    if (sensor.pid == OV3640_PID1 || sensor.pid == OV3640_PID2) return fmt->width == 1024;
    if (sensor.pid != SC101IOT_PID || fmt->width != 1280) return false;

    /* The CameraBoard samples SC101IOT PCLK at zero delay. The sensor
     * exposes paged 8-bit SCCB registers. Preserve the upper bits of
     * 0x3640 and switch back to the stream-control page before STREAMON. */
    if (!set_sc_register(fd, 0xf0, 0x36)) return false;
    esp_cam_sensor_reg_val_t phase = {.regaddr = 0x40};
    bool ok = sensor_control(fd, ESP_CAM_SENSOR_IOC_G_REG, &phase, sizeof phase) &&
              set_sc_register(fd, 0x40, phase.value & 0xfc);
    return set_sc_register(fd, 0xf0, 0x31) && ok;
}

static bool usb_clock, usb_pad;
static uint32_t usb_interrupts;

static void release_camera_pins(void)
{
    gpio_reset_pin(CAMERA_PWDN_GPIO);
    gpio_reset_pin(CAMERA_RST_GPIO);
    gpio_reset_pin(FLASH_GPIO);
    if (usb_clock) usb_serial_jtag_ll_enable_bus_clock(true);
    usb_serial_jtag_ll_phy_enable_pad(usb_pad);
    if (usb_clock && usb_interrupts) usb_serial_jtag_ll_ena_intr_mask(usb_interrupts);
}

static esp_err_t start(const mosaico_board_subboard_instance_t *instance, void *ctx)
{
    (void)instance;
    (void)ctx;
    if (!camera_lock) camera_lock = xSemaphoreCreateMutexStatic(&camera_storage);
    if (!camera_lock) return ESP_ERR_NO_MEM;
    /* GPIO33 is D2. Kconfig excludes Serial/JTAG users. Do not reset the
     * separate TinyUSB controller owned by ESP-Iris. */
    usb_clock = usb_serial_jtag_ll_module_is_enabled();
    usb_pad = usb_serial_jtag_ll_phy_is_pad_enabled();
    usb_interrupts = usb_clock ? usb_serial_jtag_ll_get_intr_ena_status() : 0;
    if (usb_clock) usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_LL_INTR_MASK);
    usb_serial_jtag_ll_phy_enable_pad(false);
    usb_serial_jtag_ll_enable_bus_clock(false);
    const gpio_config_t cfg = {.pin_bit_mask = 1ULL << FLASH_GPIO, .mode = GPIO_MODE_OUTPUT,
                               .pull_up_en = GPIO_PULLUP_ENABLE};
    if (gpio_set_level(FLASH_GPIO, 1) != ESP_OK || gpio_config(&cfg) != ESP_OK ||
        gpio_set_level(FLASH_GPIO, 1) != ESP_OK) {
        release_camera_pins();
        return ESP_FAIL;
    }
    const gpio_config_t pwdn = {
        .pin_bit_mask = (1ULL << CAMERA_PWDN_GPIO) | (1ULL << CAMERA_RST_GPIO),
        .mode = GPIO_MODE_OUTPUT
    };
    if (gpio_set_level(CAMERA_PWDN_GPIO, 0) != ESP_OK || gpio_config(&pwdn) != ESP_OK ||
        gpio_sleep_sel_dis(CAMERA_PWDN_GPIO) != ESP_OK || gpio_sleep_sel_dis(CAMERA_RST_GPIO) != ESP_OK) {
        release_camera_pins();
        return ESP_FAIL;
    }
    esp_err_t err = init_video();
    bool initialized = err == ESP_OK;
    if (initialized) {
        int fd = open(ESP_VIDEO_DVP_DEVICE_NAME, O_RDWR);
        struct v4l2_format format = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
        if (fd < 0 || ioctl(fd, VIDIOC_G_FMT, &format) || !valid_format(&format.fmt.pix) ||
            !configure_sensor(fd, &format.fmt.pix))
            err = ESP_ERR_NOT_SUPPORTED;
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "CameraBoard ready: %ux%u", (unsigned)format.fmt.pix.width,
                     (unsigned)format.fmt.pix.height);
        }
        if (fd >= 0) close(fd);
    }
    if (release_video(initialized) != ESP_OK) err = ESP_FAIL;
    if (err == ESP_OK) atomic_store(&present, true);
    else release_camera_pins();
    return err;
}

static void stop(const mosaico_board_subboard_instance_t *instance, void *ctx)
{
    (void)instance;
    (void)ctx;
    atomic_store(&present, false);
    atomic_store(&confirmation, CAMERA_IDLE);
    xSemaphoreTake(camera_lock, portMAX_DELAY);
    gpio_set_level(FLASH_GPIO, 1);
    release_camera_pins();
    xSemaphoreGive(camera_lock);
}

static const mosaico_board_subboard_driver_t drivers[] = {
    {.id = "camera", .probe = probe, .start = start, .stop = stop}
};
const mosaico_board_subboard_config_t board_camera_subboards =
    MOSAICO_BOARD_SUBBOARD_CONFIG_INIT(drivers, 1);

static esp_err_t capture(uint8_t *jpeg, int *jpeg_size)
{
    if (xSemaphoreTake(camera_lock, 0) != pdTRUE) return ESP_ERR_INVALID_STATE;
    int fd = -1;
    struct v4l2_format format = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    struct v4l2_requestbuffers req = {.type = format.type, .memory = V4L2_MEMORY_MMAP, .count = 2};
    struct timeval timeout = {.tv_sec = 1};
    uint8_t *frames[2] = {0};
    size_t sizes[2] = {0};
    bool initialized = atomic_load(&present) && init_video() == ESP_OK;
    bool streaming = false;
    esp_err_t err = ESP_FAIL;
    if (!initialized) goto done;
    fd = open(ESP_VIDEO_DVP_DEVICE_NAME, O_RDWR);
    if (fd < 0 || ioctl(fd, VIDIOC_G_FMT, &format) || !valid_format(&format.fmt.pix) ||
        ioctl(fd, VIDIOC_S_FMT, &format) || !valid_format(&format.fmt.pix) ||
        ioctl(fd, VIDIOC_S_DQBUF_TIMEOUT, &timeout) || ioctl(fd, VIDIOC_REQBUFS, &req) || req.count != 2) {
        ESP_LOGW(TAG, "Camera buffer setup failed errno=%d", errno);
        goto done;
    }
    for (int i = 0; i < 2; ++i) {
        struct v4l2_buffer b = {.type = req.type, .memory = req.memory, .index = i};
        if (ioctl(fd, VIDIOC_QUERYBUF, &b)) goto done;
        sizes[i] = b.length;
        frames[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, b.m.offset);
        if (frames[i] == MAP_FAILED) frames[i] = NULL;
        if (!frames[i] || !esp_ptr_external_ram(frames[i]) || ioctl(fd, VIDIOC_QBUF, &b)) goto done;
    }
    if (!configure_sensor(fd, &format.fmt.pix)) goto done;
    if (ioctl(fd, VIDIOC_STREAMON, &req.type)) goto done;
    streaming = true;
    for (int i = 0; i < 3; ++i) {
        struct v4l2_buffer b = {.type = req.type, .memory = req.memory};
        if (ioctl(fd, VIDIOC_DQBUF, &b) || b.index >= 2) {
            ESP_LOGW(TAG, "Camera dequeue failed frame=%d errno=%d", i, errno);
            goto done;
        }
        if (i < 2) {
            if (ioctl(fd, VIDIOC_QBUF, &b)) goto done;
            continue;
        }
        const struct v4l2_pix_format *f = &format.fmt.pix;
        size_t bytes = f->width * f->height * 2;
        if (sizes[b.index] < bytes || b.bytesused < bytes) {
            ESP_LOGW(TAG, "Short frame got=%u capacity=%u expected=%u", (unsigned)b.bytesused,
                     (unsigned)sizes[b.index], (unsigned)bytes);
            goto done;
        }
        jpeg_enc_config_t config = DEFAULT_JPEG_ENC_CONFIG();
        config.width = f->width;
        config.height = f->height;
        config.quality = 72;
        config.src_type = f->pixelformat == V4L2_PIX_FMT_UYVY ? JPEG_PIXEL_FORMAT_CbYCrY : JPEG_PIXEL_FORMAT_YCbYCr;
        jpeg_enc_handle_t enc = NULL;
        if (jpeg_enc_open(&config, &enc) != JPEG_ERR_OK) goto done;
        if (jpeg_enc_process(enc, frames[b.index], bytes, jpeg, JPEG_CAPACITY, jpeg_size) == JPEG_ERR_OK &&
            *jpeg_size > 0 && *jpeg_size <= JPEG_CAPACITY) err = ESP_OK;
        jpeg_enc_close(enc);
    }
done:
    if (streaming && ioctl(fd, VIDIOC_STREAMOFF, &req.type)) err = ESP_FAIL;
    for (int i = 0; i < 2; ++i) if (frames[i]) munmap(frames[i], sizes[i]);
    if (fd >= 0) close(fd);
    if (atomic_load(&present) || initialized) {
        if (release_video(initialized) != ESP_OK) err = ESP_FAIL;
    }
    xSemaphoreGive(camera_lock);
    return err;
}

bool board_camera_action_key(bool down)
{
    int expected = CAMERA_WAITING;
    if (down && atomic_load(&confirmation) == CAMERA_WAITING &&
        (int32_t)(atomic_load(&confirm_by_ms) - (uint32_t)(esp_timer_get_time() / 1000)) > 0 &&
        atomic_compare_exchange_strong(&confirmation, &expected, CAMERA_CONFIRMED)) {
        consume_release = true;
        return true;
    }
    if (!down && consume_release) {
        consume_release = false;
        return true;
    }
    return false;
}

/* Only the render task reads and writes the presentation flag. The
 * physical confirmation and timeout are independent of the renderer. */
static bool prompt_visible;

void board_camera_pump(void)
{
    if (prompt_visible && atomic_load(&confirmation) != CAMERA_WAITING) {
        mosaico_rt_voice_camera_wait(false);
        prompt_visible = false;
    }
}

void board_camera_cancel_pending(void)
{
    /* A cancellation can race the UI transition from queued to visible.
     * Leave a hardware confirmation already consumed by the key owner alone. */
    int state = atomic_load(&confirmation);
    while (state == CAMERA_QUEUED || state == CAMERA_WAITING) {
        if (atomic_compare_exchange_strong(&confirmation, &state, CAMERA_IDLE)) break;
    }
}

static bool prompt(const void *data, size_t size, char *reply, size_t capacity)
{
    (void)size;
    (void)reply;
    (void)capacity;
    bool confirm = *(const uint8_t *)data;
    if (confirm && atomic_load(&confirmation) != CAMERA_QUEUED) return false;
#if CONFIG_MOSAICO_BOARD_DEV_CAMERA_TEST
    mosaico_rt_toast("相机自测，仅上传测试色条");
#else
    prompt_visible = confirm && mosaico_rt_voice_camera_wait(true);
    if (!prompt_visible) {
        mosaico_rt_voice_camera_wait(false);
        mosaico_rt_toast(confirm ? "按动作键确认拍照" : "正在拍照");
    }
#endif
    if (confirm) {
        atomic_store(&confirm_by_ms, (uint32_t)(esp_timer_get_time() / 1000) + 5000u);
        int expected = CAMERA_QUEUED;
        return atomic_compare_exchange_strong(&confirmation, &expected, CAMERA_WAITING);
    }
    return true;
}

#if CONFIG_MOSAICO_BOARD_DEV_CAMERA_TEST
#include "board_camera_test.h"
#endif

/* Accept a server's legacy cleartext address only by making a verified
 * HTTPS request to the same host. Never send a bearer or JPEG over HTTP. */
static esp_err_t vision_endpoint(const esp_mcp_request_context_t *request, char *url,
                                 size_t capacity, char *token, size_t token_size)
{
    esp_err_t err = esp_xiaozhi_chat_get_tool_vision(request, url, capacity, token, token_size);
    if (err != ESP_OK) return err;
    if (!strncmp(url, "https://", 8)) return ESP_OK;
    if (strncmp(url, "http://", 7)) return ESP_ERR_NOT_SUPPORTED;
    size_t host = strcspn(url + 7, "/?#");
    if (!host || host > 253 || memchr(url + 7, ':', host) || memchr(url + 7, '@', host) ||
        memchr(url + 7, '\\', host)) return ESP_ERR_NOT_SUPPORTED;
    size_t len = strlen(url);
    if (len + 2 > capacity) return ESP_ERR_INVALID_SIZE;
    memmove(url + 5, url + 4, len - 3);
    url[4] = 's';
    ESP_LOGI(TAG, "Requiring TLS for legacy vision endpoint");
    return ESP_OK;
}

static esp_err_t photo(const esp_mcp_property_list_t *p, const esp_mcp_request_context_t *request,
                       esp_mcp_tool_result_t *r, void *ctx)
{
    (void)ctx;
    const char *question = esp_mcp_property_list_get_property_string(p, "question");
    if (!question || !question[strspn(question, " \t\r\n")] || strlen(question) > 512)
        return mosaico_board_mcp_answer(r, false, "请说明拍照问题。");
    char url[512], token[512];
    esp_err_t err = vision_endpoint(request, url, sizeof url, NULL, 0);
    ESP_LOGI(TAG, "Vision configuration scope=%s result=%s",
             request && request->protocol_version ? "call" : "session", esp_err_to_name(err));
#if CONFIG_MOSAICO_BOARD_DEV_CAMERA_TEST
    uint8_t ask = 0;
    if (mosaico_board_mcp_dispatch(NULL, prompt, &ask, sizeof ask) != ESP_OK)
        return mosaico_board_mcp_answer(r, false, "无法显示相机自检状态。");
    camera_test_local();
    if (err != ESP_OK) return mosaico_board_mcp_answer(r, false, "本次请求未提供可用的视觉服务。");
#else
    if (err != ESP_OK) return mosaico_board_mcp_answer(r, false, "本次请求未提供可用的视觉服务。");
    int idle = CAMERA_IDLE;
    if (!atomic_compare_exchange_strong(&confirmation, &idle, CAMERA_QUEUED))
        return mosaico_board_mcp_answer(r, false, "已有拍照请求。");
    uint8_t ask = 1;
    err = mosaico_board_mcp_dispatch(NULL, prompt, &ask, sizeof ask);
    const uint32_t deadline = atomic_load(&confirm_by_ms);
    while (err == ESP_OK && atomic_load(&confirmation) == CAMERA_WAITING &&
           (int32_t)(deadline - (uint32_t)(esp_timer_get_time() / 1000)) > 0)
        vTaskDelay(pdMS_TO_TICKS(20) ? pdMS_TO_TICKS(20) : 1);
    if (atomic_exchange(&confirmation, CAMERA_IDLE) != CAMERA_CONFIRMED || err != ESP_OK) {
        ESP_LOGI(TAG, "Photo cancelled before capture");
        return mosaico_board_mcp_answer(r, false, "未确认，已取消拍照。");
    }
    ask = 0;
    err = mosaico_board_mcp_dispatch(NULL, prompt, &ask, sizeof ask);
#endif
    const int64_t started = esp_timer_get_time();
    int size = 0;
    uint8_t *jpeg = heap_caps_aligned_alloc(16, JPEG_CAPACITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *reply = heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    esp_xiaozhi_camera_handle_t *camera = NULL;
    if (!jpeg || !reply) err = ESP_ERR_NO_MEM;
    if (err == ESP_OK) err = vision_endpoint(request, url, sizeof url, NULL, 0);
    if (err == ESP_OK) {
#if CONFIG_MOSAICO_BOARD_DEV_CAMERA_TEST
        err = camera_test_bars(jpeg, &size);
        question = "只说图中三条竖向色块从左到右的颜色。";
#else
        err = capture(jpeg, &size);
#endif
        ESP_LOGI(TAG, "Capture result=%s jpeg_bytes=%d capture_ms=%u",
                 esp_err_to_name(err), size, (unsigned)((esp_timer_get_time() - started) / 1000));
    }
    if (err == ESP_OK) err = vision_endpoint(request, url, sizeof url, token, sizeof token);
    const esp_xiaozhi_camera_config_t cfg = {.explain_url = url, .explain_token = token};
    if (err == ESP_OK) err = esp_xiaozhi_camera_create(&cfg, &camera);
    for (size_t i = 0; i < sizeof token; ++i) ((volatile char *)token)[i] = 0;
    if (err == ESP_OK) {
        const esp_xiaozhi_camera_frame_t frame = {.data = jpeg, .len = size};
        err = esp_xiaozhi_camera_explain(camera, &frame, question, reply, 8192, NULL);
    }
    if (camera) esp_xiaozhi_camera_destroy(camera);
#if CONFIG_MOSAICO_BOARD_DEV_CAMERA_TEST
    const char *operation = "Synthetic vision";
#else
    const char *operation = "Photo";
#endif
    ESP_LOGI(TAG, "%s result=%s total_ms=%u", operation, esp_err_to_name(err),
             (unsigned)((esp_timer_get_time() - started) / 1000));
    free(jpeg);
    esp_err_t status = mosaico_board_mcp_answer(r, err == ESP_OK, err == ESP_OK ? reply : "拍照或视觉服务失败。");
    free(reply);
    return status;
}

static esp_err_t flash(const esp_mcp_property_list_t *p, esp_mcp_tool_result_t *r)
{
    bool enable = esp_mcp_property_list_get_property_bool(p, "enabled");
    if (xSemaphoreTake(camera_lock, 0) != pdTRUE) return mosaico_board_mcp_answer(r, false, "摄像头正忙。");
    bool ok = atomic_load(&present) && gpio_set_level(FLASH_GPIO, !enable) == ESP_OK;
    xSemaphoreGive(camera_lock);
    return mosaico_board_mcp_answer(r, ok, ok ? (enable ? "已开启补光灯。" : "已关闭补光灯。") : "补光灯不可用。");
}

esp_err_t board_camera_mcp_register(struct esp_mcp_s *engine)
{
    if (!atomic_load(&present)) return ESP_OK;
    esp_mcp_tool_t *tool = esp_mcp_tool_create_with_context("self.camera.take_photo",
#if CONFIG_MOSAICO_BOARD_DEV_CAMERA_TEST
        "按用户明确要求拍照自测，只向视觉服务发送合成测试图。question 为用户问题。", photo, NULL);
#else
        "仅按用户明确请求拍照识别/阅读/翻译，需按动作键确认。question填原问题", photo, NULL);
#endif
    if (!tool) return ESP_ERR_NO_MEM;
    esp_mcp_property_t *q = esp_mcp_property_create("question", ESP_MCP_PROPERTY_TYPE_STRING);
    esp_err_t err = q ? esp_mcp_tool_add_property(tool, q) : ESP_ERR_NO_MEM;
    if (err != ESP_OK && q) esp_mcp_property_destroy(q);
    if (err == ESP_OK) err = esp_mcp_tool_set_required_capabilities_json(
        tool, "{\"extensions\":{\"me.xiaozhi/vision\":{}}}");
    if (err == ESP_OK) err = esp_mcp_add_tool(engine, tool);
    if (err != ESP_OK) {
        esp_mcp_tool_destroy(tool);
        return err;
    }
    esp_mcp_property_t *enabled = esp_mcp_property_create("enabled", ESP_MCP_PROPERTY_TYPE_BOOLEAN);
    return mosaico_board_mcp_add(engine, "self.camera.set_flash", "开关补光灯", flash, &enabled, 1);
}
#endif
