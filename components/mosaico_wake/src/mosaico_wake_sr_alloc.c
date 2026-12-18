/* Keeps ESP-SR's large untyped buffers out of internal RAM.
 *
 * ESP-SR 2.4.6 creates the audio front end's input ring (50 frames of 256
 * two-channel samples, 51,200 bytes) with heap_caps_aligned_alloc(16, size,
 * MALLOC_CAP_8BIT), whatever memory_alloc_mode asks for. A request that names
 * no memory type takes internal RAM whenever a free block is large enough, so
 * the ring took 51 KB of internal SRAM on boots whose heap happened to hold a
 * 52 KB block and PSRAM on the others (docs/SRAM-OPTIMIZATION.md).
 *
 * The final link wraps heap_caps_aligned_alloc(): a request of 16 KB or more
 * that asks only for 8-bit access tries PSRAM first, as malloc() does in this
 * profile (CONFIG_SPIRAM_USE_MALLOC), and falls back to the original request.
 * A request that names a memory type (DMA, internal, PSRAM) is unchanged, and
 * so are ESP-SR's smaller tables, which stay internal. Heap functions run from
 * IRAM here, so the wrapper does too. */
#include <stddef.h>
#include <stdint.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"

#include "mosaico_wake_sr_alloc.h"

void *__real_heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps);

IRAM_ATTR void *__wrap_heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps)
{
#if CONFIG_SPIRAM
    if (caps == MALLOC_CAP_8BIT && size >= MOSAICO_WAKE_SR_PSRAM_FIRST_BYTES) {
        void *buffer = __real_heap_caps_aligned_alloc(alignment, size,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buffer != NULL) {
            return buffer;
        }
    }
#endif
    return __real_heap_caps_aligned_alloc(alignment, size, caps);
}
