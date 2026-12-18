/* Host fixture for the real V4L2 capture and teardown functions. Models
 * ownership, sizes and pixel order, not optical or encoder quality. */
#include <assert.h>
#include <errno.h>
#define ESP_LOGW(...) ((void)0)
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stddef.h>
#include <sys/time.h>

typedef int esp_err_t;
enum { ESP_OK, ESP_FAIL, ESP_ERR_INVALID_STATE };
enum { pdTRUE = 1, V4L2_MEMORY_MMAP, V4L2_BUF_TYPE_VIDEO_CAPTURE,
       V4L2_PIX_FMT_UYVY, V4L2_PIX_FMT_YUYV, VIDIOC_QUERYBUF, VIDIOC_QBUF, VIDIOC_G_FMT, VIDIOC_S_FMT,
       VIDIOC_S_DQBUF_TIMEOUT, VIDIOC_REQBUFS, VIDIOC_STREAMON, VIDIOC_DQBUF, VIDIOC_STREAMOFF,
       PROT_READ, PROT_WRITE, MAP_SHARED, O_RDWR, JPEG_PIXEL_FORMAT_CbYCrY, JPEG_PIXEL_FORMAT_YCbYCr,
       ESP_VIDEO_DVP_DEVICE_NAME, JPEG_CAPACITY = 512 * 1024, JPEG_ERR_OK = 0, camera_lock = 1 };
enum { ESP_CAM_SENSOR_IOC_G_CHIP_ID = 100, ESP_CAM_SENSOR_IOC_S_REG, ESP_CAM_SENSOR_IOC_G_REG,
       V4L2_CTRL_CLASS_ESP_CAM_IOCTL, VIDIOC_G_EXT_CTRLS, VIDIOC_S_EXT_CTRLS,
       OV3640_PID1 = 0x364c, OV3640_PID2 = 0x3641, SC101IOT_PID = 0xda4a };
typedef struct { uint16_t pid; } esp_cam_sensor_id_t;
typedef struct { uint32_t regaddr, value; } esp_cam_sensor_reg_val_t;
struct v4l2_ext_control { uint32_t id, size; uint8_t *p_u8; };
struct v4l2_ext_controls { uint32_t ctrl_class, count; struct v4l2_ext_control *controls; };
static uint16_t pid;
static int page, phase;
struct v4l2_pix_format { unsigned width, height, pixelformat, bytesperline; };
struct v4l2_format { int type; struct { struct v4l2_pix_format pix; } fmt; };
struct v4l2_requestbuffers { int type, memory, count; };
struct v4l2_buffer {
    int type, memory;
    unsigned index, length, bytesused;
    struct { unsigned offset; } m;
};
typedef struct { unsigned width, height, quality, src_type; } jpeg_enc_config_t;
typedef void *jpeg_enc_handle_t;
#define DEFAULT_JPEG_ENC_CONFIG() ((jpeg_enc_config_t){0})
#define MAP_FAILED ((void *)-1)
static atomic_bool present = true;
static struct v4l2_pix_format source;
static bool locked, video, opened, streaming, encoding, mapped[2], queued[2];
static uint8_t frames[2], jpeg[JPEG_CAPACITY];
static int step, fail_at, restored;
static unsigned delivered;
static bool short_frame, wrong_ram;
static bool fail(void) { return ++step == fail_at; }
static unsigned bytes(void) { return source.width * source.height * 2; }

