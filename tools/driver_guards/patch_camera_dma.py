#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Keep S31 camera PSRAM DMA nodes aligned to complete data bursts."""
import argparse
import hashlib
from pathlib import Path

PINNED_SHA256 = '7ccd9ab0b96e1a935849066d89e4c345ebf0be6f33808924e7c720b0b045f15d'
ORIGINAL = '    dma->ext_mem_align = align_info.ext_enc_mem_alignment;'
REPLACEMENT = ORIGINAL + '''
#if CONFIG_IDF_TARGET_ESP32S31
    /* Unencrypted PSRAM still needs complete RX bursts at node boundaries.
     * The generic GDMA alignment can be one byte with ECC disabled. */
    dma->ext_mem_align = MAX(dma->ext_mem_align, transfer_config.max_data_burst_size);
    dma->int_mem_align = MAX(dma->int_mem_align, transfer_config.max_data_burst_size);
#endif'''
BURST_ORIGINAL = '    ESP_GOTO_ON_ERROR(gdma_config_transfer(dma->dma_chan, &transfer_config), fail1, TAG, "set trans ability failed");'
BURST_REPLACEMENT = '''#if CONFIG_IDF_TARGET_ESP32S31
    /* A cache line is an allocation constraint, not a camera FIFO burst size. */
    transfer_config.max_data_burst_size = MIN(transfer_config.max_data_burst_size, 32U);
#endif
''' + BURST_ORIGINAL + '''
#if CONFIG_IDF_TARGET_ESP32S31
    /* Use single descriptor reads on S31. Payload bursts stay at 32 bytes;
     * descriptor bursts can strand read responses during frame teardown. */
    int descriptor_group, descriptor_channel;
    ESP_GOTO_ON_ERROR(gdma_get_group_channel_id(dma->dma_chan, &descriptor_group, &descriptor_channel),
                      fail1, TAG, "get descriptor channel failed");
    ESP_GOTO_ON_FALSE(descriptor_group == GDMA_LL_AXI_GROUP_START_ID && descriptor_channel >= 0 && descriptor_channel < 3,
                      ESP_ERR_INVALID_STATE, fail1, TAG, "invalid descriptor channel");
    axi_dma_ll_rx_enable_descriptor_burst(AXI_DMA_LL_GET_HW(0), descriptor_channel, false);
    alignment_size = MAX(alignment_size, 32U);
#endif'''
START_ORIGINAL = '    size_t buffer_alignment = gdma_get_buffer_alignment_constraint(dma->dma_chan, buffer);'
START_REPLACEMENT = START_ORIGINAL + '''
#if CONFIG_IDF_TARGET_ESP32S31
    if (esp_ptr_external_ram(buffer)) {
        buffer_alignment = MAX(buffer_alignment, dma->ext_mem_align);
    }
#endif'''
DESC_ORIGINAL = '''#if CONFIG_SPIRAM
#define DVP_GDMA_DESC_ALLOC_CAPS        (MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA)'''
DESC_REPLACEMENT = '''#if CONFIG_SPIRAM && !CONFIG_IDF_TARGET_ESP32S31
#define DVP_GDMA_DESC_ALLOC_CAPS        (MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA)'''
CONTROLLER_SHA256S = {
    '55f2752f88cc6feff1db201ce8a14b42b514731015f1bf88e3aeb9856176600a',
    '21acc0ba7e7e1a12835a1d78f6c7daaa352c69101b8bdae211149f1e4b77c411',
}
DEINIT_RCC_ORIGINAL = '''    PERIPH_RCC_ACQUIRE_ATOMIC(cam_periph_signals.buses[ctlr_id].module, ref_count) {
        if (ref_count == 0) {
            cam_ll_reset_register(ctlr_id);
            cam_ll_enable_bus_clock(ctlr_id, false);
        }
    }'''
DEINIT_RCC_REPLACEMENT = '''    /* Drop this camera's shared LCDCAM reference. Only the last owner
     * may reset the peripheral and disable its bus clocks. */
    PERIPH_RCC_RELEASE_ATOMIC(cam_periph_signals.buses[ctlr_id].module, ref_count) {
        if (ref_count == 0) {
            cam_ll_reset_register(ctlr_id);
            cam_ll_enable_bus_clock(ctlr_id, false);
        }
    }'''
TAIL_ORIGINAL = 'dma->frame_tail = heap_caps_aligned_alloc(MAX(dma->int_mem_align, 1), ESP_CAM_CTLR_DVP_DMA_FRAME_TAIL_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);'
TAIL_REPLACEMENT = '''/* Keep payload and EOF padding on the same AXI memory slave. */
        dma->frame_tail = heap_caps_aligned_alloc(MAX(dma->ext_mem_align, 64), ESP_CAM_CTLR_DVP_DMA_FRAME_TAIL_SIZE,
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_CACHE_ALIGNED);'''
CLOCK_SHA256 = '62d34547c4fefa01b46d83b6d72732305c101251b24867f75322269b3c6cc34d'
VIDEO_SHA256 = '943a3b36ee3e3883ff94eada9ad64dcb058626493d6c3d73c0f9f25a9ebc922f'
REARM_ORIGINAL = '    esp_cam_ctlr_dvp_start_trans(ctlr);\n\n    if ((trans.buffer'
SHORT_FRAME_GUARD = '''    const uint32_t bit = 1U << ctlr->ctlr_id;
    const bool raw_frame_complete = dma_recv_size >= ctlr->fb_size_in_bytes &&
        dma_recv_size - ctlr->fb_size_in_bytes <= ESP_CAM_CTLR_DVP_DMA_FRAME_TAIL_SIZE;
    if (!ctlr->pic_format_jpeg && raw_frame_complete) {
        factory_dvp_trace.valid_mask |= bit;
    }
    if (!ctlr->pic_format_jpeg && !raw_frame_complete &&
        (factory_dvp_trace.valid_mask & bit)) {
        /* An established raw stream has lost its frame boundary. Do not
         * rearm DMA against bouncing VSYNC/PCLK. Keep the buffer owned until the
         * worker safely resynchronizes the capture controller.
         * Initial sensor warmup and variable-length JPEG remain unchanged. */
        factory_dvp_trace.halted_mask |= bit;
    } else {
        /* The EOF handler already stopped this transaction successfully.
         * Keep its buffer in trans, without stopping the same DMA twice. */
        ctlr->cur_buf = NULL;
        esp_cam_ctlr_dvp_start_trans(ctlr);
    }

    if ((trans.buffer'''
