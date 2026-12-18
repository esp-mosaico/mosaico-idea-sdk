/* Host unit tests for the shared recorded UI cue renderer. */
#undef NDEBUG   /* Assertions must fire even under a Release (-DNDEBUG) build. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mosaico_ui_cue.h"

#define RATE MOSAICO_UI_CUE_SAMPLE_RATE_HZ

static const char *const EXPECTED_NAMES[MOSAICO_UI_CUE_COUNT] = {
    "tap", "key", "mode-next", "mode-prev", "style", "panel-open",
    "panel-close", "vol", "confirm", "error", "voice-begin",
    "voice-end", "wake", "boot",
};

static const size_t EXPECTED_SAMPLES[MOSAICO_UI_CUE_COUNT] = {
    1455u, 845u, 1765u, 1765u, 3031u, 3232u, 4800u, 871u,
    6400u, 5600u, 5600u, 4800u, 5600u, 9600u,
};

static int16_t *render_whole(mosaico_ui_cue_t cue, size_t *sample_count)
{
    const size_t total = mosaico_ui_cue_total_samples(cue, RATE);
    int16_t *pcm = malloc(total * sizeof(*pcm));
    assert(pcm != NULL);
    assert(mosaico_ui_cue_render(cue, RATE, 0, pcm, total) == total);
    *sample_count = total;
    return pcm;
}

static void test_every_cue_has_stable_identity_and_bounds(void)
{
    for (int cue = 0; cue < MOSAICO_UI_CUE_COUNT; cue++) {
        const size_t total = mosaico_ui_cue_total_samples(
                (mosaico_ui_cue_t)cue, RATE);
        assert(total == EXPECTED_SAMPLES[cue]);
        assert(strcmp(mosaico_ui_cue_name((mosaico_ui_cue_t)cue),
                      EXPECTED_NAMES[cue]) == 0);
        /* Interaction earcons stay at or below 300 ms; the semantic cues
         * (confirm/error/voice/wake) stay at or below 500 ms. The startup
         * identity is a short front-loaded motif that must survive being
         * preempted during startup, so it is bounded well under a second. */
        size_t limit;
        if (cue == MOSAICO_UI_CUE_BOOT) {
            limit = (size_t)(RATE * 4u / 5u);
        } else if (cue >= MOSAICO_UI_CUE_CONFIRM) {
            limit = (size_t)(RATE / 2u);
        } else {
            limit = (size_t)(RATE * 3u / 10u);
        }
        assert(total <= limit);
        if (cue == MOSAICO_UI_CUE_BOOT) assert(total >= (size_t)(RATE * 2u / 5u));
    }
    assert(mosaico_ui_cue_total_samples(MOSAICO_UI_CUE_COUNT, RATE) == 0);
    assert(strcmp(mosaico_ui_cue_name(MOSAICO_UI_CUE_COUNT), "unknown") == 0);
}

static void test_every_cue_is_direct_flash_pcm(void)
{
    for (int cue = 0; cue < MOSAICO_UI_CUE_COUNT; cue++) {
        size_t direct_count = 123u;
        const int16_t *direct = mosaico_ui_cue_pcm(
                (mosaico_ui_cue_t)cue, &direct_count);
        assert(direct != NULL);
        assert(direct_count == EXPECTED_SAMPLES[cue]);
        size_t rendered_count = 0;
        int16_t *rendered = render_whole((mosaico_ui_cue_t)cue,
                                         &rendered_count);
        assert(rendered_count == direct_count);
        assert(memcmp(rendered, direct,
                      direct_count * sizeof(*direct)) == 0);
        assert(direct[0] == 0);
        assert(direct[direct_count - 1] == 0);
        for (size_t edge = 0; edge < 4; edge++) {
            assert(abs(direct[edge]) <= 512);
            assert(abs(direct[direct_count - 1 - edge]) <= 512);
        }
        free(rendered);
    }
    size_t invalid_count = 123u;
    assert(mosaico_ui_cue_pcm(MOSAICO_UI_CUE_COUNT, &invalid_count) == NULL);
    assert(invalid_count == 0);
}