static bool xSemaphoreTake(int mutex, int timeout)
{
    assert(mutex == camera_lock && !timeout);
    if (locked) return false;
    locked = true;
    return pdTRUE;
}
static void xSemaphoreGive(int mutex) { assert(locked && mutex == camera_lock); locked = false; }
static int init_video(void) { assert(locked && !video); video = !fail(); return video ? ESP_OK : ESP_FAIL; }
static int release_video(bool initialized)
{
    assert(locked && !opened && !streaming && !encoding && video == initialized);
    video = false;
    ++restored;
    return fail() ? ESP_FAIL : ESP_OK;
}
static int fake_open(int name, int flags)
{
    assert(video && !opened && name == ESP_VIDEO_DVP_DEVICE_NAME && flags == O_RDWR);
    page = 0x31;
    phase = 0x97;
    opened = !fail();
    return opened ? 9 : -1;
}
static int fake_close(int fd)
{
    assert(fd == 9 && opened && !mapped[0] && !mapped[1] && !encoding && !streaming);
    opened = queued[0] = queued[1] = false;
    return 0;
}
static int fake_ioctl(int fd, int op, void *param)
{
    assert(opened && fd == 9);
    if (op == VIDIOC_STREAMOFF) {
        assert(streaming);
        streaming = false;
        return fail() ? -1 : 0;
    }
    if (fail()) return -1;
    struct v4l2_buffer *b = param;
    switch (op) {
    case VIDIOC_G_EXT_CTRLS:
    case VIDIOC_S_EXT_CTRLS: {
        struct v4l2_ext_controls *ctrls = param;
        assert(ctrls->count == 1 && ctrls->ctrl_class == V4L2_CTRL_CLASS_ESP_CAM_IOCTL);
        struct v4l2_ext_control *c = ctrls->controls;
        if (c->id == ESP_CAM_SENSOR_IOC_G_CHIP_ID) {
            assert(op == VIDIOC_G_EXT_CTRLS && c->size == sizeof(esp_cam_sensor_id_t));
            ((esp_cam_sensor_id_t *)c->p_u8)->pid = pid;
            break;
        }
        assert(pid == SC101IOT_PID && c->size == sizeof(esp_cam_sensor_reg_val_t));
        esp_cam_sensor_reg_val_t *reg = (void *)c->p_u8;
        if (reg->regaddr == 0xf0) {
            assert(op == VIDIOC_S_EXT_CTRLS && c->id == ESP_CAM_SENSOR_IOC_S_REG);
            page = reg->value;
        } else {
            assert(page == 0x36 && reg->regaddr == 0x40);
            if (op == VIDIOC_S_EXT_CTRLS) phase = reg->value;
            else reg->value = phase;
        }
        break;
    }
    case VIDIOC_G_FMT: ((struct v4l2_format *)param)->fmt.pix = source; break;
    case VIDIOC_S_FMT: assert(((struct v4l2_format *)param)->fmt.pix.width == source.width); break;
    case VIDIOC_S_DQBUF_TIMEOUT: assert(((struct timeval *)param)->tv_sec == 1); break;
    case VIDIOC_REQBUFS: assert(((struct v4l2_requestbuffers *)param)->count == 2); break;
    case VIDIOC_QUERYBUF: b->length = bytes(); b->m.offset = b->index; break;
    case VIDIOC_QBUF: assert(b->index < 2 && mapped[b->index] && !queued[b->index]); queued[b->index] = true; break;
    case VIDIOC_STREAMON:
        assert(!streaming && queued[0] && queued[1]);
        assert(page == 0x31 && phase == (pid == SC101IOT_PID ? 0x94 : 0x97));
        streaming = true;
        delivered = 0;
        break;
    case VIDIOC_DQBUF:
        assert(streaming);
        b->index = delivered++ % 2;
        assert(queued[b->index]);
        b->bytesused = bytes() - (short_frame ? 1 : 0);
        queued[b->index] = false;
        break;
    default: assert(false);
    }
    return 0;
}
static void *fake_mmap(void *addr, size_t length, int prot, int flags, int fd, unsigned i)
{
    assert(!addr && length == bytes() && prot && flags == MAP_SHARED && fd == 9 && i < 2 && !mapped[i]);
    if (fail()) return NULL;
    mapped[i] = true;
    return frames + i;
}
static void fake_munmap(uint8_t *p, size_t length)
{
    ptrdiff_t i = p - frames;
    assert(i >= 0 && i < 2 && mapped[i] && length == bytes() && !streaming);
    mapped[i] = false;
}
static bool esp_ptr_external_ram(const void *p) { return p && !wrong_ram; }
static int jpeg_enc_open(jpeg_enc_config_t *cfg, jpeg_enc_handle_t *enc)
{
    assert(delivered == 3 && !encoding && cfg->width == source.width && cfg->height == source.height);
    assert(cfg->src_type == (source.pixelformat == V4L2_PIX_FMT_UYVY ? JPEG_PIXEL_FORMAT_CbYCrY : JPEG_PIXEL_FORMAT_YCbYCr));
    if (fail()) return ESP_FAIL;
    *enc = &encoding;
    encoding = true;
    return JPEG_ERR_OK;
}
static int jpeg_enc_process(void *enc, uint8_t *pixels, size_t size, uint8_t *out, int capacity, int *written)
{
    assert(encoding && enc == &encoding && pixels == frames && size == bytes());
    assert(out == jpeg && capacity == JPEG_CAPACITY);
    if (fail()) return ESP_FAIL;
    *written = 1000;
    return JPEG_ERR_OK;
}
static void jpeg_enc_close(void *enc) { assert(enc == &encoding && encoding); encoding = false; }

static esp_err_t capture(uint8_t *out, int *written);

static void exercise(int at, bool success)
{
    int written = 0, before = restored;
    step = 0;
    fail_at = at;
    assert((capture(jpeg, &written) == ESP_OK) == success);
    assert(!locked && !video && !opened && !encoding && !streaming && !mapped[0] && !mapped[1]);
    assert(restored == before + 1);
    if (success) assert(written == 1000);
}

int main(void)
{
    const struct v4l2_pix_format formats[] = {
        {1280, 720, V4L2_PIX_FMT_YUYV, 2560}, {1024, 768, V4L2_PIX_FMT_UYVY, 0},
    };
    for (int i = 0; i < 2; i++) {
        source = formats[i];
        pid = 0;
        exercise(0, false);
        pid = i ? SC101IOT_PID : OV3640_PID1;
        exercise(0, false);
        pid = i ? OV3640_PID2 : SC101IOT_PID;
        exercise(0, true);
        const int count = step;
        for (int pos = 1; pos <= count; ++pos) {
            exercise(pos, false);
            exercise(0, true);
        }
        wrong_ram = true;
        exercise(0, false);
        wrong_ram = false;
        short_frame = true;
        exercise(0, false);
        short_frame = false;
        source.bytesperline = source.width * 2 + 4;
        exercise(0, false);
        source = formats[i];
        exercise(0, true);
    }
    locked = true;
    int size = 0;
    assert(capture(jpeg, &size) == ESP_ERR_INVALID_STATE && locked);
}
#define open fake_open
#define ioctl fake_ioctl
#define close fake_close
#define mmap fake_mmap
#define munmap fake_munmap