CONTROLLER_ISR_FENCE = '''
static bool esp_cam_ctlr_recv_frame_done_impl(gdma_channel_handle_t dma_chan,
        gdma_event_data_t *event_data, void *user_data);
static bool esp_cam_ctlr_recv_fault_impl(gdma_channel_handle_t dma_chan,
        gdma_event_data_t *event_data, void *user_data);

/* Serialize the complete rearm/callback against native stop. In particular,
 * an EOF pending during STREAMOFF must never restart DMA or the receiver. */
static IRAM_ATTR bool esp_cam_ctlr_recv_frame_done_isr(gdma_channel_handle_t dma_chan,
        gdma_event_data_t *event_data, void *user_data)
{
    esp_cam_ctlr_dvp_cam_t *ctlr = (esp_cam_ctlr_dvp_cam_t *)user_data;
    if (!ctlr) return false;
    bool notify = false;
    portENTER_CRITICAL_ISR(&ctlr->spinlock);
    if (ctlr->dvp_fsm == ESP_CAM_CTLR_DVP_CAM_FSM_STARTED) {
        notify = esp_cam_ctlr_recv_frame_done_impl(dma_chan, event_data, user_data);
    }
    portEXIT_CRITICAL_ISR(&ctlr->spinlock);
    return notify;
}

static IRAM_ATTR bool esp_cam_ctlr_recv_fault_isr(gdma_channel_handle_t dma_chan,
        gdma_event_data_t *event_data, void *user_data)
{
    esp_cam_ctlr_dvp_cam_t *ctlr = (esp_cam_ctlr_dvp_cam_t *)user_data;
    if (!ctlr) return false;
    bool notify = false;
    portENTER_CRITICAL_ISR(&ctlr->spinlock);
    if (ctlr->dvp_fsm == ESP_CAM_CTLR_DVP_CAM_FSM_STARTED) {
        notify = esp_cam_ctlr_recv_fault_impl(dma_chan, event_data, user_data);
    }
    portEXIT_CRITICAL_ISR(&ctlr->spinlock);
    return notify;
}
'''
CONTROLLER_FAULT_CALLBACK = '''
/* Descriptor exhaustion/error terminates a transfer without an EOF callback.
 * Return an invalid frame only after DMA is safe; the worker resynchronizes
 * this receiver with the sensor and video buffers still owned. */
static IRAM_ATTR bool esp_cam_ctlr_recv_fault_impl(gdma_channel_handle_t dma_chan,
        gdma_event_data_t *event_data, void *user_data)
{
    (void)dma_chan;
    (void)event_data; /* GDMA deliberately passes NULL for terminal faults. */
    esp_cam_ctlr_dvp_cam_t *ctlr = (esp_cam_ctlr_dvp_cam_t *)user_data;
    const uint32_t bit = 1U << ctlr->ctlr_id;
    if ((factory_dvp_trace.halted_mask | factory_dvp_trace.faulted_mask) & bit) return false;
    factory_dvp_trace.faulted_mask |= bit;
    ++factory_dvp_trace.desc_faults;
    cam_ll_stop(ctlr->hal.hw);
    if (esp_cam_ctlr_dvp_dma_stop(&ctlr->dma) != ESP_OK) {
        ++factory_dvp_trace.stop_timeouts;
        factory_dvp_trace.pending_bytes = esp_cam_ctlr_dvp_dma_get_recv_size(&ctlr->dma);
        return false;
    }
    factory_dvp_trace.desc_bytes = esp_cam_ctlr_dvp_dma_get_recv_size(&ctlr->dma);
    factory_dvp_trace.halted_mask |= bit;
    if (ctlr->cur_buf && ((ctlr->cur_buf != ctlr->backup_buffer) || ctlr->bk_buffer_exposed)) {
        esp_cam_ctlr_trans_t trans = {
            .buffer = ctlr->cur_buf, .buflen = ctlr->fb_size_in_bytes, .received_size = 0,
        };
        return ctlr->cbs.on_trans_finished(&ctlr->base, &trans, ctlr->cbs_user_data);
    }
    return false;
}
'''
CONTROLLER_RESUME = '''
/* Worker-only recovery of a deliberately halted raw capture. The sensor,
 * module lease and video buffers remain owned and are never reopened here. */
bool factory_camera_dvp_halted(void)
{
    return factory_dvp_trace.halted_mask != 0;
}

esp_err_t factory_camera_dvp_resume_halted(void)
{
    esp_err_t result = ESP_ERR_NOT_FOUND;
    _lock_acquire(&s_platform.mutex);
    for (unsigned i = 0; i < CAP_DVP_PERIPH_NUM; ++i) {
        esp_cam_ctlr_dvp_cam_t *ctlr = s_platform.ctlrs[i];
        const uint32_t bit = 1U << i;
        if (!ctlr || !(factory_dvp_trace.halted_mask & bit)) continue;
        esp_cam_ctlr_handle_t handle = (esp_cam_ctlr_handle_t)ctlr;
        result = ctlr->dvp_fsm == ESP_CAM_CTLR_DVP_CAM_FSM_ENABLED ? ESP_OK :
                 esp_cam_ctlr_dvp_cam_stop(handle);
        if (result != ESP_OK) break;
        /* Native stop verified DMA quiescence. Reset the capture FIFO while
         * its source is stopped, arm DMA, then accept the next VSYNC. */
        cam_ll_reset(ctlr->hal.hw);
        cam_ll_fifo_reset(ctlr->hal.hw);
        result = esp_cam_ctlr_dvp_cam_start(handle);
        if (result == ESP_OK) {
            /* start_trans arms DMA before starting the gated receiver. */
            ++factory_dvp_trace.resyncs;
        } else {
            factory_dvp_trace.halted_mask |= bit;
            cam_ll_stop(ctlr->hal.hw);
        }
        break;
    }
    _lock_release(&s_platform.mutex);
    return result;
}
'''
CONTROLLER_SIGNAL_TRACE = '''
/* Optional diagnostic observation only. Polling proves signal activity, not
 * its frequency; no GPIO, matrix, sensor or capture configuration is changed. */
void factory_camera_dvp_snapshot_signals(bool timeout)
{
#if FACTORY_CAMERA_SIGNAL_TRACE
    const unsigned index = timeout ? 1U : 0U;
    if (atomic_load_explicit(&factory_dvp_trace.signal_ready, memory_order_acquire) & (1U << index)) return;
    static const gpio_num_t pins[] = {GPIO_NUM_17, GPIO_NUM_55, GPIO_NUM_19};
    int previous[3] = {gpio_get_level(pins[0]), gpio_get_level(pins[1]), gpio_get_level(pins[2])};
    const int64_t start = esp_timer_get_time();
    do {
        for (unsigned i = 0; i < 3U; ++i) {
            const int level = gpio_get_level(pins[i]);
            factory_dvp_trace.signal_high[index][i] += level != 0;
            factory_dvp_trace.signal_edges[index][i] += level != previous[i];
            previous[i] = level;
        }
        ++factory_dvp_trace.signal_samples[index];
    } while (esp_timer_get_time() - start < 150000);
    factory_dvp_trace.signal_us[index] = (uint32_t)(esp_timer_get_time() - start);
    const uint32_t outputs = GPIO.out1.val;
    factory_dvp_trace.signal_outputs[index] = ((outputs >> (GPIO_NUM_53 - 32)) & 1U) |
        (((outputs >> (GPIO_NUM_48 - 32)) & 1U) << 1) |
        (((outputs >> (GPIO_NUM_60 - 32)) & 1U) << 2);
    ESP_LOGW(TAG, "Capture GPIO output latch: timeout=%u reset=%u pwdn=%u", timeout,
             (unsigned)((GPIO.out1.val >> (GPIO_NUM_53 - 32)) & 1U),
             (unsigned)((GPIO.out1.val >> (GPIO_NUM_48 - 32)) & 1U));
    ESP_LOGW(TAG, "Capture signal observation: timeout=%u samples=%lu edges=%lu/%lu/%lu high=%lu/%lu/%lu us=%lu",
             timeout, (unsigned long)factory_dvp_trace.signal_samples[index],
             (unsigned long)factory_dvp_trace.signal_edges[index][0],
             (unsigned long)factory_dvp_trace.signal_edges[index][1],
             (unsigned long)factory_dvp_trace.signal_edges[index][2],
             (unsigned long)factory_dvp_trace.signal_high[index][0],
             (unsigned long)factory_dvp_trace.signal_high[index][1],
             (unsigned long)factory_dvp_trace.signal_high[index][2],
             (unsigned long)factory_dvp_trace.signal_us[index]);
    (void)gpio_dump_io_configuration(stdout, (UINT64_C(1) << GPIO_NUM_17) |
        (UINT64_C(1) << GPIO_NUM_55) | (UINT64_C(1) << GPIO_NUM_19) |
        (UINT64_C(1) << GPIO_NUM_53) | (UINT64_C(1) << GPIO_NUM_48) | (UINT64_C(1) << GPIO_NUM_60));
    atomic_fetch_or_explicit(&factory_dvp_trace.signal_ready, 1U << index, memory_order_release);
#else
    (void)timeout;
#endif
}

int factory_camera_dvp_signal_diagnostics(char *out, size_t capacity)
{
#if FACTORY_CAMERA_SIGNAL_TRACE
    uint32_t samples[2] = {0}, us[2] = {0}, outputs[2] = {0};
    uint32_t edges[2][3] = {{0}}, high[2][3] = {{0}};
    const uint32_t ready = atomic_load_explicit(&factory_dvp_trace.signal_ready, memory_order_acquire);
    for (unsigned p = 0; p < 2U; ++p) {
        if (!(ready & (1U << p))) continue;
        samples[p] = factory_dvp_trace.signal_samples[p];
        us[p] = factory_dvp_trace.signal_us[p];
        outputs[p] = factory_dvp_trace.signal_outputs[p];
        for (unsigned i = 0; i < 3U; ++i) {
            edges[p][i] = factory_dvp_trace.signal_edges[p][i];
            high[p][i] = factory_dvp_trace.signal_high[p][i];
        }
    }
    return snprintf(out, capacity,
        "{\\"enabled\\":true,\\"ready\\":%lu,\\"samples\\":[%lu,%lu],\\"us\\":[%lu,%lu],\\"outputs\\":[%lu,%lu],"
        "\\"edges\\":[[%lu,%lu,%lu],[%lu,%lu,%lu]],\\"high\\":[[%lu,%lu,%lu],[%lu,%lu,%lu]]}",
        (unsigned long)ready, (unsigned long)samples[0], (unsigned long)samples[1],
        (unsigned long)us[0], (unsigned long)us[1], (unsigned long)outputs[0], (unsigned long)outputs[1],
        (unsigned long)edges[0][0], (unsigned long)edges[0][1], (unsigned long)edges[0][2],
        (unsigned long)edges[1][0], (unsigned long)edges[1][1], (unsigned long)edges[1][2],
        (unsigned long)high[0][0], (unsigned long)high[0][1], (unsigned long)high[0][2],
        (unsigned long)high[1][0], (unsigned long)high[1][1], (unsigned long)high[1][2]);
#else
    return snprintf(out, capacity, "{\\"enabled\\":false}");
#endif
}
'''
CONTROLLER_TIMEOUT_SNAPSHOT = '''
/* Worker-only observation of the first dequeue timeout. Never stop/reset the
 * channel or touch sensor configuration here: preserve the failed transfer. */
bool factory_camera_dvp_snapshot_timeout(uint32_t now_ms)
{
    bool observed = false;
    _lock_acquire(&s_platform.mutex);
    for (unsigned i = 0; i < CAP_DVP_PERIPH_NUM; ++i) {
        esp_cam_ctlr_dvp_cam_t *ctlr = s_platform.ctlrs[i];
        if (!ctlr) continue;
        ++factory_dvp_trace.timeout_count;
        if (factory_dvp_trace.timeout_ms) break;
#if FACTORY_CAMERA_SIGNAL_TRACE
        /* A short-frame halt is intentional and already diagnosed. Observe
         * the first unexpected stall instead of spending its sample on it. */
        if (factory_dvp_trace.halted_mask & (1U << i)) break;
#endif
        int group, channel;
        if (gdma_get_group_channel_id(ctlr->dma.dma_chan, &group, &channel) != ESP_OK ||
            group != GDMA_LL_AXI_GROUP_START_ID || channel < 0 || channel >= 3) break;
        axi_dma_dev_t *hw = AXI_DMA_LL_GET_HW(0);
        factory_dvp_trace.timeout_ms = now_ms;
        factory_dvp_trace.timeout_regs[0] = esp_cam_ctlr_dvp_dma_get_recv_size(&ctlr->dma);
        factory_dvp_trace.timeout_regs[1] = ctlr->fb_size_in_bytes;
        factory_dvp_trace.timeout_regs[2] = ctlr->dma.desc_count;
        factory_dvp_trace.timeout_regs[3] = axi_dma_ll_rx_get_interrupt_status(hw, channel, true);
        factory_dvp_trace.timeout_regs[4] = hw->in[channel].intr.ena.val;
        factory_dvp_trace.timeout_regs[5] = hw->in[channel].conf.in_link1.val;
        factory_dvp_trace.timeout_regs[6] = hw->in[channel].conf.in_state.val;
        factory_dvp_trace.timeout_regs[7] = hw->in[channel].conf.infifo_status.val;
        factory_dvp_trace.timeout_regs[8] = hw->infifo_status1_chn[channel].val;
        factory_dvp_trace.timeout_regs[9] = hw->in[channel].conf.in_conf0.val;
        factory_dvp_trace.timeout_regs[10] = axi_dma_ll_rx_is_reset_avail(hw, channel);
        factory_dvp_trace.timeout_regs[11] = ctlr->hal.hw->cam_ctrl.val;
        factory_dvp_trace.timeout_regs[12] = ctlr->hal.hw->cam_ctrl1.val;
        factory_dvp_trace.timeout_regs[13] = ctlr->hal.hw->lc_dma_int_raw.val;
        factory_dvp_trace.timeout_regs[14] = ctlr->hal.hw->cam_data_dbg.val;
        factory_dvp_trace.timeout_regs[15] = gpio_get_level(GPIO_NUM_17) |
            (gpio_get_level(GPIO_NUM_55) << 1) | (gpio_get_level(GPIO_NUM_19) << 2) |
            (gpio_get_level(GPIO_NUM_53) << 3) | (gpio_get_level(GPIO_NUM_48) << 4);
        factory_camera_dvp_snapshot_signals(true);
        observed = true;
        break;
    }
    _lock_release(&s_platform.mutex);
    return observed;
}
'''
VIDEO_STOP = '''static esp_err_t common_video_stop_impl(struct esp_video *video, bool restart_sensor)
{
    esp_video_device_common_t *common = VIDEO_DEVICE_COMMON(video);
    if (!common->cam_ctrl_handle) { return ESP_OK; }

    /* Drain capture while the sensor still supplies pixel clocks. Gating the
     * sensor first can strand a posted AXI write with an incomplete payload. */
    factory_camera_dvp_stop_stage(1);
    ESP_RETURN_ON_ERROR(esp_cam_ctlr_stop(common->cam_ctrl_handle), TAG, "failed to stop CAM ctlr");
    factory_camera_sensor_stopped(common->cam.sensor);
    factory_camera_dvp_stop_stage(2);
    if (common->intf->stop) {
        ESP_RETURN_ON_ERROR(common->intf->stop(common), TAG, "device stop failed");
    }
    esp_err_t sensor_result = ESP_OK;
    if (restart_sensor) {
        assert(common->cam.sensor);
        int flags = 0;
        factory_camera_dvp_stop_stage(3);
        sensor_result = esp_cam_sensor_ioctl(common->cam.sensor, ESP_CAM_SENSOR_IOC_S_STREAM, &flags);
        factory_camera_dvp_stop_stage(4);
    }
    /* A disconnected sensor must not retain an already stopped controller. */
    factory_camera_dvp_stop_stage(5);
    ESP_RETURN_ON_ERROR(esp_cam_ctlr_disable(common->cam_ctrl_handle), TAG, "failed to disable CAM ctlr");
    factory_camera_dvp_stop_stage(6);
    ESP_RETURN_ON_ERROR(esp_cam_ctlr_del(common->cam_ctrl_handle), TAG, "failed to delete CAM ctlr");
    common->cam_ctrl_handle = NULL;
    factory_camera_dvp_stop_stage(7);
    /* The sensor may already be physically absent. DMA/controller teardown
     * is complete, so its SCCB NACK must not retain STREAMON or the lease. */
    if (sensor_result != ESP_OK) {
        ESP_LOGW(TAG, "Sensor disconnected during stop: %s", esp_err_to_name(sensor_result));
    }
    return ESP_OK;
}'''