static uint64_t sample_hash(const int16_t *samples, size_t sample_count)
{
    uint64_t hash = UINT64_C(1469598103934665603);
    for (size_t i = 0; i < sample_count; i++) {
        hash ^= (uint16_t)samples[i];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static void test_six_semantic_assets_match_pinned(void)
{
    /* UI SFX Soft semantic earcons, trimmed and tail-faded on the PC. Pinned
     * so an accidental re-author or asset drift fails loudly. */
    static const uint64_t expected[] = {
        UINT64_C(0x58d417ba9fc395bd),  /* confirm */
        UINT64_C(0x8db31076c0edf7dd),  /* error */
        UINT64_C(0xcf5a21c152eccf2d),  /* voice_begin */
        UINT64_C(0x530550e8e8f766cc),  /* voice_end */
        UINT64_C(0x22531fc3c2f51d29),  /* wake */
        UINT64_C(0xefe4dda33e0531d1),  /* boot */
    };
    for (int cue = MOSAICO_UI_CUE_CONFIRM; cue < MOSAICO_UI_CUE_COUNT; cue++) {
        size_t total = 0;
        int16_t *pcm = render_whole((mosaico_ui_cue_t)cue, &total);
        assert(sample_hash(pcm, total) ==
               expected[cue - MOSAICO_UI_CUE_CONFIRM]);
        free(pcm);
    }
}

static int cue_peak(mosaico_ui_cue_t cue)
{
    size_t total = 0;
    int16_t *pcm = render_whole(cue, &total);
    int peak = 0;
    for (size_t i = 0; i < total; i++) {
        const int magnitude = abs(pcm[i]);
        if (magnitude > peak) peak = magnitude;
    }
    free(pcm);
    return peak;
}

static void test_levels_leave_mix_headroom(void)
{
    for (int cue = 0; cue < MOSAICO_UI_CUE_COUNT; cue++) {
        const int peak = cue_peak((mosaico_ui_cue_t)cue);
        assert(peak > 4096);
        assert(peak < 27000);
    }
    const int boot_peak = cue_peak(MOSAICO_UI_CUE_BOOT);
    const int confirm_peak = cue_peak(MOSAICO_UI_CUE_CONFIRM);
    assert(boot_peak * 100 >= confirm_peak * 85);
    assert(boot_peak * 100 <= confirm_peak * 115);
}

static void test_render_is_offset_addressable(void)
{
    static const size_t chunk_sizes[] = {1u, 17u, 319u, 320u, 321u};
    for (int cue = 0; cue < MOSAICO_UI_CUE_COUNT; cue++) {
        size_t total = 0;
        int16_t *whole = render_whole((mosaico_ui_cue_t)cue, &total);
        int16_t *pieces = malloc(total * sizeof(*pieces));
        assert(pieces != NULL);
        for (size_t size_index = 0;
             size_index < sizeof(chunk_sizes) / sizeof(chunk_sizes[0]);
             size_index++) {
            size_t offset = 0;
            while (offset < total) {
                const size_t count = mosaico_ui_cue_render(
                        (mosaico_ui_cue_t)cue, RATE, offset, pieces + offset,
                        chunk_sizes[size_index]);
                assert(count > 0 && count <= chunk_sizes[size_index]);
                offset += count;
            }
            assert(offset == total);
            assert(memcmp(whole, pieces, total * sizeof(*whole)) == 0);
        }
        assert(mosaico_ui_cue_render((mosaico_ui_cue_t)cue, RATE, total,
                                   pieces, 320) == 0);
        free(whole);
        free(pieces);
    }
}

static void test_noncanonical_rate_remains_chunk_addressable(void)
{
    const uint32_t rate = 22050u;
    const mosaico_ui_cue_t cue = MOSAICO_UI_CUE_PANEL_OPEN;
    const size_t total = mosaico_ui_cue_total_samples(cue, rate);
    assert(total == EXPECTED_SAMPLES[cue] * rate / RATE);
    int16_t *whole = malloc(total * sizeof(*whole));
    int16_t *pieces = malloc(total * sizeof(*pieces));
    assert(whole != NULL && pieces != NULL);
    assert(mosaico_ui_cue_render(cue, rate, 0, whole, total) == total);
    size_t offset = 0;
    while (offset < total) {
        size_t count = mosaico_ui_cue_render(cue, rate, offset,
                                           pieces + offset, 127u);
        assert(count > 0);
        offset += count;
    }
    assert(memcmp(whole, pieces, total * sizeof(*whole)) == 0);
    free(whole);
    free(pieces);
}

static void test_mix_is_saturating_add(void)
{
    for (int cue = 0; cue < MOSAICO_UI_CUE_COUNT; cue++) {
        size_t total = 0;
        int16_t *rendered = render_whole((mosaico_ui_cue_t)cue, &total);
        int16_t *mixed = calloc(total, sizeof(*mixed));
        assert(mixed != NULL);

        assert(mosaico_ui_cue_mix((mosaico_ui_cue_t)cue, RATE, 0, mixed,
                                total) == total);
        assert(memcmp(mixed, rendered, total * sizeof(*mixed)) == 0);

        for (size_t i = 0; i < total; i++) mixed[i] = INT16_MAX;
        assert(mosaico_ui_cue_mix((mosaico_ui_cue_t)cue, RATE, 0, mixed,
                                total) == total);
        for (size_t i = 0; i < total; i++) {
            int32_t expected = INT16_MAX + (int32_t)rendered[i];
            if (expected > INT16_MAX) expected = INT16_MAX;
            if (expected < INT16_MIN) expected = INT16_MIN;
            assert(mixed[i] == expected);
        }
        free(rendered);
        free(mixed);
    }
}

static void test_direction_pair_is_distinct(void)
{
    size_t next_total = 0;
    size_t prev_total = 0;
    int16_t *next_pcm = render_whole(MOSAICO_UI_CUE_MODE_NEXT, &next_total);
    int16_t *prev_pcm = render_whole(MOSAICO_UI_CUE_MODE_PREV, &prev_total);
    assert(next_total == prev_total);
    size_t different = 0;
    for (size_t i = 0; i < next_total; i++) {
        if (next_pcm[i] != prev_pcm[i]) different++;
    }
    assert(different > next_total / 4);
    free(next_pcm);
    free(prev_pcm);
}

int main(void)
{
    test_every_cue_has_stable_identity_and_bounds();
    test_every_cue_is_direct_flash_pcm();
    test_six_semantic_assets_match_pinned();
    test_levels_leave_mix_headroom();
    test_render_is_offset_addressable();
    test_noncanonical_rate_remains_chunk_addressable();
    test_mix_is_saturating_add();
    test_direction_pair_is_distinct();
    printf("ui cue renderer tests passed\n");
    return 0;
}
