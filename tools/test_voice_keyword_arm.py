#!/usr/bin/env python3
"""Run the production arm entry points against the real turn owner."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from source_text import definition

ROOT = Path(__file__).resolve().parents[1]


class KeywordArm(unittest.TestCase):
    def test_keyword_replaces_tts_while_passive_arms_reuse_lease(self):
        entrypoints = "\n".join(definition(name, "mosaico_voice") for name in (
            "static void voice_arm_turn_ex(",
            "void mosaico_voice_ptt_arm(void)",
            "void mosaico_voice_wake_arm(void)",
            "void mosaico_voice_barge_arm(void)",
            "void mosaico_voice_followup_arm(void)",
        ))
        with tempfile.TemporaryDirectory(prefix="mosaico-keyword-arm-") as directory:
            tmp = Path(directory)
            (tmp / "esp_err.h").write_text("""#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
""")
            (tmp / "esp_heap_caps.h").write_text("""#pragma once
#include <stdlib.h>
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_SPIRAM 2
#define MALLOC_CAP_8BIT 4
static inline void *heap_caps_calloc(size_t n, size_t s, unsigned caps)
{ (void)caps; return calloc(n, s); }
static inline void heap_caps_free(void *p) { free(p); }
""")
            harness = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include "mosaico_voice_turn.h"
#define VOICE_CONSENT_GUARD_SAMPLES 320
#define VOICE_PCM_OVERWRITE_GUARD_SAMPLES 1280
#define VOICE_BARGE_PREROLL_SAMPLES 10752
#define VOICE_FOLLOWUP_PREROLL_SAMPLES 4096
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
#define ESP_LOGI(...) ((void)0)
static int s_turn_lock;
static struct {
    mosaico_voice_turn_t *turns;
    void *pcm, *realtime;
    struct {
        atomic_uint accepted_tts_generation, playback_ready_tts_generation;
        atomic_uint rx_stage_epoch_plus_one, rx_epoch;
    } downlink_control;
    atomic_uint requested_barge_tts_generation;
} s_voice;
static bool active, closing;
static unsigned activity;
static bool voice_producer_enter(void *p) { (void)p; return true; }
static void voice_producer_exit(void *p) { (void)p; }
static void voice_wake(void *p) { (void)p; }
static bool mosaico_voice_realtime_active(void *p) { (void)p; return active; }
static bool mosaico_voice_realtime_closing(void *p) { (void)p; return closing; }
static void mosaico_voice_realtime_note_activity(void *p) { (void)p; activity++; }
static uint32_t mosaico_voice_pcm_cursor(void *p) { (void)p; return 20000; }
static uint32_t mosaico_voice_pcm_capacity(void *p) { (void)p; return 32000; }
static int64_t esp_timer_get_time(void) { return 5000000; }
""" + entrypoints + r"""
static void reset(void)
{
    mosaico_voice_turn_reset(s_voice.turns);
    active = true; closing = false; activity = 0;
    s_voice.downlink_control.accepted_tts_generation = 7;
    s_voice.downlink_control.playback_ready_tts_generation = 7;
    s_voice.downlink_control.rx_stage_epoch_plus_one = 12;
    s_voice.downlink_control.rx_epoch = 11;
    s_voice.requested_barge_tts_generation = 0;
}
static void expect_replacement(bool local_wake)
{
    assert(s_voice.downlink_control.accepted_tts_generation == 0);
    assert(s_voice.downlink_control.playback_ready_tts_generation == 0);
    assert(s_voice.requested_barge_tts_generation == 7);
    assert(s_voice.downlink_control.rx_stage_epoch_plus_one == 0);
    assert(s_voice.downlink_control.rx_epoch == 12);
    assert(mosaico_voice_turn_start(s_voice.turns, 20010, 5000100));
    mosaico_voice_turn_event_t event = mosaico_voice_turn_poll(s_voice.turns, true);
    assert(event.consumed_barge && event.replacement_boundary);
    event = mosaico_voice_turn_poll(s_voice.turns, true);
    assert(event.have_start && event.slot.local_wake == local_wake);
    assert(event.slot.start_seq == 20320);
    mosaico_voice_turn_stop(s_voice.turns, 22000);
    assert(mosaico_voice_turn_poll(s_voice.turns, false).have_stop);
}
int main(void)
{
    assert(mosaico_voice_turn_create(&s_voice.turns) == ESP_OK);
    reset(); mosaico_voice_wake_arm(); expect_replacement(true);
    reset(); mosaico_voice_ptt_arm(); expect_replacement(false);
    for (unsigned started = 0; started < 2; started++) {
        reset(); mosaico_voice_followup_arm();
        assert(activity == 1);
        if (started) assert(mosaico_voice_turn_start(s_voice.turns, 19900, 4900000));
        mosaico_voice_wake_arm(); expect_replacement(true);
    }
    void (*passive[])(void) = {mosaico_voice_followup_arm, mosaico_voice_barge_arm};
    for (unsigned n = 0; n < 2; n++) {
        reset(); passive[n]();
        assert(activity == 1);
        assert(s_voice.downlink_control.accepted_tts_generation == 7);
        assert(s_voice.downlink_control.playback_ready_tts_generation == 7);
        assert(s_voice.downlink_control.rx_epoch == 11);
        assert(s_voice.requested_barge_tts_generation == 0);
        assert(mosaico_voice_turn_start(s_voice.turns, 20010, 5000100));
        mosaico_voice_turn_event_t event = mosaico_voice_turn_poll(s_voice.turns, true);
        assert(!event.consumed_barge && !event.have_start);
        mosaico_voice_turn_stop(s_voice.turns, 22000);
        assert(!mosaico_voice_turn_boundary_waiting(s_voice.turns));
    }
    reset(); active = false; mosaico_voice_wake_arm(); expect_replacement(true);
    mosaico_voice_turn_destroy(s_voice.turns);
    puts("keyword replacement and passive lease reuse passed");
}
"""
            (tmp / "test.c").write_text(harness)
            component = ROOT / "components/mosaico_voice"
            build = subprocess.run([
                shutil.which("cc"), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                "-DCONFIG_MOSAICO_XIAOZHI_ENABLE=1", f"-I{tmp}",
                f"-I{component / 'private'}", str(tmp / "test.c"),
                str(component / "src/mosaico_voice_turn.c"), "-o", str(tmp / "test"),
            ], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(tmp / "test")], capture_output=True, text=True, timeout=15)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