def replace_once(text, before, after, label):
    if text.count(before) != 1:
        raise ValueError(f'Anchor is not unique ({label})')
    return text.replace(before, after, 1)


def patch_video(source, trace_inc=None):
    if hashlib.sha256(source).hexdigest() != VIDEO_SHA256:
        raise ValueError('Video source changed; review the capture shutdown ordering fix')
    text = source.decode()
    begin = text.index('static esp_err_t common_video_stop_impl(')
    end = text.index('\nstatic esp_err_t common_video_start(', begin)
    text = text[:begin] + VIDEO_STOP + '\n' + text[end:]
    begin = text.index('static esp_err_t common_video_start_impl(')
    end = text.index('\nstatic esp_err_t common_video_stop_impl(', begin)
    startup = text[begin:end]
    anchor = '    return ESP_OK;\n\nfail_2:'
    if startup.count(anchor) != 1:
        raise ValueError('Video sensor start observation anchor changed')
    startup = startup.replace(anchor, '    factory_camera_sensor_started(common->cam.sensor);\n' + anchor)
    text = text[:begin] + startup + text[end:]
    trace_path = trace_inc if trace_inc is not None else (Path(__file__).resolve().parent / 'factory_camera_sensor_trace.inc')
    extension = trace_path.read_text()
    return replace_once(
        text,
        'static const char *TAG = "video_common";',
        'extern void factory_camera_dvp_stop_stage(unsigned stage);\n\nstatic const char *TAG = "video_common";\n' + extension,
        'video_tag',
    )
