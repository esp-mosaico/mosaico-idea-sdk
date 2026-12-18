/* voice_response_owner (test_voice_response_owner.c): the allocator for the
 * response lifecycle's deadline and observation tests. */
#pragma once
#include <stddef.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 4
void *heap_caps_calloc(size_t n, size_t size, unsigned caps);
void heap_caps_free(void *p);
