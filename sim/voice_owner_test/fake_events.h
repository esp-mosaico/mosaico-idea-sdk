/* voice_events_owner (test_voice_events_owner.c): checked native lock fakes
 * for the SDK event mailboxes. */
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 4
typedef struct { unsigned unused; } portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED {0}
#define portENTER_CRITICAL(lock) test_lock(lock)
#define portEXIT_CRITICAL(lock) test_unlock(lock)
void *heap_caps_calloc(size_t count, size_t size, unsigned caps);
void heap_caps_free(void *pointer);
void test_lock(void *arg);
void test_unlock(void *arg);