STOP_ORIGINAL = '    return gdma_stop(dma->dma_chan);'
STOP_REPLACEMENT = '''    esp_err_t ret = gdma_stop(dma->dma_chan);
    if (ret != ESP_OK) { return ret; }
#if CONFIG_IDF_TARGET_ESP32S31
    int group, channel;
    ret = gdma_get_group_channel_id(dma->dma_chan, &group, &channel);
    if (ret != ESP_OK) { return ret; }
    if (group != GDMA_LL_AXI_GROUP_START_ID || channel < 0 || channel >= 3) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Let a stopped descriptor engine drain its accepted payload/writeback
     * commands before inhibiting new commands. The abort used for final SoC
     * shutdown must not be the first action at every camera EOF: it can also
     * inhibit commands needed to empty a partial frame's receive FIFO.
     * This is a bounded drain opportunity, not permission to reset early. */
    for (unsigned wait = 0; wait < 200U; ++wait) {
        if (axi_dma_ll_rx_is_desc_fsm_idle(AXI_DMA_LL_GET_HW(0), channel) &&
            axi_dma_ll_rx_is_reset_avail(AXI_DMA_LL_GET_HW(0), channel)) {
            break;
        }
        esp_rom_delay_us(1);
    }
    /* Close the command gate and recheck reset safety before handing the
     * buffer back. Retain inhibition and ownership on timeout. */
    axi_dma_ll_rx_abort(AXI_DMA_LL_GET_HW(0), channel, true);
    for (unsigned wait = 0; wait < 200U; ++wait) {
        const bool parked = axi_dma_ll_rx_is_desc_fsm_idle(AXI_DMA_LL_GET_HW(0), channel);
        const bool safe = axi_dma_ll_rx_is_reset_avail(AXI_DMA_LL_GET_HW(0), channel);
        factory_camera_dvp_stop_state(parked, safe, 0);
        if (safe) {
            if (!parked) {
                ret = gdma_reset(dma->dma_chan);
                if (ret != ESP_OK) { return ret; }
                factory_camera_dvp_stop_state(parked, safe, 1);
            }
            axi_dma_ll_rx_abort(AXI_DMA_LL_GET_HW(0), channel, false);
            return ESP_OK;
        }
        esp_rom_delay_us(1);
    }
    factory_camera_dvp_stop_registers(channel,
        AXI_DMA_LL_GET_HW(0)->in[channel].conf.in_conf0.val,
        AXI_DMA_LL_GET_HW(0)->in[channel].conf.in_link1.val,
        AXI_DMA_LL_GET_HW(0)->in[channel].conf.in_state.val,
        AXI_DMA_LL_GET_HW(0)->in[channel].conf.infifo_status.val,
        AXI_DMA_LL_GET_HW(0)->infifo_status1_chn[channel].val,
        AXI_DMA_LL_GET_HW(0)->wresp_cnt.val,
        AXI_DMA_LL_GET_HW(0)->rresp_cnt.val);
    return ESP_ERR_TIMEOUT;
#else
    return ESP_OK;
#endif'''


