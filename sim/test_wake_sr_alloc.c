#ifdef NDEBUG
#undef NDEBUG
#endif

/* mosaico_wake_sr_alloc.c against a recording heap: large untyped requests
 * try PSRAM first and fall back to the original request; typed or small ones
 * pass through unchanged. */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_heap_caps.h"
#include "mosaico_wake_sr_alloc.h"

void *__wrap_heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps);

static struct {
    unsigned calls;
    size_t alignment[4], size[4];
    uint32_t caps[4];
    uint32_t fail_caps;   /* requests with exactly these caps fail */
} s_heap;
static char s_block[8];

void *__real_heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps)
{
    assert(s_heap.calls < 4);
    s_heap.alignment[s_heap.calls] = alignment;
    s_heap.size[s_heap.calls] = size;
    s_heap.caps[s_heap.calls] = caps;
    s_heap.calls++;
    return caps == s_heap.fail_caps ? NULL : s_block;
}

static void reset(uint32_t fail_caps)
{
    s_heap = (__typeof__(s_heap)){ .fail_caps = fail_caps };
}

int main(void)
{
    const size_t ring = 51200;   /* ESP-SR's input ring */

    /* ESP-SR's ring: PSRAM, alignment and size kept. */
    reset(0);
    assert(__wrap_heap_caps_aligned_alloc(16, ring, MALLOC_CAP_8BIT) == s_block);
    assert(s_heap.calls == 1 && s_heap.alignment[0] == 16 && s_heap.size[0] == ring);
    assert(s_heap.caps[0] == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));

    /* No PSRAM left: the original request, unchanged. */
    reset(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    assert(__wrap_heap_caps_aligned_alloc(16, ring, MALLOC_CAP_8BIT) == s_block);
    assert(s_heap.calls == 2 && s_heap.caps[1] == MALLOC_CAP_8BIT && s_heap.size[1] == ring);

    /* The threshold, and ESP-SR's 4 KB FFT table below it. */
    reset(0);
    (void)__wrap_heap_caps_aligned_alloc(16, MOSAICO_WAKE_SR_PSRAM_FIRST_BYTES, MALLOC_CAP_8BIT);
    assert(s_heap.calls == 1 && s_heap.caps[0] == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    reset(0);
    (void)__wrap_heap_caps_aligned_alloc(16, MOSAICO_WAKE_SR_PSRAM_FIRST_BYTES - 1u, MALLOC_CAP_8BIT);
    assert(s_heap.calls == 1 && s_heap.caps[0] == MALLOC_CAP_8BIT);
    reset(0);
    (void)__wrap_heap_caps_aligned_alloc(16, 4096, MALLOC_CAP_8BIT);
    assert(s_heap.calls == 1 && s_heap.caps[0] == MALLOC_CAP_8BIT);

    /* Requests that name a memory type are never redirected. */
    const uint32_t typed[] = {
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT,
        MALLOC_CAP_DMA | MALLOC_CAP_8BIT,
        MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
        MALLOC_CAP_DMA,
    };
    for (size_t i = 0; i < sizeof typed / sizeof typed[0]; i++) {
        reset(0);
        (void)__wrap_heap_caps_aligned_alloc(64, ring, typed[i]);
        assert(s_heap.calls == 1 && s_heap.caps[0] == typed[i] && s_heap.alignment[0] == 64);
    }

    /* A typed request that fails is not retried elsewhere. */
    reset(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    assert(__wrap_heap_caps_aligned_alloc(16, ring, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) == NULL);
    assert(s_heap.calls == 1);

    puts("wake_sr_alloc: untyped large requests go to PSRAM first; 9 cases passed");
    return 0;
}
