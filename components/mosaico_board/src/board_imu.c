/* Owns: the BMI270 shake detection and the motion snapshot.
 * Tested by: board_source_contracts (its start order); hardware.
 * The polling task and BSP sensor are process-lifetime resources. Board
 * startup is one-shot and no successful-start shutdown API is exposed;
 * initialization failures release the BSP sensor before returning. */
/**
 * board_imu.c — BMI270 摇一摇 → MOSAICO_SENSE_SHAKE
 * ─────────────────────────────────────────────────────────────
 * ⚠ 初始化顺序（同硬件 Pillowstar 踩实）：必须在音频 codec 之后——
 *   codec 上电复位共享 I2C 总线会把 BMI270 打回挂起态（读仍返回 OK
 *   但数值冻结）。board_start.c 的编排保证了这一点。
 * [MOSAICO] BMI270 探测/总线/量程配置由 Mosaico BSP 拥有
 * （bsp_imu_init/start/get_accel，espressif2022 fork）；本文件只保留
 * 摇一摇判定与运动快照。
 * 判定：相邻帧加速度模长变化 > SHAKE_G，600ms 去抖（硬件实测调优值；
 * 体感语义属内容层，spec 不约束此阈值）。50Hz 轮询任务 pin core0。
 */
#include "board_internal.h"
#include "mosaico_board.h"

#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "bsp/esp-bsp.h"
#include "bsp/imu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "board_imu";

#define POLL_MS       20      /* 50Hz */
#define SHAKE_G       0.40f   /* 相邻帧 |Δ模长| 阈值（g） */
#define DEBOUNCE_MS   600

static portMUX_TYPE s_motion_lock = portMUX_INITIALIZER_UNLOCKED;
static mosaico_board_motion_snapshot_t s_motion;

bool mosaico_board_motion_snapshot(mosaico_board_motion_snapshot_t *out)
{
    if (out == NULL) return false;
    portENTER_CRITICAL(&s_motion_lock);
    *out = s_motion;
    portEXIT_CRITICAL(&s_motion_lock);
    return out->valid;
}

static void imu_task(void *arg)
{
    (void)arg;
    float prev_mag = 1.0f;    /* 静置 ≈1g */
    TickType_t last_fire = 0;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        float x, y, z;
        if (bsp_imu_get_accel(&x, &y, &z) != ESP_OK) continue;
        mosaico_board_motion_snapshot_t sample = {
            .valid = true,
            .timestamp_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS),
            .acceleration_x_g = x,
            .acceleration_y_g = y,
            .acceleration_z_g = z,
        };
        portENTER_CRITICAL(&s_motion_lock);
        s_motion = sample;
        portEXIT_CRITICAL(&s_motion_lock);
        float mag = sqrtf(x * x + y * y + z * z);
        float delta = fabsf(mag - prev_mag);
        prev_mag = mag;

        TickType_t now = xTaskGetTickCount();
        if (delta > SHAKE_G && (now - last_fire) > pdMS_TO_TICKS(DEBOUNCE_MS)) {
            last_fire = now;
            mosaico_board_post_sense(MOSAICO_SENSE_SHAKE);
        }
    }
}

bool board_imu_init(void)
{
    if (bsp_imu_init() != ESP_OK) {
        ESP_LOGW(TAG, "BMI270 初始化失败");
        return false;
    }
    const bsp_imu_config_t meas = BSP_IMU_CONFIG_DEFAULT();
    if (bsp_imu_start(&meas) != ESP_OK) {
        ESP_LOGW(TAG, "BMI270 测量启动失败");
        (void)bsp_imu_deinit();
        return false;
    }
    if (xTaskCreatePinnedToCoreWithCaps(
            imu_task, "mosaico_imu", 3072, NULL, 3, NULL, 0,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGW(TAG, "IMU 任务创建失败");
        (void)bsp_imu_stop();
        (void)bsp_imu_deinit();
        return false;
    }
    ESP_LOGI(TAG, "BMI270 就绪（BSP 托管，50Hz 摇一摇）");
    return true;
}