def patch_clock(source):
    if hashlib.sha256(source).hexdigest() != CLOCK_SHA256:
        raise ValueError('Clock hooks changed; review the pinned MSPI transition guard')
    return (source.decode()
            .replace('#if !CONFIG_APP_BUILD_TYPE_PURE_RAM_APP',
                     '/* Rewriting an unchanged MSPI divider can interrupt active DMA. */\n'
                     'static bool s_factory_mspi_low_speed;\n\n#if !CONFIG_APP_BUILD_TYPE_PURE_RAM_APP')
            .replace('if (BELOW_FREQ_THRESHOLD(target_cpu_freq)) {',
                     'if (BELOW_FREQ_THRESHOLD(target_cpu_freq) && !s_factory_mspi_low_speed) {')
            .replace('        mspi_timing_change_speed_mode_cache_safe(true);\n    }\n#else',
                     '        mspi_timing_change_speed_mode_cache_safe(true);\n'
                     '        s_factory_mspi_low_speed = true;\n    }\n#else')
            .replace('if (!BELOW_FREQ_THRESHOLD(target_cpu_freq)) {',
                     'if (!BELOW_FREQ_THRESHOLD(target_cpu_freq) && s_factory_mspi_low_speed) {')
            .replace('        mspi_timing_change_speed_mode_cache_safe(false);\n    }\n#else',
                     '        mspi_timing_change_speed_mode_cache_safe(false);\n'
                     '        s_factory_mspi_low_speed = false;\n    }\n#else'))


