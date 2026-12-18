#!/usr/bin/env python3
"""Compile the production endpoint against the actual Kconfig defaults."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from source_text import definition_in

ROOT = Path(__file__).resolve().parents[1]


class WakeEndpoint(unittest.TestCase):
    def test_compound_capture_and_bounded_silence(self):
        source = (ROOT / 'components/mosaico_wake/src/mosaico_wake.c').read_text()
        kconfig = (ROOT / 'components/mosaico_wake/Kconfig').read_text()
        macros = []
        for option in ['GUARD_MS', 'NO_SPEECH_MS', 'MAX_TURN_MS']:
            name = 'MOSAICO_WAKE_ENDPOINT_' + option
            section = re.search(r'^config ' + name + r'\n(.*?)(?=\nconfig |\Z)',
                                kconfig, re.M | re.S).group(1)
            value = re.search(r'^\s+default (\d+)', section, re.M).group(1)
            macros.append(f'#define CONFIG_{name} {value}')
        code = r'''
#include <stdbool.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define AFE_SAMPLE_RATE_HZ 16000u
enum { VAD_SILENCE, VAD_SPEECH };
enum { MOSAICO_WAKE_EVENT_SPEECH_END = 1,
       MOSAICO_WAKE_EVENT_NO_SPEECH, MOSAICO_WAKE_EVENT_MAX_DURATION };
typedef struct { int vad_state; } afe_fetch_result_t;
static struct {
    atomic_bool turn_active, playback_reference_active;
    size_t turn_samples;
    bool speech_seen, post_wake_silence_seen;
} s_wake;
static int finished;
static void finish_turn(int event) { finished = event; s_wake.turn_active = false; }
''' + '\n'.join(macros) + '\n' + definition_in(source, 'process_endpoint') + r'''
static void begin(void) {
    memset(&s_wake, 0, sizeof(s_wake));
    s_wake.turn_active = true;
    s_wake.post_wake_silence_seen = true;
    finished = 0;
}
static void feed(int vad, unsigned milliseconds) {
    const afe_fetch_result_t result = { .vad_state = vad };
    for (unsigned elapsed = 0; elapsed < milliseconds; elapsed += 32)
        process_endpoint(&result, 512);
}
int main(void) {
    begin(); feed(VAD_SPEECH, 20000);
    if (finished) return 2;
    feed(VAD_SILENCE, 32);
    if (finished != MOSAICO_WAKE_EVENT_SPEECH_END) return 3;
    begin(); feed(VAD_SPEECH, 1200); feed(VAD_SILENCE, 32);
    if (finished != MOSAICO_WAKE_EVENT_SPEECH_END) return 4;
    begin(); feed(VAD_SILENCE, CONFIG_MOSAICO_WAKE_ENDPOINT_NO_SPEECH_MS + 32);
    if (finished != MOSAICO_WAKE_EVENT_NO_SPEECH) return 5;
    begin(); feed(VAD_SPEECH, CONFIG_MOSAICO_WAKE_ENDPOINT_MAX_TURN_MS + 32);
    if (finished != MOSAICO_WAKE_EVENT_MAX_DURATION) return 6;
    begin(); s_wake.playback_reference_active = true;
    feed(VAD_SPEECH, CONFIG_MOSAICO_WAKE_ENDPOINT_NO_SPEECH_MS + 32);
    if (finished != MOSAICO_WAKE_EVENT_NO_SPEECH) return 7;
    puts("wake endpoint: long input, short endpoint, silence, hard cap and echo PASS");
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='mosaico-endpoint-') as directory:
            tmp = Path(directory)
            for name, text, expected in [
                ('current', code, 0),
                ('legacy', re.sub(r'(#define CONFIG_MOSAICO_WAKE_ENDPOINT_MAX_TURN_MS) \d+',
                                  r'\1 10000', code), 2),
            ]:
                c = tmp / (name + '.c')
                executable = tmp / name
                c.write_text(text)
                subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                                str(c), '-o', str(executable)], check=True)
                result = subprocess.run([str(executable)], capture_output=True, text=True)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                if result.stdout:
                    print(result.stdout.strip())
            print('legacy 10-second limit: premature endpoint reproduced')


if __name__ == '__main__':
    unittest.main()
