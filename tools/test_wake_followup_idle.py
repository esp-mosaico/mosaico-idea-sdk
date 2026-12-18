#!/usr/bin/env python3
"""Exercise idle retirement on the production fetch owner and real VAD gate."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from source_text import definition_in

ROOT = Path(__file__).resolve().parents[1]


class IdleFollowup(unittest.TestCase):
    def test_fresh_quiet_frame_and_user_speech_ownership(self):
        source = (ROOT / 'components/mosaico_wake/src/mosaico_wake_followup.c').read_text()
        process = definition_in(source, 'process_followup')
        prefix = r'''
#include "mosaico_wake_followup_gate.h"
#include <assert.h>
#include <stdatomic.h>
#include <string.h>
#include <stdio.h>
#define CONFIG_MOSAICO_WAKE_FOLLOWUP_TUNING_TELEMETRY 0
#define FOLLOWUP_REQUEST_CANCEL_MASK (1u << 31)
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGD(...) ((void)0)
enum { VAD_SILENCE, VAD_SPEECH };
typedef enum { MOSAICO_WAKE_FOLLOWUP_SPEECH=1, MOSAICO_WAKE_FOLLOWUP_TIMEOUT } mosaico_wake_followup_event_t;
typedef struct { const short *data; int vad_state; float data_volume; } afe_fetch_result_t;
static struct {
    atomic_uint followup_requested_generation, followup_idle_finish_generation;
    atomic_uint microphone_level, detections;
    atomic_bool turn_active, playback_reference_active;
    uint32_t followup_active_generation, followup_result_frames;
    uint32_t followup_speech_frames, followup_silence_frames, followup_playback_frames;
    uint32_t followup_peak_microphone_level, followup_peak_post_level;
    int64_t followup_probe_next_us;
    mosaico_wake_followup_gate_t followup_gate;
    const struct { int (*reset_vad)(void *); } *interface;
    void *afe;
    bool speech_seen, post_wake_silence_seen, rearm_blocked;
    size_t turn_samples;
} s_wake;
static int64_t now;
static unsigned published, notified;
static bool resources = true;
static bool resource_user_enter(void) { return resources; }
static void resource_user_exit(void) {}
static void notify_fetch_task_if_running(void) { notified++; }
static int64_t esp_timer_get_time(void) { return now; }
static bool expire_followup_if_due(void) { return false; }
static void log_followup_gate_termination(uint32_t generation) { (void)generation; }
static uint32_t mean_absolute_level(const short *data, size_t n, unsigned channels) {
    (void)n; (void)channels; return data[0] < 0 ? -data[0] : data[0];
}
static void reset_followup_state(void) {
    s_wake.followup_active_generation = 0;
    s_wake.followup_idle_finish_generation = 0;
    mosaico_wake_followup_gate_reset(&s_wake.followup_gate);
}
static void publish_followup_event(mosaico_wake_followup_event_t event, uint32_t generation) {
    assert(generation == 11); published = event;
}
'''
        suffix = r'''
static void begin(void) {
    memset(&s_wake, 0, sizeof s_wake); published = notified = 0; now = 1;
    s_wake.followup_requested_generation = s_wake.followup_active_generation = 11;
    assert(mosaico_wake_followup_gate_arm(&s_wake.followup_gate,
        100000000,100000000,10000000,512,1536,512,512,4096,20,80));
}
static void frame(bool speech, bool playback) {
    const short data[512] = { speech ? 200 : 0 };
    const afe_fetch_result_t r = {.data=data,.vad_state=speech ? VAD_SPEECH : VAD_SILENCE};
    now += 32000; s_wake.playback_reference_active = playback;
    (void)process_followup(&r,512);
}
int main(void) {
    begin(); frame(false,false);
    assert(!mosaico_wake_followup_finish_idle(0));
    assert(!mosaico_wake_followup_finish_idle(99));
    assert(mosaico_wake_followup_finish_idle(11));
    assert(notified == 1 && published == 0); /* Caller never expires the wait. */
    frame(false,false);
    if (published != MOSAICO_WAKE_FOLLOWUP_TIMEOUT) return 2;
    begin(); frame(false,false); frame(true,false);
    assert(mosaico_wake_followup_finish_idle(11));
    frame(true,false); assert(published == 0); /* Partial speech survives. */
    frame(true,false); assert(published == MOSAICO_WAKE_FOLLOWUP_SPEECH);
    assert(s_wake.turn_active && !mosaico_wake_followup_finish_idle(11));
    begin(); frame(false,false); assert(mosaico_wake_followup_finish_idle(11));
    frame(false,true); assert(published == 0); /* Playback is never quiet. */
    frame(false,false); assert(published == MOSAICO_WAKE_FOLLOWUP_TIMEOUT);
    begin(); assert(mosaico_wake_followup_finish_idle(11));
    s_wake.followup_requested_generation = 22;
    frame(false,false); assert(published == 0 && s_wake.followup_requested_generation == 22);
    begin(); resources = false;
    assert(!mosaico_wake_followup_finish_idle(11) && !notified);
    puts("idle follow-up: quiet frame, speech/candidate, playback, generation and teardown PASS");
    return 0;
}
'''
        helpers = definition_in(source, 'finish_followup_wait') + '\n' + definition_in(source, 'mosaico_wake_followup_finish_idle')
        start = process.index('    } else if (!vad_speech')
        end = process.index('    return true;', start)
        legacy = process[:start] + '    }\n' + process[end:]
        with tempfile.TemporaryDirectory(prefix='mosaico-followup-idle-') as directory:
            tmp = Path(directory)
            for name, owner, expected in [('current', process, 0), ('legacy', legacy, 2)]:
                c = tmp / (name + '.c')
                exe = tmp / name
                c.write_text(prefix + helpers + '\n' + owner + suffix)
                subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                                '-I' + str(ROOT / 'components/mosaico_wake/private'), str(c),
                                str(ROOT / 'components/mosaico_wake/src/mosaico_wake_followup_gate.c'),
                                '-o', str(exe)], check=True)
                result = subprocess.run([str(exe)], capture_output=True, text=True)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                print(result.stdout.strip() or 'legacy owner: idle wait could not retire at deadline')


if __name__ == '__main__':
    unittest.main()