def patch_controller(source):
    digest = hashlib.sha256(source).hexdigest()
    if digest not in CONTROLLER_SHA256S:
        raise ValueError(f'DVP controller changed; review the pinned frame-boundary fix (sha256={digest})')
    trace = '''
/* Retain only bounded capture counters if a peripheral interrupt panics. */
static COREDUMP_DRAM_ATTR volatile struct {
    uint32_t starts, frames, stop_timeouts, abnormal_frames, stop_stage, bytes[8];
    uint32_t stop_parked, stop_safe, safe_resets;
    uint32_t stop_regs[8], eof_events, pending_bytes;
    uint32_t valid_mask, halted_mask, resyncs;
    uint32_t desc_faults, desc_bytes, faulted_mask;
    uint32_t timeout_count, timeout_ms, timeout_regs[16];
#if FACTORY_CAMERA_SIGNAL_TRACE
    _Atomic uint32_t signal_ready;
    uint32_t signal_samples[2], signal_us[2], signal_edges[2][3], signal_high[2][3];
    uint32_t signal_outputs[2];
#endif
} factory_dvp_trace;
void factory_camera_dvp_stop_stage(unsigned stage) { factory_dvp_trace.stop_stage = stage; }
void IRAM_ATTR factory_camera_dvp_stop_state(unsigned parked, unsigned safe, unsigned reset)
{
    factory_dvp_trace.stop_parked = parked;
    factory_dvp_trace.stop_safe = safe;
    factory_dvp_trace.safe_resets += reset;
}
void IRAM_ATTR factory_camera_dvp_stop_registers(unsigned channel, uint32_t config, uint32_t link,
    uint32_t state, uint32_t fifo, uint32_t fifo1, uint32_t writes, uint32_t reads)
{
    factory_dvp_trace.stop_regs[0] = channel;
    factory_dvp_trace.stop_regs[1] = config;
    factory_dvp_trace.stop_regs[2] = link;
    factory_dvp_trace.stop_regs[3] = state;
    factory_dvp_trace.stop_regs[4] = fifo;
    factory_dvp_trace.stop_regs[5] = fifo1;
    factory_dvp_trace.stop_regs[6] = writes;
    factory_dvp_trace.stop_regs[7] = reads;
}
int factory_camera_dvp_diagnostics(char *out, size_t capacity)
{
    return snprintf(out, capacity,
        "{\\"starts\\":%lu,\\"frames\\":%lu,\\"stop_timeouts\\":%lu,\\"abnormal\\":%lu,\\"stop_stage\\":%lu,"
        "\\"stop_parked\\":%lu,\\"stop_safe\\":%lu,\\"safe_resets\\":%lu,"
        "\\"stop_regs\\":[%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu],\\"eof_events\\":%lu,\\"pending_bytes\\":%lu,"
        "\\"halted\\":%lu,\\"resyncs\\":%lu,\\"desc_faults\\":%lu,\\"desc_bytes\\":%lu,\\"faulted\\":%lu,\\"bytes\\":[%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu],\\"timeout_count\\":%lu,\\"timeout_ms\\":%lu,\\"timeout_regs\\":[%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu]}",
        (unsigned long)factory_dvp_trace.starts, (unsigned long)factory_dvp_trace.frames,
        (unsigned long)factory_dvp_trace.stop_timeouts, (unsigned long)factory_dvp_trace.abnormal_frames,
        (unsigned long)factory_dvp_trace.stop_stage,
        (unsigned long)factory_dvp_trace.stop_parked, (unsigned long)factory_dvp_trace.stop_safe,
        (unsigned long)factory_dvp_trace.safe_resets,
        (unsigned long)factory_dvp_trace.stop_regs[0], (unsigned long)factory_dvp_trace.stop_regs[1],
        (unsigned long)factory_dvp_trace.stop_regs[2], (unsigned long)factory_dvp_trace.stop_regs[3],
        (unsigned long)factory_dvp_trace.stop_regs[4], (unsigned long)factory_dvp_trace.stop_regs[5],
        (unsigned long)factory_dvp_trace.stop_regs[6], (unsigned long)factory_dvp_trace.stop_regs[7],
        (unsigned long)factory_dvp_trace.eof_events, (unsigned long)factory_dvp_trace.pending_bytes,
        (unsigned long)factory_dvp_trace.halted_mask, (unsigned long)factory_dvp_trace.resyncs,
        (unsigned long)factory_dvp_trace.desc_faults, (unsigned long)factory_dvp_trace.desc_bytes,
        (unsigned long)factory_dvp_trace.faulted_mask,
        (unsigned long)factory_dvp_trace.bytes[0], (unsigned long)factory_dvp_trace.bytes[1],
        (unsigned long)factory_dvp_trace.bytes[2], (unsigned long)factory_dvp_trace.bytes[3],
        (unsigned long)factory_dvp_trace.bytes[4], (unsigned long)factory_dvp_trace.bytes[5],
        (unsigned long)factory_dvp_trace.bytes[6], (unsigned long)factory_dvp_trace.bytes[7],
        (unsigned long)factory_dvp_trace.timeout_count, (unsigned long)factory_dvp_trace.timeout_ms,
        (unsigned long)factory_dvp_trace.timeout_regs[0], (unsigned long)factory_dvp_trace.timeout_regs[1],
        (unsigned long)factory_dvp_trace.timeout_regs[2], (unsigned long)factory_dvp_trace.timeout_regs[3],
        (unsigned long)factory_dvp_trace.timeout_regs[4], (unsigned long)factory_dvp_trace.timeout_regs[5],
        (unsigned long)factory_dvp_trace.timeout_regs[6], (unsigned long)factory_dvp_trace.timeout_regs[7],
        (unsigned long)factory_dvp_trace.timeout_regs[8], (unsigned long)factory_dvp_trace.timeout_regs[9],
        (unsigned long)factory_dvp_trace.timeout_regs[10], (unsigned long)factory_dvp_trace.timeout_regs[11],
        (unsigned long)factory_dvp_trace.timeout_regs[12], (unsigned long)factory_dvp_trace.timeout_regs[13],
        (unsigned long)factory_dvp_trace.timeout_regs[14], (unsigned long)factory_dvp_trace.timeout_regs[15]);
}
'''
    text = source.decode()
    replacements = [
        ('fifo_reset_comment',
         '    /* Discard any partial sample left at the previous VSYNC boundary. */',
         '    /* A receiver restart requires both its frame FSM and FIFO reset,\n'
         '     * as in cam_hal_start_streaming; FIFO reset alone retains a\n'
         '     * partial frame state after interrupted VSYNC/HREF. */\n'
         '    cam_ll_reset(ctlr->hal.hw);'),
        ('short_frame_comment',
         '/* A short frame is incomplete; extra bytes are isolated in the DMA tail buffer. */',
         '/* The separate tail absorbs up to 64 bytes after the complete raw image. */'),
        ('short_frame_check',
         'if (dma_recv_size < ctlr->fb_size_in_bytes) {',
         'if (dma_recv_size < ctlr->fb_size_in_bytes ||\n'
         '            dma_recv_size - ctlr->fb_size_in_bytes > ESP_CAM_CTLR_DVP_DMA_FRAME_TAIL_SIZE) {'),
        ('dvp_share_ctrl_include',
         '#include "../../dvp_share_ctrl.h"\n',
         '#include "../../dvp_share_ctrl.h"\n' + trace),
        ('sys_lock_include',
         '#include <sys/lock.h>',
         '#include <sys/lock.h>\n#include <stdio.h>\n#if FACTORY_CAMERA_SIGNAL_TRACE\n#include <stdatomic.h>\n#include "esp_timer.h"\n#include "soc/gpio_struct.h"\n#endif\n#include "hal/axi_dma_ll.h"\n#include "hal/gdma_ll.h"\n#include "driver/gpio.h"'),
        ('start_trans_begin',
         '    bool buffer_ready = false;',
         '    ++factory_dvp_trace.starts;\n'
         '    /* Gate CAM input, not the sensor pixel clock. Pending FIFO/AXI\n'
         '     * writes can finish before STOP; reset only after DMA quiescence. */\n'
         '    cam_ll_stop(ctlr->hal.hw);\n'
         '    bool buffer_ready = false;'),
        ('start_trans_cur_buf',
         '    ctlr->cur_buf = trans.buffer;',
         '    ctlr->cur_buf = trans.buffer;\n    cam_ll_start(ctlr->hal.hw);'),
        ('cam_start_flag',
         '    bool start = false;',
         '    factory_dvp_trace.stop_stage = 0;\n    bool start = false;'),
        ('cam_start_fsm',
         '        ctlr->cur_buf = NULL;\n        ctlr->dvp_fsm = ESP_CAM_CTLR_DVP_CAM_FSM_STARTED;',
         '        factory_dvp_trace.valid_mask &= ~(1U << ctlr->ctlr_id);\n'
         '        factory_dvp_trace.halted_mask &= ~(1U << ctlr->ctlr_id);\n'
         '        factory_dvp_trace.faulted_mask &= ~(1U << ctlr->ctlr_id);\n'
         '        ctlr->cur_buf = NULL;\n        ctlr->dvp_fsm = ESP_CAM_CTLR_DVP_CAM_FSM_STARTED;'),
        ('isr_user_data',
         '    esp_cam_ctlr_dvp_cam_t *ctlr = (esp_cam_ctlr_dvp_cam_t *)user_data;',
         '    esp_cam_ctlr_dvp_cam_t *ctlr = (esp_cam_ctlr_dvp_cam_t *)user_data;\n'
         '    (void)dma_chan;\n'
         '    if ((factory_dvp_trace.halted_mask | factory_dvp_trace.faulted_mask) & (1U << ctlr->ctlr_id)) { return false; }'),
        ('isr_rearm',
         REARM_ORIGINAL,
         SHORT_FRAME_GUARD),
        ('start_trans_stop_order',
         '        ctlr->cur_buf = NULL;\n        ESP_RETURN_ON_ERROR_ISR(esp_cam_ctlr_dvp_dma_stop(&ctlr->dma), TAG, "failed to stop DMA");',
         '        ESP_RETURN_ON_ERROR_ISR(esp_cam_ctlr_dvp_dma_stop(&ctlr->dma), TAG, "failed to stop DMA");\n        ctlr->cur_buf = NULL;'),
        ('isr_eof_drain',
         '    size_t dma_recv_size = esp_cam_ctlr_dvp_dma_get_recv_size(&ctlr->dma);',
         '    ++factory_dvp_trace.eof_events;\n'
         '    factory_dvp_trace.abnormal_frames += event_data->flags.abnormal_eof;\n'
         '    /* Stop accepting a following frame before stopping DMA. The\n'
         '     * sensor remains clocked; queued CAM/FIFO data can still drain. */\n'
         '    cam_ll_stop(ctlr->hal.hw);\n'
         '    if (esp_cam_ctlr_dvp_dma_stop(&ctlr->dma) != ESP_OK) {\n'
         '        ++factory_dvp_trace.stop_timeouts;\n'
         '        factory_dvp_trace.pending_bytes = esp_cam_ctlr_dvp_dma_get_recv_size(&ctlr->dma);\n'
         '        return false;\n    }\n'
         '    size_t dma_recv_size = esp_cam_ctlr_dvp_dma_get_recv_size(&ctlr->dma);\n'
         '    factory_dvp_trace.bytes[factory_dvp_trace.frames++ % 8U] = dma_recv_size;'),
        ('cam_stop_checked',
         '        cam_hal_stop_streaming(&ctlr->hal);\n        esp_cam_ctlr_dvp_dma_stop(&ctlr->dma);\n        ctlr->dvp_fsm = ESP_CAM_CTLR_DVP_CAM_FSM_ENABLED;\n        ret = ESP_OK;',
         '        cam_hal_stop_streaming(&ctlr->hal);\n'
         '        ret = esp_cam_ctlr_dvp_dma_stop(&ctlr->dma);\n'
         '        if (ret == ESP_OK) {\n'
         '            ctlr->dvp_fsm = ESP_CAM_CTLR_DVP_CAM_FSM_ENABLED;\n        }'),
        ('isr_fence_wrap',
         'static IRAM_ATTR bool esp_cam_ctlr_recv_frame_done_isr(',
         CONTROLLER_ISR_FENCE + CONTROLLER_FAULT_CALLBACK +
         '\nstatic IRAM_ATTR bool esp_cam_ctlr_recv_frame_done_impl('),
        ('gdma_fault_callbacks',
         '        .on_recv_eof = esp_cam_ctlr_recv_frame_done_isr\n',
         '        .on_recv_eof = esp_cam_ctlr_recv_frame_done_isr,\n'
         '        .on_descr_err = esp_cam_ctlr_recv_fault_isr,\n'
         '        .on_descr_empty = esp_cam_ctlr_recv_fault_isr,\n'),
        ('deinit_rcc_release',
         DEINIT_RCC_ORIGINAL,
         DEINIT_RCC_REPLACEMENT),
    ]
    for label, before, after in replacements:
        text = replace_once(text, before, after, label)
    return text + CONTROLLER_RESUME + CONTROLLER_SIGNAL_TRACE + CONTROLLER_TIMEOUT_SNAPSHOT


