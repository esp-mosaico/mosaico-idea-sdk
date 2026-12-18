/* Route default FreeType allocations (e.g. ESP-GSP's FT_Init_FreeType) to PSRAM
 * so small <=256 B structs do not consume internal SRAM under ALWAYSINTERNAL. */
#ifndef MOSAICO_FTSTDLIB_H_
#define MOSAICO_FTSTDLIB_H_

#include_next <freetype/config/ftstdlib.h>

#if defined(ESP_PLATFORM) && defined(MOSAICO_FT_PSRAM_ALLOC)
#include "sdkconfig.h"
#if defined(CONFIG_SPIRAM)
#include "esp_heap_caps.h"

static inline void *mosaico_ft_malloc(size_t size)
{
    void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_malloc(size, MALLOC_CAP_8BIT);
}

static inline void *mosaico_ft_calloc(size_t count, size_t size)
{
    void *p = heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_calloc(count, size, MALLOC_CAP_8BIT);
}

static inline void *mosaico_ft_realloc(void *ptr, size_t size)
{
    if (size == 0u) {
        heap_caps_free(ptr);
        return NULL;
    }
    void *p = heap_caps_realloc(ptr, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_realloc(ptr, size, MALLOC_CAP_8BIT);
}

#undef ft_smalloc
#undef ft_scalloc
#undef ft_srealloc
#undef ft_sfree
#define ft_smalloc  mosaico_ft_malloc
#define ft_scalloc  mosaico_ft_calloc
#define ft_srealloc mosaico_ft_realloc
#define ft_sfree    heap_caps_free
#endif
#endif

#endif /* MOSAICO_FTSTDLIB_H_ */