def patch(source):
    if hashlib.sha256(source).hexdigest() != PINNED_SHA256:
        raise ValueError('DVP DMA source changed; review the pinned S31 burst alignment patch')
    text = source.decode()
    if any(text.count(anchor) != 1 for anchor in (ORIGINAL, START_ORIGINAL, DESC_ORIGINAL, BURST_ORIGINAL, STOP_ORIGINAL, TAIL_ORIGINAL, '    return gdma_reset(dma->dma_chan);')):
        raise ValueError('DVP DMA alignment assignment is no longer unique')
    # S31 GDMA enables descriptor bursts on the assumption that descriptors
    # reside in internal SRAM. Keep pixel buffers in PSRAM, descriptors in SRAM.
    return (text.replace('    return gdma_reset(dma->dma_chan);', '''    esp_err_t ret = gdma_reset(dma->dma_chan);
    if (ret != ESP_OK) return ret;
#if CONFIG_IDF_TARGET_ESP32S31
    int group, channel;
    ret = gdma_get_group_channel_id(dma->dma_chan, &group, &channel);
    if (ret != ESP_OK) return ret;
    if (group != GDMA_LL_AXI_GROUP_START_ID || channel < 0 || channel >= 3) return ESP_ERR_INVALID_STATE;
    /* Channel reset does not clear the independent interrupt latch. The
     * receiver is gated and DMA is quiescent here: discard the old transfer's
     * pending EOF/fault before its descriptors are reused for a new frame. */
    axi_dma_ll_rx_clear_interrupt_status(AXI_DMA_LL_GET_HW(0), channel, UINT32_MAX);
#endif
    return ESP_OK;''')
            .replace(ORIGINAL, REPLACEMENT)
            .replace(START_ORIGINAL, START_REPLACEMENT)
            .replace(DESC_ORIGINAL, DESC_REPLACEMENT)
            .replace(BURST_ORIGINAL, BURST_REPLACEMENT)
            .replace(STOP_ORIGINAL, STOP_REPLACEMENT)
            .replace(TAIL_ORIGINAL, TAIL_REPLACEMENT)
            .replace('#include "esp_macros.h"', '#include "esp_macros.h"\n#include "hal/axi_dma_ll.h"\n#include "hal/gdma_ll.h"\n#include "esp_rom_sys.h"\n'
                     'extern void factory_camera_dvp_stop_state(unsigned parked, unsigned safe, unsigned reset);\n'
                     'extern void factory_camera_dvp_stop_registers(unsigned channel, uint32_t config, uint32_t link,\n'
                     '    uint32_t state, uint32_t fifo, uint32_t fifo1, uint32_t writes, uint32_t reads);'))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--controller', action='store_true')
    parser.add_argument('--clock', action='store_true')
    parser.add_argument('--video', action='store_true')
    parser.add_argument('--trace-inc', type=Path)
    args = parser.parse_args()
    try:
        if args.video:
            result = patch_video(args.source.read_bytes(), args.trace_inc)
        elif args.clock:
            result = patch_clock(args.source.read_bytes())
        elif args.controller:
            result = patch_controller(args.source.read_bytes())
        else:
            result = patch(args.source.read_bytes())
    except ValueError as error:
        parser.error(str(error))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if not args.output.exists() or args.output.read_text() != result:
        args.output.write_text(result)


if __name__ == '__main__':
    main()
